// qivot-sync-e2e: devices syncing over real HTTP.
//
//   qivot-sync-e2e                      # against an in-process QiSyncServer
//   qivot-sync-e2e --url http://127.0.0.1:8080/sync [--token SECRET]
//                                       # against another server (e.g. the Node one)
//   options: --schema tests/sync-protocol/schema.json  --seed N  --steps N
//
// Three devices with their own SQLite files sync through QiSyncHttpTransport on
// worker threads. Exit status 0 if every check passed.

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QHttpServerRequest>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <memory>
#include <vector>
#include <qisynchttp.h>
#include <qisyncserver.h>
#include "syncmodels.h"

namespace {

int g_failures = 0;
int g_connections = 0;

void check(bool ok, const QString &what) {
    std::printf("%s: %s\n", ok ? "PASS" : "FAIL", qPrintable(what));
    std::fflush(stdout);
    if (!ok)
        ++g_failures;
}

struct Device {
    QString name;
    QiConnection conn;
    std::unique_ptr<QiSync> sync;
    QList<QiSyncConflict> conflicts;
};

std::unique_ptr<Device> makeDevice(const QString &name, const QString &dir, const QUrl &url,
                                   const QByteArray &token) {
    auto d = std::make_unique<Device>();
    d->name = name;
    d->conn = openSyncDatabase(QStringLiteral("e2e-%1-%2").arg(name).arg(++g_connections),
                               dir + QLatin1Char('/') + name + QStringLiteral(".db"));
    d->sync = std::make_unique<QiSync>(d->conn);
    if (!d->sync->addModel<SyncNote>() || !d->sync->addModel<SyncTag>() || !d->sync->install())
        return nullptr;
    auto *http = new QiSyncHttpTransport(url);
    if (!token.isEmpty())
        http->setRawHeader("Authorization", "Bearer " + token);
    http->setTimeout(15000);
    d->sync->setTransport(http);
    Device *raw = d.get();
    QObject::connect(d->sync.get(), &QiSync::conflict, [raw](const QiSyncConflict &c) { raw->conflicts << c; });
    return d;
}

/// syncNow() and wait for the outcome. Returns TRUE on success.
bool syncAndWait(Device &d, int timeoutMs = 30000) {
    QEventLoop loop;
    bool ok = false;
    auto a = QObject::connect(d.sync.get(), &QiSync::synced, &loop, [&] { ok = true; loop.quit(); });
    auto b = QObject::connect(d.sync.get(), &QiSync::failed, &loop,
                              [&](const QString &error, const QString &message, int status) {
        std::printf("  %s: sync failed: %s (%s) HTTP %d\n", qPrintable(d.name),
                    qPrintable(error), qPrintable(message), status);
        loop.quit();
    });
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    d.sync->syncNow();
    loop.exec();
    QObject::disconnect(a);
    QObject::disconnect(b);
    return ok;
}

QString dump(QiConnection conn) {
    QStringList lines;
    for (const char *sql : { "SELECT noteId, title, body, done, rank FROM sync_note ORDER BY noteId",
                             "SELECT tagId, label, note FROM sync_tag ORDER BY tagId" }) {
        QSqlQuery q = conn.query();
        q.exec(QString::fromLatin1(sql));
        while (q.next()) {
            QStringList cols;
            for (int i = 0; i < q.record().count(); ++i)
                cols << (q.value(i).isNull() ? QStringLiteral("NULL") : q.value(i).toString());
            lines << cols.join(" | ");
        }
    }
    return lines.join("\n");
}

SyncNote loadNote(QiConnection conn, const QString &id) {
    SyncNote n;
    n.setConnection(conn);
    if (!n.load(QiWhere("noteId") == id))
        n.noteId = QVariant();
    return n;
}

bool saveNote(QiConnection conn, const QString &id, const QString &title) {
    SyncNote n;
    n.setConnection(conn);
    n.noteId = id;
    n.title = title;
    return n.save();
}

bool editNote(QiConnection conn, const QString &id, const QString &field, const QVariant &value) {
    SyncNote n = loadNote(conn, id);
    if (n.noteId->isNull())
        return false;
    qiMetaInfo<SyncNote>()->setValue(&n, field, value);
    return n.save();
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser args;
    args.addOption({ "url", "The server's base URL (default: start a QiSyncServer here).", "url" });
    args.addOption({ "token", "Bearer token to send (and require, for the built-in server).", "token" });
    args.addOption({ "schema", "Check QiSyncReplica::schema() against this file.", "path" });
    args.addOption({ "seed", "Seed for the random history.", "seed", "20261128" });
    args.addOption({ "steps", "Random steps.", "steps", "300" });
    args.process(app);

    QTemporaryDir dir;
    const QByteArray token = args.value("token").toUtf8();

    // The server: given, or ours.
    std::unique_ptr<QiSyncServer> server;
    QiConnection serverConn;
    QUrl url(args.value("url"));
    if (!args.isSet("url")) {
        serverConn = openSyncDatabase(QStringLiteral("e2e-server"), dir.filePath("server.db"));
        server = std::make_unique<QiSyncServer>(serverConn);
        if (!server->addModel<SyncNote>() || !server->addModel<SyncTag>() || !server->install()) {
            std::fprintf(stderr, "server install failed\n");
            return 1;
        }
        if (!token.isEmpty()) {
            const QByteArray wanted = "Bearer " + token;
            server->setAuthenticator([wanted](const QHttpServerRequest &r) {
                return r.value("Authorization") == wanted;
            });
        }
        const quint16 port = server->listen(QHostAddress::LocalHost, 0);
        url = QUrl(QStringLiteral("http://127.0.0.1:%1/sync").arg(port));
        check(port != 0, QStringLiteral("QiSyncServer listening on %1").arg(url.toString()));
    }
    std::printf("server: %s\n", qPrintable(url.toString()));

    auto a = makeDevice("a", dir.path(), url, token);
    auto b = makeDevice("b", dir.path(), url, token);
    auto c = makeDevice("c", dir.path(), url, token);
    if (!a || !b || !c) {
        std::fprintf(stderr, "device setup failed\n");
        return 1;
    }

    if (args.isSet("schema")) {
        QFile f(args.value("schema"));
        const bool read = f.open(QIODevice::ReadOnly);
        const QJsonObject expected = QJsonDocument::fromJson(f.readAll()).object();
        check(read && a->sync->replica().schema() == expected,
              QStringLiteral("QiSyncReplica::schema() matches %1").arg(args.value("schema")));
    }

    // Without the token: refused.
    if (!token.isEmpty()) {
        auto stranger = makeDevice("stranger", dir.path(), url, QByteArray("wrong"));
        bool failedRight = false;
        QObject::connect(stranger->sync.get(), &QiSync::failed,
                         [&](const QString &error, const QString &, int status) {
            failedRight = error == QLatin1String("unauthorized") && status == 401;
        });
        saveNote(stranger->conn, qiUlid(), "nope");
        syncAndWait(*stranger, 10000);
        check(failedRight, "a wrong token gets 401 unauthorized");
    }

    // A record and its child reach another device.
    const QString noteId = qiUlid();
    saveNote(a->conn, noteId, "from A");
    SyncTag tag;
    tag.setConnection(a->conn);
    tag.tagId = qiUlid();
    tag.label = "urgent";
    tag.note = QVariant(noteId);
    tag.save();
    check(syncAndWait(*a), "A pushes over HTTP");
    check(syncAndWait(*b), "B pulls over HTTP");
    check(loadNote(b->conn, noteId).title->toString() == "from A", "B has A's note");
    {
        SyncTag got;
        got.setConnection(b->conn);
        check(got.load(QiWhere("tagId") == tag.tagId->toString())
                  && got.note.get().toString() == noteId, "B has A's tag, pointing at A's note");
    }

    // Concurrent edits: A is told its edit lost.
    editNote(a->conn, noteId, "title", "A's title");
    QThread::msleep(5);
    editNote(b->conn, noteId, "title", "B's title");
    syncAndWait(*a);
    syncAndWait(*b);
    a->conflicts.clear();
    syncAndWait(*a);
    check(a->conflicts.size() == 1 && a->conflicts.first().remoteWon
              && a->conflicts.first().localValue.toString() == "A's title",
          "A is told its concurrent edit was replaced");
    check(loadNote(a->conn, noteId).title->toString() == "B's title", "the later edit wins on A");

    // A random history on three devices, synced on worker threads.
    std::vector<Device *> devices{ a.get(), b.get(), c.get() };
    QRandomGenerator rng(args.value("seed").toUInt());
    QStringList ids{ noteId };
    const int steps = args.value("steps").toInt();
    int syncs = 0, syncFailures = 0;
    for (int step = 0; step < steps; ++step) {
        Device &d = *devices[rng.bounded(3)];
        const int op = rng.bounded(100);
        if (op < 15) {
            const QString id = qiUlid();
            if (saveNote(d.conn, id, QStringLiteral("t%1").arg(step)))
                ids << id;
        } else if (op < 25) {
            const QString target = ids.at(rng.bounded(ids.size()));
            if (!loadNote(d.conn, target).noteId->isNull()) {
                SyncTag t;
                t.setConnection(d.conn);
                t.tagId = qiUlid();
                t.label = QStringLiteral("tag%1").arg(step);
                t.note = QVariant(target);
                t.save();
            }
        } else if (op < 80) {
            const char *fields[] = { "title", "body", "done", "rank" };
            const QString field = QString::fromLatin1(fields[rng.bounded(4)]);
            QVariant value = field == "done" ? QVariant(bool(rng.bounded(2)))
                           : field == "rank" ? QVariant(rng.bounded(1000))
                           : QVariant(QStringLiteral("%1@%2").arg(field).arg(step));
            editNote(d.conn, ids.at(rng.bounded(ids.size())), field, value);
        } else if (op < 88) {
            d.conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + ids.at(rng.bounded(ids.size())) + "'");
        } else {
            ++syncs;
            if (!syncAndWait(d))
                ++syncFailures;
        }
    }
    for (int round = 0; round < 2; ++round)
        for (Device *d : devices)
            if (!syncAndWait(*d))
                ++syncFailures;
    check(syncFailures == 0, QStringLiteral("%1 random syncs and 6 final ones succeeded").arg(syncs));
    const QString expected = dump(a->conn);
    check(!expected.isEmpty() && dump(b->conn) == expected && dump(c->conn) == expected,
          QStringLiteral("three devices converged after %1 random steps").arg(steps));
    if (server)
        check(dump(serverConn) == expected, "the server holds the same data");

    std::printf("%s (%d failed)\n", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    return g_failures ? 1 : 0;
}
