// syncnotes: offline sync from the command line.
//
// Each --db file is one device. Edit notes on several devices while they're
// "offline", then sync them through a server and watch the edits merge.
//
//   syncnotes serve [--db server.db] [--port 8080] [--token SECRET]   (Qt 6.8+)
//   syncnotes --db phone.db add "Buy milk" ["note text"]
//   syncnotes --db phone.db list
//   syncnotes --db phone.db edit <id> title|body|done <value>
//   syncnotes --db phone.db delete <id>
//   syncnotes --db phone.db sync --server http://127.0.0.1:8080/sync [--token SECRET]
//   syncnotes schema                 (the sync schema, for server/node)
//
// <id> is the 6-character code `list` shows (the end of the note's ULID).

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <cstdio>
#include <qivot.h>
#include <qisynchttp.h>
#ifdef SYNCNOTES_WITH_SERVER
#include <QHttpServerRequest>
#include <qisyncserver.h>
#endif

// --- the model: a note, with a string key so devices can create them offline --

class Note : public QiModel {
    QI_MODEL
public:
    QiField<QString>   noteId;
    QiField<QString>   title;
    QiField<QString>   body;
    QiField<bool>      done;
    QiField<QDateTime> updatedAt;          // set by Qivot on every save()
};
QI_DECLARE_MODEL_NOID(Note, "note",
                      QI_FIELD(noteId, QiPrimary | QiNotNull),
                      QI_FIELD(title, QiNotNull),
                      QI_FIELD(body),
                      QI_FIELD(done),
                      QI_FIELD(updatedAt));

