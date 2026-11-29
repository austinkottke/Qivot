#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QSqlRecord>
#include <QtTest/QtTest>
#include <memory>
#include <qivot.h>
#include "synctests.h"

// --- models ------------------------------------------------------------------

class SyncNote : public QiModel {
    QI_MODEL
public:
    QiField<QString> noteId;
    QiField<QString> title;
    QiField<QString> body;
    QiField<bool>    done;
    QiField<int>     rank;
};
QI_DECLARE_MODEL_NOID(SyncNote, "sync_note",
                      QI_FIELD(noteId, QiPrimary | QiNotNull),
                      QI_FIELD(title, QiNotNull),
                      QI_FIELD(body), QI_FIELD(done), QI_FIELD(rank));

class SyncTag : public QiModel {
    QI_MODEL
public:
    QiField<QString>                    tagId;
    QiField<QString>                    label;
    QiForeignKey<SyncNote, QiFkCascade> note;
};
QI_DECLARE_MODEL_NOID(SyncTag, "sync_tag",
                      QI_FIELD(tagId, QiPrimary | QiNotNull),
                      QI_FIELD(label), QI_FIELD(note));

// A model with Qivot's automatic timestamp, set on every save().
class SyncStamped : public QiModel {
    QI_MODEL
public:
    QiField<QString>   stampedId;
    QiField<QString>   title;
    QiField<QString>   body;
    QiField<QDateTime> updatedAt;
};
QI_DECLARE_MODEL_NOID(SyncStamped, "sync_stamped",
                      QI_FIELD(stampedId, QiPrimary | QiNotNull),
                      QI_FIELD(title), QI_FIELD(body), QI_FIELD(updatedAt));

// An ordinary auto-id model: can't be synced.
class SyncAutoId : public QiModel {
    QI_MODEL
public:
    QiField<QString> name;
};
QI_DECLARE_MODEL(SyncAutoId, "sync_auto", QI_FIELD(name));

// --- a node: one database + its replica ----------------------------------------

namespace {

struct Node {
    QString name;
    QiConnection conn;
    std::unique_ptr<QiSyncReplica> replica;

