#ifndef QiSYNCHUB_H
#define QiSYNCHUB_H

#include <QJsonObject>
#include <QString>
#include <functional>
#include <qisyncreplica.h>

/// An HTTP-shaped reply: a status code and a JSON body
struct QiSyncResponse {
    int status = 200;       ///< 0 if the request never reached a server
    QJsonObject body;

    bool ok() const { return status >= 200 && status < 300; }
    QString error() const { return body.value(QStringLiteral("error")).toString(); }
    QString message() const { return body.value(QStringLiteral("message")).toString(); }
};

/// The server's side of sync, without the HTTP (see docs/sync-protocol.md)
/**
  Holds the server's replica and answers push and pull requests. QiSyncServer
  serves one over HTTP; tests and other hosts can call it directly.

\code
    QiSyncHub hub(connection);
    hub.addModel<Note>();
    hub.install();

    QiSyncResponse r = hub.push(requestJson);      // POST {base}/push
    QiSyncResponse p = hub.pull("0", deviceId);    // GET  {base}/pull?since=0&node=...
\endcode

  Not thread-safe: call it from the thread that owns its connection.
 */
class QiSyncHub {
public:
    explicit QiSyncHub(QiConnection connection = QiConnection::defaultConnection());

    bool addModel(QiModelMetaInfo *metaInfo) { return m_replica.addModel(metaInfo); }

    template <typename T>
    bool addModel() { return m_replica.addModel<T>(); }

    /// Create the bookkeeping tables and triggers (the model tables must exist).
    bool install() { return m_replica.install(); }

    /// The engine underneath, e.g. for the server's own node id or clock.
    QiSyncReplica &replica() { return m_replica; }

    /// The page size when a pull doesn't ask (default 1000), and the most a
    /// pull may ask for (default 10000).
    void setPageLimit(int defaultLimit, int maxLimit = 10000);

    /// Told about conflicts the server notices while merging pushes.
    void setConflictHandler(std::function<void(const QiSyncConflict &)> handler);

    /// POST {base}/push with this JSON body.
    QiSyncResponse push(const QJsonObject &request);

    /// GET {base}/pull?since=&node=&limit=, with the query values as given.
    QiSyncResponse pull(const QString &since, const QString &node,
                        const QString &limit = QString());

private:
    QiSyncReplica m_replica;
    int m_defaultLimit = 1000;
    int m_maxLimit = 10000;
    std::function<void(const QiSyncConflict &)> m_onConflict;
};

#endif // QiSYNCHUB_H
