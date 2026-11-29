#ifndef QiSYNCSERVER_H
#define QiSYNCSERVER_H

#include <QHostAddress>
#include <QObject>
#include <QString>
#include <functional>
#include <memory>
#include <qisynchub.h>

class QHttpServer;
class QHttpServerRequest;
class QTcpServer;

/// A sync server: a QiSyncHub over HTTP (Qt 6.8+, Qt HTTP Server)
/**
  Serves docs/sync-protocol.md at `{basePath}/push` and `{basePath}/pull`.

\code
    QiSyncServer server;                         // on the default connection
    server.addModel<Note>();
    server.install();
    server.setAuthenticator([](const QHttpServerRequest &r) {
        return r.value("Authorization") == "Bearer s3cret";
    });
    quint16 port = server.listen(QHostAddress::Any, 8080);
\endcode

  Requests are handled on this object's thread, one at a time, on the
  database connection given to the constructor. Put it behind a TLS-terminating
  proxy (or give listen() an SSL server) for anything beyond a local network.

  Built with QIVOT_WITH_SYNC_SERVER (CMake, on by default when Qt 6.8+ with
  HttpServer is found).
 */
class QiSyncServer : public QObject {
    Q_OBJECT
public:
    explicit QiSyncServer(QiConnection connection = QiConnection::defaultConnection(),
                          QObject *parent = nullptr);
    ~QiSyncServer() override;

    bool addModel(QiModelMetaInfo *metaInfo) { return m_hub.addModel(metaInfo); }

    template <typename T>
    bool addModel() { return m_hub.addModel<T>(); }

    /// Create the bookkeeping tables and triggers (the model tables must exist).
    bool install() { return m_hub.install(); }

    /// The server logic, e.g. for setPageLimit() or setConflictHandler().
    QiSyncHub &hub() { return m_hub; }

    /// Where the endpoints live (default "/sync"). Call before listen().
    void setBasePath(const QString &path);

    /// Decides whether a request may sync. FALSE answers 401. Default: everyone.
    void setAuthenticator(std::function<bool(const QHttpServerRequest &)> authenticator);

    /// Start serving. `port` 0 picks a free port. Returns the port, or 0 on failure.
    quint16 listen(const QHostAddress &address = QHostAddress::Any, quint16 port = 0);

    /// Serve on a TCP server you set up (e.g. a QSslServer). Takes ownership.
    bool bind(QTcpServer *server);

    /// The port being served, or 0.
    quint16 port() const;

signals:
    /// A request was answered (for logging).
    void handled(const QString &method, const QString &path, int status);

private:
    void setupRoutes();

    QiSyncHub m_hub;
    std::unique_ptr<QHttpServer> m_http;
    QString m_basePath = QStringLiteral("/sync");
    bool m_routed = false;
    std::function<bool(const QHttpServerRequest &)> m_authenticator;
    QList<QTcpServer *> m_servers;
};

#endif // QiSYNCSERVER_H