    QString nodeId() { return replica->nodeId(); }
};

int g_nodeCount = 0;

std::unique_ptr<Node> makeNode(const QString &label) {
    auto n = std::make_unique<Node>();
    n->name = QStringLiteral("sync-%1-%2").arg(label).arg(++g_nodeCount);
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", n->name);
    db.setDatabaseName(":memory:");
    if (!db.open() || !n->conn.open(db, false))
        return nullptr;
    n->conn.addModel<SyncNote>();
    n->conn.addModel<SyncTag>();
    n->conn.addModel<SyncStamped>();
    if (!n->conn.createTables())
        return nullptr;
    n->replica = std::make_unique<QiSyncReplica>(n->conn);
    if (!n->replica->addModel<SyncNote>() || !n->replica->addModel<SyncTag>()
        || !n->replica->addModel<SyncStamped>() || !n->replica->install()) {
        qWarning() << n->replica->lastError();
        return nullptr;
    }
    if (!label.startsWith("srv"))
        n->replica->setPushedSeq(0);                 // a device: nothing pushed yet
    return n;
}

/// What QiSync will do: push this device's unsynced edits, then pull everyone
/// else's, a page at a time. Returns the conflicts the device saw.
QList<QiSyncConflict> syncWith(Node &device, Node &server, int pageLimit = 1000,
                               bool *ok = nullptr) {
    QList<QiSyncConflict> conflicts;
    if (ok) *ok = false;
    QiSyncReplica &d = *device.replica;
    QiSyncReplica &s = *server.replica;

    // Push
    const qint64 pushed = d.pushedSeq();
    qint64 pushedTo = pushed;
    const QList<QiSyncChange> up = d.changesSince(pushed, d.nodeId(), QString(), 0, &pushedTo);
    if (!up.isEmpty()) {
        const QiSyncApplyResult r = s.apply(up);
        if (!r.ok) {
            qWarning() << "push failed:" << r.error << r.message;
            return conflicts;
        }
    }
    d.setPushedSeq(pushedTo);
    d.observeClock(s.clock());

    // Pull
    qint64 since = d.state("pulled").toLongLong();
    bool more = true;
    while (more) {
        qint64 cursor = since;
        const QList<QiSyncChange> down = s.changesSince(since, QString(), d.nodeId(), pageLimit, &cursor, &more);
        const QiSyncApplyResult r = d.apply(down);
        if (!r.ok) {
            qWarning() << "pull failed:" << r.error << r.message;
            return conflicts;
        }
        conflicts << r.conflicts;
        since = cursor;
        d.setState("pulled", QString::number(since));
    }
    d.observeClock(s.clock());
    if (ok) *ok = true;
    return conflicts;
}

bool saveNote(Node &n, const QString &id, const QString &title, const QString &body = QString()) {
    SyncNote note;
    note.setConnection(n.conn);
    note.noteId = id;
    note.title = title;
    if (!body.isNull())
        note.body = body;
    return note.save();
}

/// Load a note, or a note with an empty id if it isn't there.
SyncNote loadNote(Node &n, const QString &id) {
    SyncNote note;
    note.setConnection(n.conn);
    if (!note.load(QiWhere("noteId") == id))
        note.noteId = QVariant();
    return note;
}

bool editNote(Node &n, const QString &id, const QString &field, const QVariant &value) {
    SyncNote note = loadNote(n, id);
    if (note.noteId->isNull())
        return false;
    qiMetaInfo<SyncNote>()->setValue(&note, field, value);
    return note.save();
}

/// Every synced row, as text, for comparing nodes.
QString dump(Node &n) {
    QStringList lines;
    for (const char *sql : { "SELECT noteId, title, body, done, rank FROM sync_note ORDER BY noteId",
                             "SELECT tagId, label, note FROM sync_tag ORDER BY tagId" }) {
        QSqlQuery q = n.conn.query();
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

int fieldRows(Node &n, const QString &where = QString()) {
    QSqlQuery q = n.conn.query();
    q.exec("SELECT count(*) FROM qivot_sync_fields" + (where.isEmpty() ? QString() : " WHERE " + where));
    return q.next() ? q.value(0).toInt() : -1;
}

} // namespace

// --- ULIDs ---------------------------------------------------------------------

void SyncTests::ulidFormat() {
    const QString id = qiUlid();
    QCOMPARE(id.size(), 26);
    QVERIFY(QRegularExpression("^[0-9A-HJKMNP-TV-Z]{26}$").match(id).hasMatch());
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    QVERIFY(qAbs(qiUlidTime(id) - now) < 5000);

    const qint64 when = QDateTime::fromString("2026-03-04T05:06:07.123Z", Qt::ISODateWithMs).toMSecsSinceEpoch();
    QCOMPARE(qiUlidTime(qiUlid(when)), when);
    QCOMPARE(qiUlid(0).left(10), QString("0000000000"));
    QCOMPARE(qiUlidTime("not a ulid"), qint64(-1));
    QCOMPARE(qiUlidTime("8ZZZZZZZZZZZZZZZZZZZZZZZZZ"), qint64(-1));   // past 48 bits
    QCOMPARE(qiUlidTime("01JD3Q7Z8X5V0K2M4N6P8R0TIU"), qint64(-1));   // I and U aren't Crockford
}

void SyncTests::ulidSortsAndIsUnique() {
    QStringList ids;
    for (int i = 0; i < 5000; ++i)
        ids << qiUlid();
    for (int i = 1; i < ids.size(); ++i)
        QVERIFY2(ids.at(i - 1) < ids.at(i), qPrintable(ids.at(i - 1) + " !< " + ids.at(i)));
    QCOMPARE(QSet<QString>(ids.begin(), ids.end()).size(), ids.size());
}

// --- capture -------------------------------------------------------------------

void SyncTests::rejectsModelsWithoutStringKey() {
    QiSyncReplica replica;
    QVERIFY(!replica.addModel<SyncAutoId>());
    QVERIFY(replica.lastError().contains("primary key"));
    QVERIFY(replica.addModel<SyncNote>());
    QVERIFY(!replica.addModel<SyncNote>());          // twice
}

void SyncTests::capturesEveryWrite() {
    auto a = makeNode("cap");
    QVERIFY(a);
    const QString id = qiUlid();

    // Insert: every synced column gets a version.
    QVERIFY(saveNote(*a, id, "first", "body"));
    QCOMPARE(fieldRows(*a, "pk = '" + id + "'"), 4);     // title, body, done, rank
    const qint64 afterInsert = a->replica->lastSeq();

    // Update one field: only that field moves.
    QVERIFY(editNote(*a, id, "title", "second"));
    QSqlQuery q = a->conn.query();
    q.exec("SELECT col FROM qivot_sync_fields WHERE seq > " + QString::number(afterInsert));
    QStringList moved;
    while (q.next()) moved << q.value(0).toString();
    QCOMPARE(moved, QStringList{ "title" });

    // Saving with nothing changed records nothing.
    const qint64 before = a->replica->lastSeq();
    QVERIFY(editNote(*a, id, "title", "second"));
    QCOMPARE(a->replica->lastSeq(), before);

    // A bulk update through Qivot is captured.
    QVERIFY(SyncNote::objects(a->conn).update(QVariantMap{ { "done", true } }) >= 1);
    QVERIFY(a->replica->lastSeq() > before);

    // So is raw SQL.
    const qint64 beforeRaw = a->replica->lastSeq();
    QVERIFY(a->conn.query().exec("UPDATE sync_note SET rank = 7"));
    QVERIFY(a->replica->lastSeq() > beforeRaw);

    // Delete leaves a tombstone.
    QVERIFY(a->conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + id + "'"));
    QCOMPARE(fieldRows(*a, "pk = '" + id + "' AND col = '_deleted'"), 1);

    // Stamps only grow.
    q = a->conn.query();
    q.exec("SELECT hlc FROM qivot_sync_fields ORDER BY seq");
    qint64 last = 0;
    while (q.next()) {
        QVERIFY(q.value(0).toLongLong() > last);
        last = q.value(0).toLongLong();
    }
}

void SyncTests::keyCannotChange() {
    auto a = makeNode("key");
    QVERIFY(a);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "t"));
    QSqlQuery q = a->conn.query();
    QVERIFY(!q.exec("UPDATE sync_note SET noteId = 'other' WHERE noteId = '" + id + "'"));
    QVERIFY(q.lastError().text().contains("primary key"));
}

// --- two devices ---------------------------------------------------------------

void SyncTests::newRecordReachesOtherDevice() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "Shopping", "milk, eggs"));

    bool ok = false;
    syncWith(*a, *server, 1000, &ok); QVERIFY(ok);
    syncWith(*b, *server, 1000, &ok); QVERIFY(ok);

    SyncNote n = loadNote(*b, id);
    QCOMPARE(n.title->toString(), QString("Shopping"));
    QCOMPARE(n.body->toString(), QString("milk, eggs"));
    QCOMPARE(dump(*a), dump(*b));
    QCOMPARE(dump(*a), dump(*server));

    // Receiving isn't recorded as a local edit: B has nothing to push.
    QVERIFY(b->replica->changesSince(0, b->nodeId()).isEmpty());
}

