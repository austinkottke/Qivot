#ifndef SYNCMODELS_H
#define SYNCMODELS_H

// The models the HTTP sync tests use. tests/sync-protocol/schema.json is their
// sync schema (checked by qivot-sync-e2e).

#include <qivot.h>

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

/// Open (creating) a SQLite file with the sync models' tables.
inline QiConnection openSyncDatabase(const QString &connectionName, const QString &path) {
    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
    db.setDatabaseName(path);
    QiConnection conn;
    if (db.open() && conn.open(db, false)) {
        conn.addModel<SyncNote>();
        conn.addModel<SyncTag>();
        conn.createTables();
    }
    return conn;
}

#endif // SYNCMODELS_H
