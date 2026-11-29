#include <QJsonArray>
#include <QSet>
#include <functional>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <qitransaction.h>
#include "qisyncreplica.h"
#include "qiulid.h"

namespace {

QString qiSyncQuote(const QString &identifier) {
    QString q = identifier;
    q.replace(QLatin1Char('"'), QLatin1String("\"\""));
    return QLatin1Char('"') + q + QLatin1Char('"');
}

QString qiSyncLiteral(const QString &text) {
    QString q = text;
    q.replace(QLatin1Char('\''), QLatin1String("''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

/// Milliseconds since 1970 as SQLite sees "now", shifted by the test offset.
const char *const qiSyncNowMs =
    "(CAST((julianday('now') - 2440587.5) * 86400000.0 AS INTEGER) + \"offset\")";

/// Advance the clock and the sequence: one new stamp for one write.
/** HLC = max(last + 1, now_ms << 16). */
QString qiSyncStampSql() {
    return QStringLiteral("UPDATE qivot_sync_clock SET hlc = max(hlc + 1, %1 * 65536), "
                          "seq = seq + 1 WHERE id = 1;").arg(QString::fromLatin1(qiSyncNowMs));
}

/// "Unsynced": a field this node wrote that the server doesn't have yet. On a
/// server ('pushed' unset) nothing is.
const char *const qiSyncPushedSql =
    "COALESCE((SELECT CAST(value AS INTEGER) FROM qivot_sync_state WHERE key = 'pushed'), "
    "9223372036854775807)";

/// Record the fields listed by `columnsSelect` (rows with a `col` column) with
/// the stamp just taken. A field's base becomes the version it replaces, unless
/// that version is this node's own unsynced edit: then the earlier base stays,
/// so the server learns what this node last saw from elsewhere.
QString qiSyncRecordSql(const QString &table, const QString &pkExpr, const QString &columnsSelect) {
    const QString unsyncedOwn = QStringLiteral(
        "qivot_sync_fields.node = excluded.node AND qivot_sync_fields.seq > %1")
        .arg(QString::fromLatin1(qiSyncPushedSql));
    return QStringLiteral(
        "INSERT INTO qivot_sync_fields (tbl, pk, col, hlc, node, seq) "
        "SELECT %1, %2, x.col, c.hlc, (SELECT value FROM qivot_sync_state WHERE key = 'node'), c.seq "
        "FROM qivot_sync_clock c, (%3) x WHERE c.id = 1 "
        "ON CONFLICT (tbl, pk, col) DO UPDATE SET "
        "base_hlc = CASE WHEN %4 THEN qivot_sync_fields.base_hlc ELSE qivot_sync_fields.hlc END, "
        "base_node = CASE WHEN %4 THEN qivot_sync_fields.base_node ELSE qivot_sync_fields.node END, "
        "hlc = excluded.hlc, node = excluded.node, seq = excluded.seq;")
        .arg(qiSyncLiteral(table), pkExpr, columnsSelect, unsyncedOwn);
}

const char *const qiSyncNotApplying =
    "(SELECT applying FROM qivot_sync_clock WHERE id = 1) = 0";

struct QiSyncVersion {
    qint64 hlc = 0;
    QString node;
    qint64 seq = 0;
    qint64 baseHlc = 0;
    QString baseNode;

    bool same(const QiSyncChange &c) const { return hlc == c.hlc && node == c.node; }
    bool basedOn(const QiSyncChange &c) const { return baseHlc == c.hlc && baseNode == c.node; }
};

QString qiSyncRecordKey(const QString &table, const QString &pk) {
    return table + QLatin1Char('\x1f') + pk;
}

} // namespace

QiSyncReplica::QiSyncReplica(QiConnection connection) : m_connection(connection) {
}

bool QiSyncReplica::fail(const QString &message) {
    m_lastError = message;
    return false;
}

QString QiSyncReplica::lastError() const {
    return m_lastError;
}

bool QiSyncReplica::exec(const QString &sql, const QVariantList &binds, QSqlQuery *out) {
    QSqlQuery q = m_connection.query();
    if (!q.prepare(sql))
        return fail(QStringLiteral("%1 [%2]").arg(q.lastError().text(), sql));
    for (const QVariant &v : binds)
        q.addBindValue(v);
    if (!q.exec())
        return fail(QStringLiteral("%1 [%2]").arg(q.lastError().text(), sql));
    if (out)
        *out = q;
    return true;
}

bool QiSyncReplica::addModel(QiModelMetaInfo *metaInfo) {
    if (!metaInfo)
        return fail(QStringLiteral("addModel: no model"));
    const QString name = metaInfo->name();
    if (table(name))
        return fail(QStringLiteral("addModel: %1 is already synced").arg(name));

    const QStringList keys = metaInfo->primaryKeyFields();
    if (keys.size() != 1)
        return fail(QStringLiteral("%1: a synced model needs exactly one primary key field "
                                   "(QI_DECLARE_MODEL_NOID with QiPrimary)").arg(name));
    Table t;
    t.name = name;
    t.pk = keys.first();
    for (int i = 0; i < metaInfo->size(); ++i) {
        const QiModelMetaInfoField *f = metaInfo->at(i);
        if (f->name == t.pk) {
            if (f->type != QMetaType::QString)
                return fail(QStringLiteral("%1.%2: a synced model's primary key must be a string "
                                           "(fill it with qiUlid())").arg(name, f->name));
            continue;
        }
        t.columns << f->name;
        QiClause clause = f->clause;                     // copy: flag() is non-const
        if (clause.testFlag(QiClause::FOREIGN_KEY)) {
            auto *parent = static_cast<QiModelMetaInfo *>(clause.flag(QiClause::FOREIGN_KEY).value<void *>());
            if (parent)
                t.foreignKeys << ForeignKey{ f->name, parent->name() };
        }
    }
    if (t.columns.isEmpty())
        return fail(QStringLiteral("%1: a synced model needs at least one field besides its key").arg(name));
    m_tables << t;
    return true;
}

QStringList QiSyncReplica::tables() const {
    QStringList names;
    for (const Table &t : m_tables)
        names << t.name;
    return names;
}

QStringList QiSyncReplica::columns(const QString &name) const {
    const Table *t = table(name);
    return t ? t->columns : QStringList();
}

QJsonObject QiSyncReplica::schema() const {
    QJsonObject tables;
    for (const Table &t : m_tables) {
        QJsonObject parents;
        for (const ForeignKey &fk : t.foreignKeys) {
            if (table(fk.parentTable))
                parents.insert(fk.column, fk.parentTable);
        }
        QJsonObject entry;
        entry.insert(QStringLiteral("key"), t.pk);
        entry.insert(QStringLiteral("columns"), QJsonArray::fromStringList(t.columns));
        entry.insert(QStringLiteral("parents"), parents);
        tables.insert(t.name, entry);
    }
    QJsonObject out;
    out.insert(QStringLiteral("protocol"), 1);
    out.insert(QStringLiteral("tables"), tables);
    return out;
}

const QiSyncReplica::Table *QiSyncReplica::table(const QString &name) const {
    for (const Table &t : m_tables) {
        if (t.name == name)
            return &t;
    }
    return nullptr;
}

bool QiSyncReplica::install() {
    QiTransaction tx(m_connection);
    const char *const ddl[] = {
        "CREATE TABLE IF NOT EXISTS qivot_sync_state (key TEXT PRIMARY KEY, value TEXT)",
        "CREATE TABLE IF NOT EXISTS qivot_sync_clock ("
        " id INTEGER PRIMARY KEY CHECK (id = 1),"
        " hlc INTEGER NOT NULL DEFAULT 0,"
        " seq INTEGER NOT NULL DEFAULT 0,"
        " applying INTEGER NOT NULL DEFAULT 0,"
        " \"offset\" INTEGER NOT NULL DEFAULT 0)",
        "INSERT OR IGNORE INTO qivot_sync_clock (id) VALUES (1)",
        "UPDATE qivot_sync_clock SET applying = 0 WHERE id = 1",
        "CREATE TABLE IF NOT EXISTS qivot_sync_fields ("
        " tbl TEXT NOT NULL, pk TEXT NOT NULL, col TEXT NOT NULL,"
        " hlc INTEGER NOT NULL, node TEXT NOT NULL, seq INTEGER NOT NULL,"
        " base_hlc INTEGER, base_node TEXT,"
        " PRIMARY KEY (tbl, pk, col)) WITHOUT ROWID",
        "CREATE INDEX IF NOT EXISTS qivot_sync_fields_seq ON qivot_sync_fields (seq)",
    };
    for (const char *sql : ddl) {
        if (!exec(QString::fromLatin1(sql)))
            return false;
    }
    if (!exec(QStringLiteral("INSERT OR IGNORE INTO qivot_sync_state (key, value) VALUES ('node', ?)"),
              { qiUlid() }))
        return false;
    for (const Table &t : m_tables) {
        if (!installTriggers(t))
            return false;
    }
    if (!tx.commit())
        return fail(QStringLiteral("install: commit failed: %1").arg(m_connection.lastError().text()));
    m_nodeId.clear();
    return !nodeId().isEmpty();
}

bool QiSyncReplica::installTriggers(const Table &t) {
    const QString T = qiSyncQuote(t.name);
    const QString P = qiSyncQuote(t.pk);
    const QString prefix = QStringLiteral("qivot_sync_") + t.name;

    QStringList all, changed, anyChanged;
    for (const QString &c : t.columns) {
        all << QStringLiteral("SELECT %1 AS col").arg(qiSyncLiteral(c));
        const QString diff = QStringLiteral("OLD.%1 IS NOT NEW.%1").arg(qiSyncQuote(c));
        changed << QStringLiteral("SELECT %1 AS col WHERE %2").arg(qiSyncLiteral(c), diff);
        anyChanged << diff;
    }

    const QString stamp = qiSyncStampSql();
    const QString notApplying = QString::fromLatin1(qiSyncNotApplying);
    const QStringList statements = {
        // Replace the triggers, so a changed column list takes effect.
        QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(qiSyncQuote(prefix + "_ai")),
        QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(qiSyncQuote(prefix + "_au")),
        QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(qiSyncQuote(prefix + "_ad")),
        QStringLiteral("DROP TRIGGER IF EXISTS %1").arg(qiSyncQuote(prefix + "_bu")),

        QStringLiteral("CREATE TRIGGER %1 AFTER INSERT ON %2 WHEN %3 BEGIN %4 %5 END")
            .arg(qiSyncQuote(prefix + "_ai"), T, notApplying, stamp,
                 qiSyncRecordSql(t.name, "NEW." + P, all.join(" UNION ALL "))),

        QStringLiteral("CREATE TRIGGER %1 AFTER UPDATE ON %2 WHEN %3 AND (%4) BEGIN %5 %6 END")
            .arg(qiSyncQuote(prefix + "_au"), T, notApplying, anyChanged.join(" OR "), stamp,
                 qiSyncRecordSql(t.name, "NEW." + P, changed.join(" UNION ALL "))),

        QStringLiteral("CREATE TRIGGER %1 AFTER DELETE ON %2 WHEN %3 BEGIN %4 %5 END")
            .arg(qiSyncQuote(prefix + "_ad"), T, notApplying, stamp,
                 qiSyncRecordSql(t.name, "OLD." + P,
                                 QStringLiteral("SELECT %1 AS col").arg(qiSyncLiteral(QiSyncChange::deletedColumn())))),

        // Other nodes find a record by its key, so the key can't change.
        QStringLiteral("CREATE TRIGGER %1 BEFORE UPDATE OF %2 ON %3 WHEN OLD.%2 IS NOT NEW.%2 "
                       "BEGIN SELECT RAISE(ABORT, 'qivot sync: the primary key of a synced record cannot change'); END")
            .arg(qiSyncQuote(prefix + "_bu"), P, T),
    };
    for (const QString &sql : statements) {
        if (!exec(sql))
            return false;
    }
    return true;
}

QString QiSyncReplica::nodeId() {
    if (m_nodeId.isEmpty())
        m_nodeId = state(QStringLiteral("node"));
    return m_nodeId;
}

QString QiSyncReplica::state(const QString &key) {
    QSqlQuery q;
    if (!exec(QStringLiteral("SELECT value FROM qivot_sync_state WHERE key = ?"), { key }, &q))
        return QString();
    return q.next() ? q.value(0).toString() : QString();
}

bool QiSyncReplica::setState(const QString &key, const QString &value) {
    return exec(QStringLiteral("INSERT INTO qivot_sync_state (key, value) VALUES (?, ?) "
                               "ON CONFLICT (key) DO UPDATE SET value = excluded.value"),
                { key, value });
}

qint64 QiSyncReplica::pushedSeq() {
    return state(QStringLiteral("pushed")).toLongLong();
}

bool QiSyncReplica::setPushedSeq(qint64 seq) {
    return setState(QStringLiteral("pushed"), QString::number(seq));
}

qint64 QiSyncReplica::clock() {
    QSqlQuery q;
    if (!exec(QStringLiteral("SELECT hlc FROM qivot_sync_clock WHERE id = 1"), {}, &q) || !q.next())
        return 0;
    return q.value(0).toLongLong();
}

qint64 QiSyncReplica::lastSeq() {
    QSqlQuery q;
    if (!exec(QStringLiteral("SELECT seq FROM qivot_sync_clock WHERE id = 1"), {}, &q) || !q.next())
        return 0;
    return q.value(0).toLongLong();
}

bool QiSyncReplica::observeClock(qint64 hlc) {
    return exec(QStringLiteral("UPDATE qivot_sync_clock SET hlc = max(hlc, ?) WHERE id = 1"),
                { QVariant(hlc) });
}

bool QiSyncReplica::setClockOffset(qint64 ms) {
    return exec(QStringLiteral("UPDATE qivot_sync_clock SET \"offset\" = ? WHERE id = 1"),
                { QVariant(ms) });
}

qint64 QiSyncReplica::nextLocalStamp(qint64 atLeast) {
    QSqlQuery q;
    if (!exec(QStringLiteral("SELECT max(max(hlc, ?) + 1, %1 * 65536) FROM qivot_sync_clock WHERE id = 1")
                  .arg(QString::fromLatin1(qiSyncNowMs)),
              { QVariant(atLeast) }, &q) || !q.next())
        return atLeast + 1;
    return q.value(0).toLongLong();
}

QList<QiSyncChange> QiSyncReplica::recordChanges(const Table &t, const QString &pk, bool *ok) {
    QList<QiSyncChange> out;
    *ok = false;
    QSqlQuery v;
    if (!exec(QStringLiteral("SELECT col, hlc, node, base_hlc, base_node FROM qivot_sync_fields "
                             "WHERE tbl = ? AND pk = ?"), { t.name, pk }, &v))
        return out;
    QHash<QString, QiSyncChange> versions;
    while (v.next()) {
        QiSyncChange c;
        c.table = t.name; c.pk = pk; c.col = v.value(0).toString();
        c.hlc = v.value(1).toLongLong(); c.node = v.value(2).toString();
        c.baseHlc = v.value(3).toLongLong(); c.baseNode = v.value(4).toString();
        versions.insert(c.col, c);
    }
    *ok = true;

    const auto del = versions.constFind(QiSyncChange::deletedColumn());
    if (del != versions.constEnd()) {
        QiSyncChange c = *del;
        c.value = true;
        out << c;
        return out;
    }

    QStringList cols;
    for (const QString &c : t.columns)
        cols << qiSyncQuote(c);
    QSqlQuery row;
    if (!exec(QStringLiteral("SELECT %1 FROM %2 WHERE %3 = ?")
                  .arg(cols.join(", "), qiSyncQuote(t.name), qiSyncQuote(t.pk)),
              { pk }, &row)) {
        *ok = false;
        return out;
    }
    if (!row.next())
        return out;                                     // gone without a tombstone: nothing to send
    for (int i = 0; i < t.columns.size(); ++i) {
        const auto ver = versions.constFind(t.columns.at(i));
        if (ver == versions.constEnd())
            continue;                                   // never recorded: not synced yet
        QiSyncChange c = *ver;
        c.value = row.value(i);
        out << c;
    }
    return out;
}

QList<QiSyncChange> QiSyncReplica::changesSince(qint64 afterSeq, const QString &onlyNode,
                                                const QString &exceptNode, int limit,
                                                qint64 *cursor, bool *more, bool *success) {
    QList<QiSyncChange> out;
    if (cursor) *cursor = afterSeq;
    if (more) *more = false;
    if (success) *success = false;

    // One read transaction, so the records and the cursor agree.
    QiTransaction tx(m_connection);

    QString filter = QStringLiteral("seq > ?");
    QVariantList binds{ QVariant(afterSeq) };
    if (!onlyNode.isEmpty()) { filter += QStringLiteral(" AND node = ?");  binds << onlyNode; }
    if (!exceptNode.isEmpty()) { filter += QStringLiteral(" AND node <> ?"); binds << exceptNode; }

    QString sql = QStringLiteral("SELECT tbl, pk, seq FROM qivot_sync_fields WHERE %1 ORDER BY seq").arg(filter);
    QVariantList pageBinds = binds;
    if (limit > 0) {
        sql += QStringLiteral(" LIMIT ?");
        pageBinds << limit;
    }
    QSqlQuery q;
    if (!exec(sql, pageBinds, &q))
        return out;

    QList<QPair<QString, QString>> records;            // in first-touched order
    QSet<QString> listed;
    qint64 last = afterSeq;
    int rows = 0;
    while (q.next()) {
        ++rows;
        const QString tbl = q.value(0).toString();
        const QString pk = q.value(1).toString();
        last = qMax(last, q.value(2).toLongLong());
        if (!listed.contains(qiSyncRecordKey(tbl, pk))) {
            listed.insert(qiSyncRecordKey(tbl, pk));
            records << qMakePair(tbl, pk);
        }
    }

    bool remaining = false;
    if (limit > 0 && rows == limit) {
        QSqlQuery m;
        QVariantList moreBinds = binds;
        moreBinds[0] = QVariant(last);
        if (exec(QStringLiteral("SELECT 1 FROM qivot_sync_fields WHERE %1 LIMIT 1").arg(filter), moreBinds, &m))
            remaining = m.next();
    }
    // With nothing left to send, a pull's cursor moves past changes it skipped
    // (the requester's own), so the next pull starts from here.
    if (!remaining && onlyNode.isEmpty())
        last = qMax(last, lastSeq());

    // Each record goes out whole, after the records it points at (so a page
    // never holds a child without its parent).
    QSet<QString> emitted;
    bool ok = true;
    std::function<void(const QString &, const QString &)> emitRecord =
        [&](const QString &tbl, const QString &pk) {
        if (!ok || emitted.contains(qiSyncRecordKey(tbl, pk)))
            return;
        emitted.insert(qiSyncRecordKey(tbl, pk));
        const Table *t = table(tbl);
        if (!t)
            return;                                     // no longer synced here
        const QList<QiSyncChange> changes = recordChanges(*t, pk, &ok);
        for (const ForeignKey &fk : t->foreignKeys) {
            if (!table(fk.parentTable))
                continue;
            for (const QiSyncChange &c : changes) {
                if (c.col == fk.column && !c.value.isNull())
                    emitRecord(fk.parentTable, c.value.toString());
            }
        }
        out << changes;
    };
    for (const auto &rec : records)
        emitRecord(rec.first, rec.second);
    if (!ok)
        return QList<QiSyncChange>();
    tx.commit();

    if (cursor) *cursor = last;
    if (more) *more = remaining;
    if (success) *success = true;
    return out;
}

bool QiSyncReplica::resolveOrphans(qint64 *seq, qint64 *stamp, QList<QiChange> *notifications,
                                   QString *error) {
    const QString self = nodeId();
    // Each pass deletes the records whose parent is gone; that can orphan their
    // own children (when the key has no ON DELETE CASCADE), hence the loop.
    for (int pass = 0; pass < 64; ++pass) {
        QSqlQuery check;
        if (!exec(QStringLiteral("PRAGMA foreign_key_check"), {}, &check)) {
            *error = m_lastError;
            return false;
        }
        struct Orphan { QString table; qint64 rowid; int fkid; };
        QList<Orphan> orphans;
        while (check.next())
            orphans << Orphan{ check.value(0).toString(),
                               check.value(1).isNull() ? -1 : check.value(1).toLongLong(),
                               check.value(3).toInt() };
        if (orphans.isEmpty())
            return true;

        for (const Orphan &o : orphans) {
            const Table *t = table(o.table);
            if (!t || o.rowid < 0) {
                *error = QStringLiteral("%1 points at a record that doesn't exist").arg(o.table);
                return false;
            }
            QSqlQuery fkl;
            if (!exec(QStringLiteral("PRAGMA foreign_key_list(%1)").arg(qiSyncQuote(o.table)), {}, &fkl)) {
                *error = m_lastError;
                return false;
            }
            QString fromCol, parentTable;
            while (fkl.next()) {
                if (fkl.value(0).toInt() == o.fkid) {
                    parentTable = fkl.value(2).toString();
                    fromCol = fkl.value(3).toString();
                    break;
                }
            }
            QSqlQuery row;
            if (fromCol.isEmpty()
                || !exec(QStringLiteral("SELECT %1, %2 FROM %3 WHERE rowid = ?")
                             .arg(qiSyncQuote(t->pk), qiSyncQuote(fromCol), qiSyncQuote(o.table)),
                         { QVariant(o.rowid) }, &row)) {
                *error = m_lastError;
                return false;
            }
            if (!row.next())
                continue;                               // removed earlier in this pass
            const QString childPk = row.value(0).toString();
            const QVariant parentKey = row.value(1);

            QSqlQuery tomb;
            if (!exec(QStringLiteral("SELECT 1 FROM qivot_sync_fields WHERE tbl = ? AND pk = ? AND col = ?"),
                      { parentTable, parentKey.toString(), QiSyncChange::deletedColumn() }, &tomb)) {
                *error = m_lastError;
                return false;
            }
            if (!tomb.next()) {
                *error = QStringLiteral("%1 %2 points at %3 %4, which doesn't exist")
                             .arg(o.table, childPk, parentTable, parentKey.toString());
                return false;
            }

            // The parent was deleted, and deletes are final: so is this record.
            *stamp = nextLocalStamp(*stamp);
            ++*seq;
            if (!exec(QStringLiteral("DELETE FROM %1 WHERE %2 = ?").arg(qiSyncQuote(o.table), qiSyncQuote(t->pk)),
                      { childPk })
                || !exec(QStringLiteral("DELETE FROM qivot_sync_fields WHERE tbl = ? AND pk = ?"),
                         { o.table, childPk })
                || !exec(QStringLiteral("INSERT INTO qivot_sync_fields (tbl, pk, col, hlc, node, seq) "
                                        "VALUES (?, ?, ?, ?, ?, ?)"),
                         { o.table, childPk, QiSyncChange::deletedColumn(), QVariant(*stamp), self,
                           QVariant(*seq) })) {
                *error = m_lastError;
                return false;
            }
            *notifications << QiChange{ o.table, QiChange::Removed, childPk };
        }
    }
    *error = QStringLiteral("orphaned records kept appearing");
    return false;
}

QiSyncApplyResult QiSyncReplica::apply(const QList<QiSyncChange> &changes) {
    QiSyncApplyResult result;
    auto failWith = [&](const QString &code, const QString &message) {
        QiSyncApplyResult failed;
        failed.error = code;
        failed.message = message;
        m_lastError = message;
        return failed;
    };

    // Check everything first: a batch is all or nothing.
    for (const QiSyncChange &c : changes) {
        const Table *t = table(c.table);
        if (!t)
            return failWith(QStringLiteral("unknown_table"),
                            QStringLiteral("%1 is not synced").arg(c.table));
        if (!c.isDelete() && !t->columns.contains(c.col))
            return failWith(QStringLiteral("unknown_column"),
                            QStringLiteral("%1.%2 is not synced").arg(c.table, c.col));
        if (c.pk.isEmpty() || c.node.isEmpty())
            return failWith(QStringLiteral("bad_request"), QStringLiteral("a change has no pk or node"));
    }

    QiTransaction tx(m_connection);
    if (!exec(QStringLiteral("PRAGMA defer_foreign_keys = ON"))
        || !exec(QStringLiteral("UPDATE qivot_sync_clock SET applying = 1 WHERE id = 1")))
        return failWith(QStringLiteral("apply_failed"), m_lastError);

    qint64 seq = lastSeq();
    qint64 maxHlc = 0;

    // Group by record, keeping the order records first appear in.
    QList<QPair<QString, QString>> order;
    QHash<QString, QList<QiSyncChange>> byRecord;
    for (const QiSyncChange &c : changes) {
        const QString key = qiSyncRecordKey(c.table, c.pk);
        if (!byRecord.contains(key))
            order << qMakePair(c.table, c.pk);
        byRecord[key] << c;
        maxHlc = qMax(maxHlc, c.hlc);
    }

    QList<QiChange> notifications;
    auto conflict = [&](const Table *t, const QString &pk, const QString &col,
                        const QVariant &local, const QVariant &remote, bool remoteWon) {
        // Qivot stamps these on every save(): two concurrent edits always
        // "conflict" on them, and no person chose either value. They still
        // merge (the newer wins); they're just not worth telling anyone about.
        if (col == QLatin1String("updatedAt") || col == QLatin1String("createdAt"))
            return;
        QiSyncConflict c;
        c.table = t->name; c.pk = pk; c.col = col;
        c.localValue = local; c.remoteValue = remote; c.remoteWon = remoteWon;
        result.conflicts << c;
    };

    for (const auto &rec : order) {
        const Table *t = table(rec.first);
        const QList<QiSyncChange> incoming = byRecord.value(qiSyncRecordKey(rec.first, rec.second));

        QSqlQuery v;
        if (!exec(QStringLiteral("SELECT col, hlc, node, seq, base_hlc, base_node FROM qivot_sync_fields "
                                 "WHERE tbl = ? AND pk = ?"), { rec.first, rec.second }, &v))
            return failWith(QStringLiteral("apply_failed"), m_lastError);
        QHash<QString, QiSyncVersion> local;
        while (v.next()) {
            QiSyncVersion ver;
            ver.hlc = v.value(1).toLongLong();
            ver.node = v.value(2).toString();
            ver.seq = v.value(3).toLongLong();
            ver.baseHlc = v.value(4).toLongLong();
            ver.baseNode = v.value(5).toString();
            local.insert(v.value(0).toString(), ver);
        }

        // A deleted record stays deleted. An edit made after the delete is lost.
        const auto tomb = local.constFind(QiSyncChange::deletedColumn());
        if (tomb != local.constEnd()) {
            for (const QiSyncChange &c : incoming) {
                if (!c.isDelete() && c.hlc > tomb->hlc)
                    conflict(t, rec.second, c.col, QVariant(), c.value, false);
            }
            result.ignored += incoming.size();
            continue;
        }

        // The current row, for conflict reports.
        QHash<QString, QVariant> current;
        bool exists = false;
        {
            QStringList cols;
            for (const QString &c : t->columns)
                cols << qiSyncQuote(c);
            QSqlQuery row;
            if (!exec(QStringLiteral("SELECT %1 FROM %2 WHERE %3 = ?")
                          .arg(cols.join(", "), qiSyncQuote(t->name), qiSyncQuote(t->pk)),
                      { rec.second }, &row))
                return failWith(QStringLiteral("apply_failed"), m_lastError);
            if (row.next()) {
                exists = true;
                for (int i = 0; i < t->columns.size(); ++i)
                    current.insert(t->columns.at(i), row.value(i));
            }
        }

        // An incoming delete wins over everything. Edits it can't have seen
        // (made after it) are lost.
        const QiSyncChange *del = nullptr;
        for (const QiSyncChange &c : incoming) {
            if (c.isDelete() && (!del || c.isNewerThan(del->hlc, del->node)))
                del = &c;
        }
        if (del) {
            for (const QString &col : t->columns) {
                const auto lv = local.constFind(col);
                if (exists && lv != local.constEnd() && lv->hlc > del->hlc)
                    conflict(t, rec.second, col, current.value(col), QVariant(), true);
            }
            ++seq;
            if (!exec(QStringLiteral("DELETE FROM %1 WHERE %2 = ?").arg(qiSyncQuote(t->name), qiSyncQuote(t->pk)),
                      { rec.second })
                || !exec(QStringLiteral("DELETE FROM qivot_sync_fields WHERE tbl = ? AND pk = ?"),
                         { rec.first, rec.second })
                || !exec(QStringLiteral("INSERT INTO qivot_sync_fields (tbl, pk, col, hlc, node, seq) "
                                        "VALUES (?, ?, ?, ?, ?, ?)"),
                         { rec.first, rec.second, QiSyncChange::deletedColumn(),
                           QVariant(del->hlc), del->node, QVariant(seq) }))
                return failWith(QStringLiteral("apply_failed"), m_lastError);
            result.accepted += 1;
            result.ignored += incoming.size() - 1;
            if (exists)
                notifications << QiChange{ t->name, QiChange::Removed, rec.second };
            continue;
        }

        // Newest incoming version per field.
        QHash<QString, const QiSyncChange *> newest;
        for (const QiSyncChange &c : incoming) {
            const QiSyncChange *&slot = newest[c.col];
            if (!slot || c.isNewerThan(slot->hlc, slot->node))
                slot = &c;
        }
        result.ignored += incoming.size() - newest.size();

        QList<const QiSyncChange *> winners;
        for (const QString &col : t->columns) {             // column order, for stable SQL
            const QiSyncChange *c = newest.value(col);
            if (!c)
                continue;
            const auto lv = local.constFind(col);
            const bool known = lv != local.constEnd();
            if (known && lv->same(*c)) {                    // seen it already
                ++result.ignored;
                continue;
            }
            const bool wins = !known || c->isNewerThan(lv->hlc, lv->node);
            // Concurrent: neither edit was made having seen the other.
            if (known && exists && lv->node != c->node) {
                if (wins && !c->isBasedOn(lv->hlc, lv->node))
                    conflict(t, rec.second, col, current.value(col), c->value, true);
                else if (!wins && !lv->basedOn(*c))
                    conflict(t, rec.second, col, current.value(col), c->value, false);
            }
            if (wins)
                winners << c;
            else
                ++result.ignored;
        }
        if (winners.isEmpty())
            continue;

        QVariantList binds;
        QString sql;
        if (exists) {
            QStringList sets;
            for (const QiSyncChange *c : winners) {
                sets << QStringLiteral("%1 = ?").arg(qiSyncQuote(c->col));
                binds << c->value;
            }
            binds << rec.second;
            sql = QStringLiteral("UPDATE %1 SET %2 WHERE %3 = ?")
                      .arg(qiSyncQuote(t->name), sets.join(", "), qiSyncQuote(t->pk));
        } else {
            QStringList cols{ qiSyncQuote(t->pk) }, marks{ QStringLiteral("?") };
            binds << rec.second;
            for (const QiSyncChange *c : winners) {
                cols << qiSyncQuote(c->col);
                marks << QStringLiteral("?");
                binds << c->value;
            }
            sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                      .arg(qiSyncQuote(t->name), cols.join(", "), marks.join(", "));
        }
        if (!exec(sql, binds))
            return failWith(QStringLiteral("apply_failed"), m_lastError);

        ++seq;                                               // one sequence number per record
        for (const QiSyncChange *c : winners) {
            if (!exec(QStringLiteral("INSERT INTO qivot_sync_fields "
                                     "(tbl, pk, col, hlc, node, seq, base_hlc, base_node) "
                                     "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
                                     "ON CONFLICT (tbl, pk, col) DO UPDATE SET "
                                     "hlc = excluded.hlc, node = excluded.node, seq = excluded.seq, "
                                     "base_hlc = excluded.base_hlc, base_node = excluded.base_node"),
                      { rec.first, rec.second, c->col, QVariant(c->hlc), c->node, QVariant(seq),
                        c->baseHlc ? QVariant(c->baseHlc) : QVariant(),
                        c->baseNode.isEmpty() ? QVariant() : QVariant(c->baseNode) }))
                return failWith(QStringLiteral("apply_failed"), m_lastError);
        }
        result.accepted += winners.size();
        notifications << QiChange{ t->name, exists ? QiChange::Updated : QiChange::Inserted, rec.second };
    }

    // Records whose parent is gone follow it.
    qint64 stamp = qMax(maxHlc, clock());
    QString orphanError;
    if (!resolveOrphans(&seq, &stamp, &notifications, &orphanError))
        return failWith(QStringLiteral("apply_failed"), orphanError);

    if (!exec(QStringLiteral("UPDATE qivot_sync_clock SET applying = 0, seq = ?, hlc = max(hlc, ?) WHERE id = 1"),
              { QVariant(seq), QVariant(qMax(maxHlc, stamp)) }))
        return failWith(QStringLiteral("apply_failed"), m_lastError);
    if (!tx.commit())
        return failWith(QStringLiteral("apply_failed"),
                        QStringLiteral("commit failed: %1").arg(m_connection.lastError().text()));

    for (const QiChange &change : notifications)
        m_connection.notifyChanged(change);
    result.ok = true;
    return result;
}