void SyncTests::differentFieldsBothSurvive() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "draft", "v1"));
    syncWith(*a, *server); syncWith(*b, *server);

    // Both offline: A changes the title, B the body.
    QVERIFY(editNote(*a, id, "title", "final"));
    QVERIFY(editNote(*b, id, "body", "v2"));

    QVERIFY(syncWith(*a, *server).isEmpty());
    QVERIFY(syncWith(*b, *server).isEmpty());   // different fields: no conflict
    syncWith(*a, *server);

    for (Node *n : { a.get(), b.get(), server.get() }) {
        SyncNote note = loadNote(*n, id);
        QCOMPARE(note.title->toString(), QString("final"));
        QCOMPARE(note.body->toString(), QString("v2"));
    }
}

void SyncTests::sameFieldLaterEditWins() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "start"));
    syncWith(*a, *server); syncWith(*b, *server);

    QVERIFY(editNote(*a, id, "title", "from A"));
    QTest::qWait(5);                                     // B's edit is later
    QVERIFY(editNote(*b, id, "title", "from B"));

    QVERIFY(syncWith(*a, *server).isEmpty());
    QVERIFY(syncWith(*b, *server).isEmpty());          // B's edit wins: B lost nothing
    // A is told its edit was replaced by one made without seeing it.
    const QList<QiSyncConflict> seen = syncWith(*a, *server);
    QCOMPARE(seen.size(), 1);
    QCOMPARE(seen.first().col, QString("title"));
    QCOMPARE(seen.first().localValue.toString(), QString("from A"));
    QCOMPARE(seen.first().remoteValue.toString(), QString("from B"));
    QVERIFY(seen.first().remoteWon);

    // An edit made after seeing the other one is not a conflict.
    QVERIFY(editNote(*a, id, "title", "A again, having seen B"));
    QVERIFY(syncWith(*a, *server).isEmpty());
    QVERIFY(syncWith(*b, *server).isEmpty());

    for (Node *n : { a.get(), b.get(), server.get() })
        QCOMPARE(loadNote(*n, id).title->toString(), QString("A again, having seen B"));
}

void SyncTests::clockSkewRespectsCausality() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    QVERIFY(b->replica->setClockOffset(-3600 * 1000));   // B's clock is an hour slow

    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "start"));
    QVERIFY(editNote(*a, id, "title", "A's edit"));
    syncWith(*a, *server);
    syncWith(*b, *server);                               // B sees A's edit...
    QVERIFY(editNote(*b, id, "title", "B's reply"));     // ...then edits after it
    syncWith(*b, *server);
    syncWith(*a, *server);

    // Despite its slow clock, B's later edit wins everywhere.
    for (Node *n : { a.get(), b.get(), server.get() })
        QCOMPARE(loadNote(*n, id).title->toString(), QString("B's reply"));
}

void SyncTests::deleteIsFinal() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "doomed"));
    syncWith(*a, *server); syncWith(*b, *server);

    QVERIFY(a->conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + id + "'"));
    QTest::qWait(5);
    QVERIFY(editNote(*b, id, "body", "edited after the delete"));   // later, but loses

    syncWith(*b, *server);
    syncWith(*a, *server);
    syncWith(*b, *server);

    for (Node *n : { a.get(), b.get(), server.get() })
        QVERIFY2(loadNote(*n, id).noteId->isNull(), qPrintable(n->name));
    // ...and stays deleted when the old edit is pushed again.
    QList<QiSyncChange> stale;
    QiSyncChange c; c.table = "sync_note"; c.pk = id; c.col = "body";
    c.hlc = server->replica->clock() + 1000000; c.node = "ZZZZ"; c.value = "zombie";
    stale << c;
    QVERIFY(server->replica->apply(stale).ok);
    QVERIFY(loadNote(*server, id).noteId->isNull());
}

void SyncTests::deleteMeetsUnsyncedEdit() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "doomed"));
    syncWith(*a, *server); syncWith(*b, *server);

    QVERIFY(a->conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + id + "'"));
    syncWith(*a, *server);
    QTest::qWait(5);                                          // B edits after the delete
    QVERIFY(editNote(*b, id, "title", "my unsynced edit"));

    // B pushes its edit (the server ignores it: the record is deleted), then
    // learns of the delete, and is told its edit was lost.
    const QList<QiSyncConflict> seen = syncWith(*b, *server);
    QVERIFY(loadNote(*b, id).noteId->isNull());
    QCOMPARE(seen.size(), 1);
    QCOMPARE(seen.first().col, QString("title"));
    QCOMPARE(seen.first().localValue.toString(), QString("my unsynced edit"));
    QVERIFY(seen.first().remoteWon);

    // A delete that arrives after edits it can't have seen reports them as lost.
    auto d = makeNode("d");
    QVERIFY(d);
    const QString id2 = qiUlid();
    QVERIFY(saveNote(*d, id2, "mine"));
    QList<QiSyncChange> del;
    QiSyncChange x; x.table = "sync_note"; x.pk = id2; x.col = "_deleted";
    x.hlc = 1; x.node = "REMOTE"; x.value = true;           // made long before D's edits
    del << x;
    const QiSyncApplyResult r = d->replica->apply(del);
    QVERIFY(r.ok);
    QVERIFY(!r.conflicts.isEmpty());
    QVERIFY(r.conflicts.first().remoteWon);
    QVERIFY(loadNote(*d, id2).noteId->isNull());
}