namespace {

void out(const QString &line) {
    std::printf("%s\n", qPrintable(line));
}

int fail(const QString &message) {
    std::fprintf(stderr, "syncnotes: %s\n", qPrintable(message));
    return 1;
}

QString shortId(const QString &id) {
    return id.right(6);
}

QiConnection openDatabase(const QString &path) {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"));
    db.setDatabaseName(path);
    QiConnection conn = QiConnection::defaultConnection();
    if (!db.open() || !conn.open(db))
        return conn;
    conn.addModel<Note>();
    conn.createTables();
    return conn;
}

/// The note whose id ends with `code`, if exactly one does.
bool findNote(const QString &code, Note *note, QString *why) {
    int matches = 0;
    const QiList<Note> notes = Note::objects().all();
    for (int i = 0; i < notes.size(); ++i) {
        Note *n = notes.at(i);
        if (n->noteId->toString().endsWith(code, Qt::CaseInsensitive)) {
            *note = *n;
            ++matches;
        }
    }
    if (matches == 1)
        return true;
    *why = matches ? QStringLiteral("%1 matches several notes; use more characters").arg(code)
                   : QStringLiteral("no note %1").arg(code);
    return false;
}

void printNotes() {
    const QiList<Note> notes = Note::objects().orderBy(QStringList{ "noteId" }).all();
    if (notes.size() == 0) {
        out(QStringLiteral("(no notes)"));
        return;
    }
    for (int i = 0; i < notes.size(); ++i) {
        Note *n = notes.at(i);
        QString line = QStringLiteral("%1  [%2] %3")
                           .arg(shortId(n->noteId->toString()),
                                n->done->toBool() ? QStringLiteral("x") : QStringLiteral(" "),
                                n->title->toString());
        if (!n->body->toString().isEmpty())
            line += QStringLiteral(" -- ") + n->body->toString();
        out(line);
    }
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    QCommandLineParser args;
    args.setApplicationDescription(QStringLiteral("Offline sync from the command line."));
    args.addHelpOption();
    args.addPositionalArgument(QStringLiteral("command"),
                               QStringLiteral("serve | add | list | edit | delete | sync | schema"));
    args.addOption({ "db", "This device's database file.", "file", "notes.db" });
    args.addOption({ "server", "The sync server's base URL (or $SYNCNOTES_SERVER).", "url",
                     qEnvironmentVariable("SYNCNOTES_SERVER", "http://127.0.0.1:8080/sync") });
    args.addOption({ "token", "Bearer token (or $SYNCNOTES_TOKEN).", "token",
                     qEnvironmentVariable("SYNCNOTES_TOKEN") });
    args.addOption({ "port", "serve: the port.", "port", "8080" });
    args.process(app);

    const QStringList pos = args.positionalArguments();
    if (pos.isEmpty())
        args.showHelp(2);
    const QString command = pos.first();

    QiConnection conn = openDatabase(args.value("db"));
    if (!conn.isOpen())
        return fail(QStringLiteral("cannot open %1").arg(args.value("db")));

    if (command == QLatin1String("serve")) {
#ifdef SYNCNOTES_WITH_SERVER
        QiSyncServer server(conn);
        if (!server.addModel<Note>() || !server.install())
            return fail(server.hub().replica().lastError());
        const QByteArray token = args.value("token").toUtf8();
        if (!token.isEmpty()) {
            server.setAuthenticator([token](const QHttpServerRequest &r) {
                return r.value("Authorization") == "Bearer " + token;
            });
        }
        QObject::connect(&server, &QiSyncServer::handled,
                         [](const QString &method, const QString &path, int status) {
            out(QStringLiteral("%1 %2 -> %3").arg(method, path).arg(status));
            std::fflush(stdout);
        });
        const quint16 port = server.listen(QHostAddress::LocalHost, quint16(args.value("port").toUInt()));
        if (!port)
            return fail(QStringLiteral("cannot listen on port %1").arg(args.value("port")));
        out(QStringLiteral("listening on http://127.0.0.1:%1/sync (database %2)").arg(port).arg(args.value("db")));
        std::fflush(stdout);
        return app.exec();
#else
        return fail(QStringLiteral("this build has no server (it needs Qt 6.8+ with HttpServer); "
                                   "try server/node instead"));
#endif
    }

    // Every other command is a device. Syncing is set up on every run; it's
    // cheap and safe to repeat.
    QiSync sync(conn);
    if (!sync.addModel<Note>() || !sync.install())
        return fail(sync.replica().lastError());

    if (command == QLatin1String("schema")) {
        std::printf("%s", QJsonDocument(sync.replica().schema()).toJson().constData());
        return 0;
    }

    if (command == QLatin1String("add")) {
        if (pos.size() < 2)
            return fail(QStringLiteral("add <title> [body]"));
        Note n;
        n.noteId = qiUlid();
        n.title = pos.at(1);
        if (pos.size() > 2)
            n.body = pos.at(2);
        n.done = false;
        if (!n.save())
            return fail(n.lastError().text());
        out(QStringLiteral("added %1").arg(shortId(n.noteId->toString())));
        return 0;
    }

    if (command == QLatin1String("list")) {
        printNotes();
        return 0;
    }

    if (command == QLatin1String("edit")) {
        if (pos.size() < 4)
            return fail(QStringLiteral("edit <id> title|body|done <value>"));
        Note n;
        QString why;
        if (!findNote(pos.at(1), &n, &why))
            return fail(why);
        const QString field = pos.at(2), value = pos.at(3);
        if (field == QLatin1String("title"))
            n.title = value;
        else if (field == QLatin1String("body"))
            n.body = value;
        else if (field == QLatin1String("done"))
            n.done = value == QLatin1String("yes") || value == QLatin1String("true") || value == QLatin1String("1");
        else
            return fail(QStringLiteral("you can edit title, body or done"));
        if (!n.save())
            return fail(n.lastError().text());
        out(QStringLiteral("edited %1").arg(shortId(n.noteId->toString())));
        return 0;
    }

    if (command == QLatin1String("delete")) {
        if (pos.size() < 2)
            return fail(QStringLiteral("delete <id>"));
        Note n;
        QString why;
        if (!findNote(pos.at(1), &n, &why))
            return fail(why);
        if (!n.remove())
            return fail(n.lastError().text());
        out(QStringLiteral("deleted %1").arg(shortId(n.noteId->toString())));
        return 0;
    }

    if (command == QLatin1String("sync")) {
        auto *http = new QiSyncHttpTransport(QUrl(args.value("server")));
        if (!args.value("token").isEmpty())
            http->setRawHeader("Authorization", "Bearer " + args.value("token").toUtf8());
        http->setTimeout(10000);
        sync.setTransport(http);

        QObject::connect(&sync, &QiSync::conflict, [](const QiSyncConflict &c) {
            if (c.remoteWon)
                out(QStringLiteral("conflict: note %1 %2: your \"%3\" was replaced by \"%4\", "
                                   "edited elsewhere at the same time")
                        .arg(shortId(c.pk), c.col, c.localValue.toString(),
                             c.remoteValue.isValid() ? c.remoteValue.toString()
                                                     : QStringLiteral("(deleted)")));
            else
                out(QStringLiteral("conflict: note %1 %2: kept your \"%3\" over \"%4\" from elsewhere")
                        .arg(shortId(c.pk), c.col, c.localValue.toString(), c.remoteValue.toString()));
        });
        if (!sync.sync())
            return fail(QStringLiteral("sync failed: %1 (%2)").arg(sync.lastError(), sync.lastMessage()));
        const QiSyncStats s = sync.lastStats();
        out(QStringLiteral("synced: sent %1 field(s), received %2").arg(s.pushed).arg(s.pulled));
        return 0;
    }

    return fail(QStringLiteral("unknown command %1").arg(command));
}
