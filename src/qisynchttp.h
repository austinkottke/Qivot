#ifndef QiSYNCHTTP_H
#define QiSYNCHTTP_H

#include <QByteArray>
#include <QList>
#include <QPair>
#include <QUrl>
#include <qisync.h>

/// Reaches a sync server over HTTP (Qt Network)
/**
  Speaks docs/sync-protocol.md to `{base}/push` and `{base}/pull`. Each request
  waits for its reply, so QiSync runs it on a worker thread when it can.

\code
    auto *http = new QiSyncHttpTransport(QUrl("https://example.com/sync"));
    http->setRawHeader("Authorization", "Bearer " + token);
    sync.setTransport(http);          // QiSync owns it
\endcode

  A request that never gets an HTTP reply (no network, a timeout, TLS failure)
  comes back with status 0 and error "network".

  Built with QIVOT_WITH_NETWORK (CMake), or with qivot-network.pri (qmake).
 */
class QiSyncHttpTransport : public QiSyncTransport {
public:
    explicit QiSyncHttpTransport(const QUrl &base);

    /// Sent with every request (e.g. Authorization).
    void setRawHeader(const QByteArray &name, const QByteArray &value);

    /// Give up on a request after this long (default 30 s).
    void setTimeout(int ms) { m_timeoutMs = ms; }

    QUrl base() const { return m_base; }

    QiSyncResponse push(const QJsonObject &body) override;
    QiSyncResponse pull(qint64 since, const QString &node, int limit) override;
    QiSyncTransport *cloneForThread() const override;

private:
    QUrl endpoint(const QString &name) const;

    QUrl m_base;
    QList<QPair<QByteArray, QByteArray>> m_headers;
    int m_timeoutMs = 30000;
};

#endif // QiSYNCHTTP_H