void SyncTests::repeatedPushChangesNothing() {
    auto server = makeNode("srv"); auto a = makeNode("a");
    QVERIFY(server && a);
    for (int i = 0; i < 5; ++i)
        QVERIFY(saveNote(*a, qiUlid(), QString("n%1").arg(i)));
    const QList<QiSyncChange> up = a->replica->changesSince(0, a->nodeId());
    QVERIFY(!up.isEmpty());

    QiSyncApplyResult first = server->replica->apply(up);
    QVERIFY(first.ok);
    QCOMPARE(first.accepted, up.size());
    const qint64 seq = server->replica->lastSeq();
    const QString state = dump(*server);

    QiSyncApplyResult again = server->replica->apply(up);   // the reply was lost
    QVERIFY(again.ok);
    QCOMPARE(again.accepted, 0);
    QCOMPARE(again.ignored, up.size());
    QCOMPARE(server->replica->lastSeq(), seq);
    QCOMPARE(dump(*server), state);
}

void SyncTests::childBeforeParent() {
    auto server = makeNode("srv");
    QVERIFY(server);
    const QString noteId = qiUlid(), tagId = qiUlid();
    QList<QiSyncChange> batch;
    auto change = [&](const QString &table, const QString &pk, const QString &col, const QVariant &v) {
        QiSyncChange c; c.table = table; c.pk = pk; c.col = col;
        c.hlc = (QDateTime::currentMSecsSinceEpoch() << 16) + batch.size(); c.node = "DEVICE"; c.value = v;
        batch << c;
    };
    change("sync_tag", tagId, "label", "urgent");                // the child first
    change("sync_tag", tagId, "note", noteId);
    change("sync_note", noteId, "title", "parent");
    const QiSyncApplyResult r = server->replica->apply(batch);
    QVERIFY2(r.ok, qPrintable(r.message));

    // A child whose parent never arrives fails the whole batch.
    QList<QiSyncChange> orphan;
    QiSyncChange c; c.table = "sync_tag"; c.pk = qiUlid(); c.col = "note";
    c.hlc = server->replica->clock() + 1; c.node = "DEVICE"; c.value = "no-such-note";
    orphan << c;
    const QString before = dump(*server);
    QVERIFY(!server->replica->apply(orphan).ok);
    QCOMPARE(dump(*server), before);
}

void SyncTests::unknownTableOrColumnRejected() {
    auto server = makeNode("srv");
    QVERIFY(server);
    QiSyncChange c; c.table = "nope"; c.pk = "x"; c.col = "a"; c.hlc = 1; c.node = "N"; c.value = 1;
    QiSyncApplyResult r = server->replica->apply({ c });
    QVERIFY(!r.ok);
    QCOMPARE(r.error, QString("unknown_table"));
    c.table = "sync_note"; c.col = "colour";
    r = server->replica->apply({ c });
    QCOMPARE(r.error, QString("unknown_column"));
}

void SyncTests::timestampsDontConflict() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString id = qiUlid();
    auto save = [&](Node &n, const char *field, const QString &value) {
        SyncStamped s;
        s.setConnection(n.conn);
        if (!s.load(QiWhere("stampedId") == id))
            s.stampedId = id;
        qiMetaInfo<SyncStamped>()->setValue(&s, field, value);
        return s.save();                               // stamps updatedAt
    };
    QVERIFY(save(*a, "title", "start"));
    syncWith(*a, *server); syncWith(*b, *server);

    // Different fields, offline: both stamp updatedAt, but nobody lost anything.
    QVERIFY(save(*a, "title", "A's title"));
    QTest::qWait(5);
    QVERIFY(save(*b, "body", "B's body"));
    QVERIFY(syncWith(*a, *server).isEmpty());
    QVERIFY(syncWith(*b, *server).isEmpty());
    QVERIFY(syncWith(*a, *server).isEmpty());

    SyncStamped got;
    got.setConnection(a->conn);
    QVERIFY(got.load(QiWhere("stampedId") == id));
    QCOMPARE(got.title->toString(), QString("A's title"));
    QCOMPARE(got.body->toString(), QString("B's body"));
    QVERIFY(got.updatedAt->toDateTime().isValid());    // the newer stamp, from B
}

void SyncTests::orphanFollowsDeletedParent() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    const QString noteId = qiUlid();
    QVERIFY(saveNote(*a, noteId, "parent"));
    syncWith(*a, *server); syncWith(*b, *server);

    // Offline: A deletes the note; B tags it.
    QVERIFY(a->conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + noteId + "'"));
    SyncTag tag;
    tag.setConnection(b->conn);
    const QString tagId = qiUlid();
    tag.tagId = tagId;
    tag.label = "late";
    tag.note = QVariant(noteId);
    QVERIFY(tag.save());

    bool ok = false;
    syncWith(*a, *server, 1000, &ok); QVERIFY(ok);
    syncWith(*b, *server, 1000, &ok); QVERIFY(ok);     // the server drops the orphan tag
    syncWith(*a, *server, 1000, &ok); QVERIFY(ok);
    syncWith(*b, *server, 1000, &ok); QVERIFY(ok);

    for (Node *n : { a.get(), b.get(), server.get() }) {
        QCOMPARE(SyncTag::objects(n->conn).count(), 0);
        QCOMPARE(SyncNote::objects(n->conn).count(), 0);
    }
    QCOMPARE(fieldRows(*server, "pk = '" + tagId + "' AND col = '_deleted'"), 1);
}

