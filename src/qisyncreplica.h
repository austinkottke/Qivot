#ifndef QiSYNCREPLICA_H
#define QiSYNCREPLICA_H

#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QSqlQuery>
#include <qiconnection.h>
#include <qimodelmetainfo.h>

/// One new version of one field of one record (see docs/sync-protocol.md)
struct QiSyncChange {
    QString table;
    QString pk;
    QString col;            ///< a column, or QiSyncChange::deletedColumn() for a delete
    qint64 hlc = 0;         ///< hybrid logical clock stamp
    QString node;           ///< the node that made the edit
    QVariant value;         ///< the stored SQL value (true for a delete)
    qint64 baseHlc = 0;     ///< the version the editor replaced (0: none)
    QString baseNode;

    static QString deletedColumn() { return QStringLiteral("_deleted"); }
    bool isDelete() const { return col == deletedColumn(); }

    /// TRUE if this version is newer than (hlc, node).
    bool isNewerThan(qint64 otherHlc, const QString &otherNode) const {
        return hlc != otherHlc ? hlc > otherHlc : node > otherNode;
    }

    /// TRUE if the editor had seen version (hlc, node) when making this edit.
    bool isBasedOn(qint64 otherHlc, const QString &otherNode) const {
        return baseHlc == otherHlc && baseNode == otherNode;
    }
};

/// Two edits to one field made without either seeing the other
/**
  Reported by the node that notices: the newer edit won, the other value is gone.
  On a device, `remoteWon` TRUE means one of this device's edits was replaced.
  Qivot's automatic `createdAt` / `updatedAt` fields are never reported: they
  change on every save, so they'd "conflict" whenever anything else did.
 */
struct QiSyncConflict {
    QString table;
    QString pk;
    QString col;
    QVariant localValue;    ///< the value this node had
    QVariant remoteValue;   ///< the incoming value
    bool remoteWon = false; ///< TRUE if the incoming value replaced the local one
};

/// The result of QiSyncReplica::apply()
struct QiSyncApplyResult {
    bool ok = false;
    int accepted = 0;       ///< changes that were newer and stored
    int ignored = 0;        ///< changes that lost, were known, or hit a deleted record
    QString error;          ///< on failure: protocol error code (unknown_table, ...)
    QString message;        ///< on failure: details
    QList<QiSyncConflict> conflicts;
};

/// One node's copy of the synced data: change capture, versions and merging
/**
  The engine under QiSync (on a device) and QiSyncHub (on a server). It keeps
  the bookkeeping tables, installs the triggers that record every write to a
  synced table, hands out changes, and merges incoming ones field by field.
  See docs/sync-design.md.

  A synced model needs a single string primary key (QI_DECLARE_MODEL_NOID with
  QiPrimary), filled with qiUlid().

\code
    QiSyncReplica replica(connection);
    replica.addModel<Note>();
    if (!replica.install())
        qWarning() << replica.lastError();
\endcode

  SQLite only. Not thread-safe: use one replica per connection and thread.
 */
class QiSyncReplica {
public:
    explicit QiSyncReplica(QiConnection connection = QiConnection::defaultConnection());

    /// Sync this model. Call before install(). FALSE if its key isn't a single
    /// string primary key (see lastError()).
    bool addModel(QiModelMetaInfo *metaInfo);

    template <typename T>
    bool addModel() { return addModel(qiMetaInfo<T>()); }

    /// The synced table names, in the order they were added.
    QStringList tables() const;

    /// The synced columns of a table (primary key excluded); empty if not synced.
    QStringList columns(const QString &table) const;

    /// What is synced, as JSON, for a server that isn't built with Qivot:
    /** {"protocol": 1, "tables": {"note": {"key": "noteId", "columns": [...],
        "parents": {"column": "parent_table"}}}}. `parents` lists foreign keys
        to other synced tables. */
    QJsonObject schema() const;

    /// Create the bookkeeping tables and the triggers. Safe to call again.
    /** The model tables must already exist (QiConnection::createTables()). */
    bool install();

    /// This node's id: a ULID made on first install() and kept in the database.
    QString nodeId();

    /// This node's current clock (the last HLC stamp it issued or saw).
    qint64 clock();

    /// The highest sequence number this node has given a change.
    qint64 lastSeq();

    /// Changes with a sequence number above `afterSeq`, oldest first.
    /**
      Each record touched is returned whole: every synced field with its current
      value and version, or just the delete for a deleted record.

      @param onlyNode If not empty, only edits made by this node (a device's push).
      @param exceptNode If not empty, leave out edits made by this node (a pull).
      @param limit At most about this many sequence numbers (<= 0: no limit).
      @param cursor Set to the highest sequence number covered.
      @param more Set to TRUE if changes beyond `cursor` remain.
      @param ok Set to FALSE if reading failed (see lastError()).
     */
    QList<QiSyncChange> changesSince(qint64 afterSeq,
                                     const QString &onlyNode = QString(),
                                     const QString &exceptNode = QString(),
                                     int limit = 0,
                                     qint64 *cursor = nullptr,
                                     bool *more = nullptr,
                                     bool *ok = nullptr);

    /// Merge incoming changes into the tables, in one transaction.
    /**
      Per field, the newer version wins; a delete is final. Each stored change
      gets this node's next sequence number. Qivot's change hooks are told about
      every record touched, so live models refresh. Foreign keys are checked at
      the end, so a child may arrive before its parent; a record whose parent
      has been deleted is deleted too, and that delete is recorded here.
     */
    QiSyncApplyResult apply(const QList<QiSyncChange> &changes);

    /// On a device: the sequence number of the last own edit the server has.
    /**
      Edits above it are unsynced. Successive unsynced edits to a field keep
      the base of the first, so the server sees what this device last saw.
      A server never sets it: everything it records is already shared.
     */
    qint64 pushedSeq();
    bool setPushedSeq(qint64 seq);

    /// Move this node's clock up to at least `hlc` (e.g. the server's clock).
    bool observeClock(qint64 hlc);

    /// A value kept in the bookkeeping state table ("" if unset).
    QString state(const QString &key);
    bool setState(const QString &key, const QString &value);

    /// Shift this node's clock by `ms` milliseconds. For testing clock skew.
    bool setClockOffset(qint64 ms);

    /// What went wrong in the last call that returned FALSE or failed.
    QString lastError() const;

private:
    struct ForeignKey {
        QString column;
        QString parentTable;
    };
    struct Table {
        QString name;
        QString pk;
        QStringList columns;
        QList<ForeignKey> foreignKeys;   ///< to other synced or unsynced tables
    };

    QList<QiSyncChange> recordChanges(const Table &t, const QString &pk, bool *ok);
    qint64 nextLocalStamp(qint64 atLeast);
    bool resolveOrphans(qint64 *seq, qint64 *stamp, QList<QiChange> *notifications,
                        QString *error);

    bool exec(const QString &sql, const QVariantList &binds = QVariantList(),
              QSqlQuery *out = nullptr);
    bool installTriggers(const Table &table);
    const Table *table(const QString &name) const;
    bool fail(const QString &message);

    QiConnection m_connection;
    QList<Table> m_tables;
    QString m_nodeId;
    QString m_lastError;
};

#endif // QiSYNCREPLICA_H
