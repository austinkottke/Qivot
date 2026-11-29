#ifndef QiSYNC_H
#define QiSYNC_H

#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <memory>
#include <qisynchub.h>
#include <qisyncreplica.h>

class QThread;

/// How a device reaches a sync server
/**
  QiSync talks through one of these. QiSyncHttpTransport (Qivot built with
  network support) speaks the protocol over HTTP; QiSyncLocalTransport calls a
  QiSyncHub in the same process.
 */
class QiSyncTransport {
public:
    virtual ~QiSyncTransport() = default;

    /// POST {base}/push
    virtual QiSyncResponse push(const QJsonObject &body) = 0;

    /// GET {base}/pull?since=&node=&limit=
    virtual QiSyncResponse pull(qint64 since, const QString &node, int limit) = 0;

    /// A copy that may be used on another thread, or nullptr if this transport
    /// can't be. QiSync uses it to sync on a worker thread.
    virtual QiSyncTransport *cloneForThread() const { return nullptr; }
};

/// Talks to a QiSyncHub in the same process, through the real JSON
/**
  Every request and reply is turned into JSON text and back, so it exercises
  the same wire format as HTTP. Useful for tests, and for an app that hosts its
  own hub.

  If `hubContext` is given (any QObject living on the hub's thread), the
  transport can also be used from a worker thread: calls are handed to that
  thread and waited for, so the hub's thread must be running its event loop.
 */
class QiSyncLocalTransport : public QiSyncTransport {
public:
    explicit QiSyncLocalTransport(QiSyncHub *hub, QObject *hubContext = nullptr);

    QiSyncResponse push(const QJsonObject &body) override;
    QiSyncResponse pull(qint64 since, const QString &node, int limit) override;
    QiSyncTransport *cloneForThread() const override;

    /// Pretend the network is down: every request fails with status 0.
    void setOffline(bool offline) { *m_offline = offline; }

private:
    QiSyncResponse call(const std::function<QiSyncResponse()> &request);

    QiSyncHub *m_hub;
    QPointer<QObject> m_context;
    std::shared_ptr<bool> m_offline;
};

/// What one sync did
struct QiSyncStats {
    int pushed = 0;         ///< field versions sent
    int pulled = 0;         ///< field versions received and stored
    int conflicts = 0;      ///< concurrent edits this device was told about
};
Q_DECLARE_METATYPE(QiSyncStats)
Q_DECLARE_METATYPE(QiSyncConflict)

/// Offline sync for a device (see docs/sync-design.md)
/**
  Keeps chosen models in step with a sync server. Edits are captured as they
  happen (online or not); a sync pushes this device's edits and pulls everyone
  else's, merging field by field.

\code
    QiSync sync;                                     // on the default connection
    sync.addModel<Note>();                           // a string key, filled with qiUlid()
    sync.install();
    sync.setTransport(new QiSyncHttpTransport(QUrl("https://example.com/sync")));

    connect(&sync, &QiSync::synced,   [](const QiSyncStats &s) { ... });
    connect(&sync, &QiSync::failed,   [](const QString &error, const QString &message, int status) { ... });
    connect(&sync, &QiSync::conflict, [](const QiSyncConflict &c) { ... });

    sync.setAutoSync(30 * 1000);                     // every 30 s, and soon after local edits
\endcode

  Syncing never blocks the caller's thread when it can be avoided: with a
  file-backed SQLite database and a transport that allows it (HTTP does),
  syncNow() works on a worker thread with its own connection. Otherwise it runs
  on this object's thread from the event loop. sync() always runs right away, on
  the calling thread.
 */
class QiSync : public QObject {
    Q_OBJECT
public:
    explicit QiSync(QiConnection connection = QiConnection::defaultConnection(),
                    QObject *parent = nullptr);
    ~QiSync() override;

    /// Sync this model. Call before install().
    bool addModel(QiModelMetaInfo *metaInfo);

    template <typename T>
    bool addModel() { return addModel(qiMetaInfo<T>()); }

    /// Create the bookkeeping tables and triggers. Safe to call on every start.
    /** The model tables must exist (QiConnection::createTables()). */
    bool install();

    /// Where to sync. QiSync takes ownership.
    void setTransport(QiSyncTransport *transport);
    QiSyncTransport *transport() const { return m_transport.get(); }

    /// Field versions per request (default 1000).
    void setPageLimit(int limit);

    /// Sync now, on the calling thread. TRUE on success. Emits the signals too.
    bool sync();

    /// Sync soon, in the background. A request while syncing queues one more sync.
    void syncNow();

    /// Sync every `intervalMs` and about a second after local edits to synced
    /// tables. 0 turns it off.
    void setAutoSync(int intervalMs);

    bool isSyncing() const { return m_running; }

    QiSyncStats lastStats() const { return m_lastStats; }
    QString lastError() const { return m_lastError; }
    QString lastMessage() const { return m_lastMessage; }
    int lastStatus() const { return m_lastStatus; }

    /// This device's id.
    QString nodeId() { return m_replica.nodeId(); }

    /// The engine underneath.
    QiSyncReplica &replica() { return m_replica; }

signals:
    void started();
    void synced(const QiSyncStats &stats);
    /// `error` is a protocol error code ("network" when the server can't be
    /// reached); `status` is the HTTP status, or 0.
    void failed(const QString &error, const QString &message, int status);
    /// One of this device's edits was replaced by a concurrent one (remoteWon),
    /// or an incoming edit lost to one of this device's.
    void conflict(const QiSyncConflict &conflict);

public:
    /// The outcome of one sync (used internally to report back across threads).
    struct Run {
        bool ok = false;
        QiSyncStats stats;
        QList<QiSyncConflict> conflicts;
        QString error;
        QString message;
        int status = 200;
    };

    /// One complete push-then-pull, with a given replica and transport.
    static Run run(QiSyncReplica &replica, QiSyncTransport &transport, int pageLimit);

private:
    void finish(const Run &run);
    bool canUseWorker() const;

    QiConnection m_connection;
    QiSyncReplica m_replica;
    QList<QiModelMetaInfo *> m_models;
    std::unique_ptr<QiSyncTransport> m_transport;
    int m_pageLimit = 1000;
    bool m_running = false;
    bool m_again = false;
    QThread *m_thread = nullptr;
    QTimer m_interval;
    QTimer m_soon;
    int m_hook = -1;

    QiSyncStats m_lastStats;
    QString m_lastError;
    QString m_lastMessage;
    int m_lastStatus = 0;
};

#endif // QiSYNC_H