void SyncTests::pagedPull() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    {
        QiTransaction tx(a->conn);
        for (int i = 0; i < 2500; ++i)
            QVERIFY(saveNote(*a, qiUlid(), QString("note %1").arg(i)));
        QVERIFY(tx.commit());
    }
    bool ok = false;
    syncWith(*a, *server, 1000, &ok); QVERIFY(ok);

    // Pull in pages of 300 fields.
    int pages = 0;
    qint64 since = 0;
    bool more = true;
    while (more) {
        qint64 cursor = since;
        const QList<QiSyncChange> page = server->replica->changesSince(since, QString(), b->nodeId(), 300, &cursor, &more);
        QVERIFY(b->replica->apply(page).ok);
        QVERIFY(cursor > since || !more);
        since = cursor;
        ++pages;
    }
    QVERIFY(pages > 5);
    QCOMPARE(SyncNote::objects(b->conn).count(), 2500);
    QCOMPARE(dump(*a), dump(*b));
}

void SyncTests::liveModelsHearIncomingChanges() {
    auto server = makeNode("srv"); auto a = makeNode("a"); auto b = makeNode("b");
    QVERIFY(server && a && b);
    QList<QiChange> heard;
    b->conn.addRowChangeHook([&](const QiChange &c) { heard << c; });

    const QString id = qiUlid();
    QVERIFY(saveNote(*a, id, "hello"));
    syncWith(*a, *server); syncWith(*b, *server);
    QCOMPARE(heard.size(), 1);
    QCOMPARE(heard.first().table, QString("sync_note"));
    QCOMPARE(heard.first().kind, QiChange::Inserted);
    QCOMPARE(heard.first().id.toString(), id);

    QVERIFY(editNote(*a, id, "title", "changed"));
    syncWith(*a, *server); syncWith(*b, *server);
    QCOMPARE(heard.last().kind, QiChange::Updated);

    QVERIFY(a->conn.query().exec("DELETE FROM sync_note"));
    syncWith(*a, *server); syncWith(*b, *server);
    QCOMPARE(heard.last().kind, QiChange::Removed);
}

void SyncTests::randomEditsConverge() {
    // Fixed seeds: reproducible. Each is a different history of edits and syncs.
    for (quint32 seed : { 20261128u, 1u, 2u, 3u, 4u, 5u, 6u, 7u }) {
        runRandomHistory(seed);
        if (QTest::currentTestFailed()) {
            qWarning() << "diverged with seed" << seed;
            return;
        }
    }
}

void SyncTests::runRandomHistory(quint32 seed) {
    auto server = makeNode("srv");
    std::vector<std::unique_ptr<Node>> devices;
    for (int i = 0; i < 3; ++i)
        devices.push_back(makeNode(QString("dev%1").arg(i)));
    QVERIFY(server);
    for (auto &d : devices) QVERIFY(d);

    QRandomGenerator rng(seed);
    QStringList ids;
    QStringList tagIds;
    for (int step = 0; step < 400; ++step) {
        Node &d = *devices[rng.bounded(int(devices.size()))];
        const int op = rng.bounded(100);
        if (op < 15 || ids.isEmpty()) {
            const QString id = qiUlid();
            if (saveNote(d, id, QString("t%1").arg(step), QString("b%1").arg(step)))
                ids << id;
        } else if (op < 25) {
            // A tag on a note this device has.
            const QString noteId = ids.at(rng.bounded(ids.size()));
            if (!loadNote(d, noteId).noteId->isNull()) {
                SyncTag tag;
                tag.setConnection(d.conn);
                tag.tagId = qiUlid();
                tag.label = QString("tag%1").arg(step);
                tag.note = QVariant(noteId);
                if (tag.save())
                    tagIds << tag.tagId->toString();
            }
        } else if (op < 80) {
            const QString id = ids.at(rng.bounded(ids.size()));
            const char *fields[] = { "title", "body", "done", "rank" };
            const QString field = QString::fromLatin1(fields[rng.bounded(4)]);
            QVariant value;
            if (field == "done") value = bool(rng.bounded(2));
            else if (field == "rank") value = rng.bounded(1000);
            else value = QString("%1@%2").arg(field).arg(step);
            editNote(d, id, field, value);                    // may be gone here: fine
        } else if (op < 88) {
            const QString id = ids.at(rng.bounded(ids.size()));
            d.conn.query().exec("DELETE FROM sync_note WHERE noteId = '" + id + "'");
        } else {
            bool ok = false;
            syncWith(d, *server, 50, &ok);
            QVERIFY(ok);
        }
    }
    // Everyone syncs until nothing moves.
    for (int round = 0; round < 2; ++round) {
        for (auto &d : devices) {
            bool ok = false;
            syncWith(*d, *server, 50, &ok);
            QVERIFY(ok);
        }
    }
    const QString expected = dump(*server);
    QVERIFY(!expected.isEmpty());
    for (auto &d : devices)
        QCOMPARE(dump(*d), expected);
}

// --- through the wire ----------------------------------------------------------

namespace {

/// A database connection with the sync models' tables.
QiConnection openDatabase(const QString &label, const QString &path = QStringLiteral(":memory:")) {
    const QString name = QStringLiteral("syncw-%1-%2").arg(label).arg(++g_nodeCount);
    QSqlDatabase db = QSqlDatabase::addDatabase("QSQLITE", name);
    db.setDatabaseName(path);
    QiConnection conn;
    if (db.open() && conn.open(db, false)) {
        conn.addModel<SyncNote>();
        conn.addModel<SyncTag>();
        conn.createTables();
    }
    return conn;
}

struct Hub {
    QiConnection conn;
    std::unique_ptr<QiSyncHub> hub;
};

std::unique_ptr<Hub> makeHub(const QString &path = QStringLiteral(":memory:")) {
    auto h = std::make_unique<Hub>();
    h->conn = openDatabase("hub", path);
    h->hub = std::make_unique<QiSyncHub>(h->conn);
    if (!h->hub->addModel<SyncNote>() || !h->hub->addModel<SyncTag>() || !h->hub->install())
        return nullptr;
    return h;
}

struct Device {
    QiConnection conn;
    std::unique_ptr<QiSync> sync;
    QiSyncLocalTransport *transport = nullptr;    // owned by sync
};

std::unique_ptr<Device> makeDevice(QiSyncHub *hub, QObject *hubContext = nullptr,
                                   const QString &path = QStringLiteral(":memory:")) {
    auto d = std::make_unique<Device>();
    d->conn = openDatabase("dev", path);
    d->sync = std::make_unique<QiSync>(d->conn);
    if (!d->sync->addModel<SyncNote>() || !d->sync->addModel<SyncTag>() || !d->sync->install())
        return nullptr;
    d->transport = new QiSyncLocalTransport(hub, hubContext);
    d->sync->setTransport(d->transport);
    return d;
}

QString dumpConn(QiConnection conn) {
    Node n;
    n.conn = conn;
    return dump(n);
}

bool saveNoteOn(QiConnection conn, const QString &id, const QString &title) {
    SyncNote note;
    note.setConnection(conn);
    note.noteId = id;
    note.title = title;
    return note.save();
}

QString titleOn(QiConnection conn, const QString &id) {
    SyncNote note;
    note.setConnection(conn);
    return note.load(QiWhere("noteId") == id) ? note.title->toString() : QString();
}

} // namespace

void SyncTests::wireValuesRoundTrip() {
    QByteArray bytes("\x00\x01\xff zero", 8);
    const QList<QVariant> values = {
        QVariant(), QVariant(true), QVariant(false), QVariant(qint64(0)), QVariant(qint64(-42)),
        QVariant(qint64(1) << 53), QVariant((qint64(1) << 53) + 1), QVariant(std::numeric_limits<qint64>::max()),
        QVariant(std::numeric_limits<qint64>::min()), QVariant(0.1), QVariant(-2.5e300),
        QVariant(QString::fromUtf8("ünïcödé 😀")), QVariant(QString("")), QVariant(bytes), QVariant(QByteArray()),
    };
    for (const QVariant &v : values) {
        // Through text, as on the network.
        QJsonObject wrapped;
        wrapped.insert("v", QiSyncWire::encodeValue(v));
        const QJsonValue back = QJsonDocument::fromJson(QJsonDocument(wrapped).toJson()).object().value("v");
        QVariant decoded;
        QString error;
        QVERIFY2(QiSyncWire::decodeValue(back, &decoded, &error), qPrintable(error));
        if (!v.isValid()) {
            QVERIFY(!decoded.isValid());
        } else if (v.userType() == QMetaType::QByteArray) {
            QCOMPARE(decoded.toByteArray(), v.toByteArray());
        } else if (v.userType() == QMetaType::LongLong) {
            QCOMPARE(decoded.toLongLong(), v.toLongLong());
        } else if (v.userType() == QMetaType::Double) {
            QCOMPARE(decoded.toDouble(), v.toDouble());
        } else {
            QCOMPARE(decoded, v);
        }
    }
    // Big integers travel as {"$int": "..."}.
    QVERIFY(QiSyncWire::encodeValue(QVariant((qint64(1) << 53) + 1)).isObject());
    QVERIFY(QiSyncWire::encodeValue(QVariant(qint64(1) << 52)).isDouble());

    // A change with a base, through text.
    QiSyncChange c;
    c.table = "sync_note"; c.pk = qiUlid(); c.col = "title";
    c.hlc = (qint64(1) << 62) + 7; c.node = qiUlid(); c.value = "hi";
    c.baseHlc = (qint64(1) << 61) + 3; c.baseNode = qiUlid();
    const QJsonObject text = QJsonDocument::fromJson(
        QJsonDocument(QiSyncWire::encodeChange(c)).toJson()).object();
    QCOMPARE(text.value("hlc").toString(), QString::number(c.hlc));   // exact, as a string
    QiSyncChange d;
    QString error;
    QVERIFY(QiSyncWire::decodeChange(text, &d, &error));
    QCOMPARE(d.hlc, c.hlc);
    QCOMPARE(d.baseHlc, c.baseHlc);
    QCOMPARE(d.baseNode, c.baseNode);
    QCOMPARE(d.value.toString(), QString("hi"));
}

void SyncTests::wireRejectsMalformedInput() {
    QVariant v;
    QString error;
    QVERIFY(!QiSyncWire::decodeValue(QJsonObject{ { "$int", "12x" } }, &v, &error));
    QVERIFY(!QiSyncWire::decodeValue(QJsonObject{ { "$bytes", "not base64!" } }, &v, &error));
    QVERIFY(!QiSyncWire::decodeValue(QJsonObject{ { "other", 1 } }, &v, &error));
    QVERIFY(!QiSyncWire::decodeValue(QJsonArray{ 1 }, &v, &error));

    QiSyncChange c;
    QVERIFY(!QiSyncWire::decodeChange(QJsonObject{ { "table", "t" } }, &c, &error));
    QJsonObject noHlc{ { "table", "t" }, { "pk", "p" }, { "col", "c" }, { "node", "n" }, { "value", 1 } };
    QVERIFY(!QiSyncWire::decodeChange(noHlc, &c, &error));
    noHlc.insert("hlc", "-5");
    QVERIFY(!QiSyncWire::decodeChange(noHlc, &c, &error));
    noHlc.insert("hlc", "5");
    QVERIFY(QiSyncWire::decodeChange(noHlc, &c, &error));
    noHlc.insert("base", "yesterday");
    QVERIFY(!QiSyncWire::decodeChange(noHlc, &c, &error));
}

void SyncTests::hubAnswersBadRequests() {
    auto h = makeHub();
    QVERIFY(h);
    QiSyncHub &hub = *h->hub;

    QiSyncResponse r = hub.push(QJsonObject{ { "protocol", 2 }, { "node", "N" }, { "changes", QJsonArray() } });
    QCOMPARE(r.status, 409);
    QCOMPARE(r.error(), QString("protocol_mismatch"));

    r = hub.push(QJsonObject{ { "protocol", 1 }, { "changes", QJsonArray() } });
    QCOMPARE(r.status, 400);

    QJsonObject change{ { "table", "sync_note" }, { "pk", qiUlid() }, { "col", "colour" },
                        { "hlc", "100" }, { "value", "red" } };
    r = hub.push(QJsonObject{ { "protocol", 1 }, { "node", "N" }, { "changes", QJsonArray{ change } } });
    QCOMPARE(r.status, 422);
    QCOMPARE(r.error(), QString("unknown_column"));

    change.insert("col", "note");
    change.insert("table", "sync_tag");
    change.insert("value", "no-such-note");
    r = hub.push(QJsonObject{ { "protocol", 1 }, { "node", "N" }, { "changes", QJsonArray{ change } } });
    QCOMPARE(r.status, 422);
    QCOMPARE(r.error(), QString("invalid_data"));

    QCOMPARE(hub.pull("abc", "N").status, 400);
    QCOMPARE(hub.pull("0", "").status, 400);
    QCOMPARE(hub.pull("0", "N", "0").status, 400);
    r = hub.pull("0", "N");
    QCOMPARE(r.status, 200);
    QCOMPARE(r.body.value("protocol").toInt(), 1);
    QVERIFY(r.body.value("changes").isArray());
    QVERIFY(r.body.value("cursor").isString());
}

void SyncTests::devicesSyncThroughHub() {
    auto h = makeHub();
    auto a = makeDevice(h->hub.get());
    auto b = makeDevice(h->hub.get());
    QVERIFY(h && a && b);

    const QString id = qiUlid();
    QVERIFY(saveNoteOn(a->conn, id, "from A"));
    QSignalSpy synced(a->sync.get(), &QiSync::synced);
    QVERIFY(a->sync->sync());
    QCOMPARE(synced.count(), 1);
    QVERIFY(a->sync->lastStats().pushed >= 1);

    QVERIFY(b->sync->sync());
    QCOMPARE(titleOn(b->conn, id), QString("from A"));
    QVERIFY(b->sync->lastStats().pulled >= 1);

    // Concurrent edits to one field: the device whose edit lost is told.
    QVERIFY(editNote(*std::make_unique<Node>(Node{ "a", a->conn, nullptr }), id, "title", "A2"));
    QTest::qWait(5);
    QVERIFY(editNote(*std::make_unique<Node>(Node{ "b", b->conn, nullptr }), id, "title", "B2"));
    QSignalSpy conflicts(a->sync.get(), &QiSync::conflict);
    QVERIFY(a->sync->sync());
    QVERIFY(b->sync->sync());
    QVERIFY(a->sync->sync());
    QCOMPARE(conflicts.count(), 1);
    const QiSyncConflict c = conflicts.first().first().value<QiSyncConflict>();
    QCOMPARE(c.localValue.toString(), QString("A2"));
    QCOMPARE(c.remoteValue.toString(), QString("B2"));
    QVERIFY(c.remoteWon);
    QCOMPARE(a->sync->lastStats().conflicts, 1);

    QCOMPARE(dumpConn(a->conn), dumpConn(b->conn));
    QCOMPARE(dumpConn(a->conn), dumpConn(h->conn));
}

void SyncTests::offlineThenOnline() {
    auto h = makeHub();
    auto a = makeDevice(h->hub.get());
    QVERIFY(h && a);
    const QString id = qiUlid();
    QVERIFY(saveNoteOn(a->conn, id, "written offline"));

    a->transport->setOffline(true);
    QSignalSpy failed(a->sync.get(), &QiSync::failed);
    QVERIFY(!a->sync->sync());
    QCOMPARE(failed.count(), 1);
    QCOMPARE(failed.first().at(0).toString(), QString("network"));
    QCOMPARE(failed.first().at(2).toInt(), 0);
    QCOMPARE(a->sync->lastError(), QString("network"));
    QCOMPARE(titleOn(h->conn, id), QString());                 // nothing arrived

    a->transport->setOffline(false);
    QVERIFY(a->sync->sync());
    QCOMPARE(titleOn(h->conn, id), QString("written offline"));
}

namespace {
/// Delivers each push, then pretends the reply was lost, `failures` times.
class LosingTransport : public QiSyncTransport {
public:
    LosingTransport(QiSyncHub *hub, int failures) : m_inner(hub), m_failures(failures) {}
    QiSyncResponse push(const QJsonObject &body) override {
        QiSyncResponse r = m_inner.push(body);
        lastAccepted = r.body.value("accepted").toInt();
        lastIgnored = r.body.value("ignored").toInt();
        if (m_failures > 0) {
            --m_failures;
            QiSyncResponse lost;
            lost.status = 0;
            lost.body = QiSyncWire::errorBody("network", "reply lost");
            return lost;
        }
        return r;
    }
    QiSyncResponse pull(qint64 since, const QString &node, int limit) override {
        return m_inner.pull(since, node, limit);
    }
    int lastAccepted = 0;
    int lastIgnored = 0;
private:
    QiSyncLocalTransport m_inner;
    int m_failures;
};
} // namespace

void SyncTests::lostPushReplyIsHarmless() {
    auto h = makeHub();
    auto a = makeDevice(h->hub.get());
    QVERIFY(h && a);
    auto *losing = new LosingTransport(h->hub.get(), 1);
    a->sync->setTransport(losing);
    for (int i = 0; i < 3; ++i)
        QVERIFY(saveNoteOn(a->conn, qiUlid(), QString("n%1").arg(i)));

    QVERIFY(!a->sync->sync());                         // delivered, but the reply was lost
    QVERIFY(losing->lastAccepted > 0);
    const qint64 seq = h->hub->replica().lastSeq();

    QVERIFY(a->sync->sync());                          // pushed again
    QCOMPARE(losing->lastAccepted, 0);                 // the server already had it all
    QVERIFY(losing->lastIgnored > 0);
    QCOMPARE(h->hub->replica().lastSeq(), seq);
    QCOMPARE(SyncNote::objects(h->conn).count(), 3);
}

void SyncTests::pagedSyncThroughHub() {
    auto h = makeHub();
    auto a = makeDevice(h->hub.get());
    auto b = makeDevice(h->hub.get());
    QVERIFY(h && a && b);
    {
        QiTransaction tx(a->conn);
        for (int i = 0; i < 1200; ++i)
            QVERIFY(saveNoteOn(a->conn, qiUlid(), QString("note %1").arg(i)));
        QVERIFY(tx.commit());
    }
    a->sync->setPageLimit(150);
    b->sync->setPageLimit(150);
    QVERIFY(a->sync->sync());
    QVERIFY(b->sync->sync());
    QCOMPARE(SyncNote::objects(h->conn).count(), 1200);
    QCOMPARE(SyncNote::objects(b->conn).count(), 1200);
    QCOMPARE(dumpConn(a->conn), dumpConn(b->conn));
}

void SyncTests::autoSyncAfterLocalEdit() {
    auto h = makeHub();
    auto a = makeDevice(h->hub.get());
    QVERIFY(h && a);
    QSignalSpy synced(a->sync.get(), &QiSync::synced);
    a->sync->setAutoSync(60 * 1000);                     // the interval won't fire in this test
    const QString id = qiUlid();
    QVERIFY(saveNoteOn(a->conn, id, "auto"));
    QVERIFY(synced.wait(5000));                          // about a second after the edit
    QCOMPARE(titleOn(h->conn, id), QString("auto"));
    a->sync->setAutoSync(0);
}

namespace {
/// Records which threads its requests came from.
class ThreadRecordingTransport : public QiSyncTransport {
public:
    ThreadRecordingTransport(QiSyncTransport *inner, std::shared_ptr<QSet<QThread *>> threads)
        : m_inner(inner), m_threads(std::move(threads)) {}
    QiSyncResponse push(const QJsonObject &body) override {
        m_threads->insert(QThread::currentThread());
        return m_inner->push(body);
    }
    QiSyncResponse pull(qint64 since, const QString &node, int limit) override {
        m_threads->insert(QThread::currentThread());
        return m_inner->pull(since, node, limit);
    }
    QiSyncTransport *cloneForThread() const override {
        QiSyncTransport *inner = m_inner->cloneForThread();
        return inner ? new ThreadRecordingTransport(inner, m_threads) : nullptr;
    }
private:
    std::unique_ptr<QiSyncTransport> m_inner;
    std::shared_ptr<QSet<QThread *>> m_threads;
};
} // namespace

void SyncTests::workerThreadSync() {
    // File databases: the device syncs on a worker thread with its own connection.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    auto h = makeHub(dir.filePath("hub.db"));
    QVERIFY(h);
    auto a = makeDevice(h->hub.get(), this, dir.filePath("a.db"));
    auto b = makeDevice(h->hub.get(), this, dir.filePath("b.db"));
    QVERIFY(a && b);

    auto threads = std::make_shared<QSet<QThread *>>();
    a->sync->setTransport(new ThreadRecordingTransport(
        new QiSyncLocalTransport(h->hub.get(), this), threads));

    const QString id = qiUlid();
    QVERIFY(saveNoteOn(a->conn, id, "made on A"));

    QSignalSpy aSynced(a->sync.get(), &QiSync::synced);
    a->sync->syncNow();
    QVERIFY(a->sync->isSyncing());
    QVERIFY(aSynced.wait(10000));
    QVERIFY(!a->sync->isSyncing());
    // The requests came from a worker thread, not this one.
    QCOMPARE(threads->size(), 1);
    QVERIFY(!threads->contains(QThread::currentThread()));

    // B's live models hear the worker's write on their own connection.
    QList<QiChange> heard;
    b->conn.addRowChangeHook([&](const QiChange &c) { heard << c; }, this);
    QSignalSpy bSynced(b->sync.get(), &QiSync::synced);
    b->sync->syncNow();
    QVERIFY(bSynced.wait(10000));
    QCOMPARE(titleOn(b->conn, id), QString("made on A"));
    QTRY_VERIFY(!heard.isEmpty());
    QCOMPARE(heard.first().table, QString("sync_note"));

    // A second request while syncing runs once more afterwards.
    QVERIFY(saveNoteOn(b->conn, qiUlid(), "two"));
    b->sync->syncNow();
    b->sync->syncNow();
    QTRY_COMPARE_WITH_TIMEOUT(bSynced.count(), 3, 10000);
    QCOMPARE(SyncNote::objects(h->conn).count(), 2);
}
