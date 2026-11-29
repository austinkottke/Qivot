#include <QHttpServer>
#include <QHttpServerRequest>
#include <QHttpServerResponse>
#include <QJsonDocument>
#include <QTcpServer>
#include <QUrlQuery>
#include "qisyncserver.h"
#include "qisyncwire.h"

#if QT_VERSION < QT_VERSION_CHECK(6, 8, 0)
#error "QiSyncServer needs Qt 6.8 or newer (Qt HTTP Server)"
#endif

namespace {

QHttpServerResponse qiSyncReply(const QiSyncResponse &r) {
    return QHttpServerResponse(r.body, static_cast<QHttpServerResponder::StatusCode>(r.status));
}

QiSyncResponse qiSyncErrorResponse(int status, const QString &code, const QString &message) {
    QiSyncResponse r;
    r.status = status;
    r.body = QiSyncWire::errorBody(code, message);
    return r;
}

} // namespace

QiSyncServer::QiSyncServer(QiConnection connection, QObject *parent)
    : QObject(parent), m_hub(connection), m_http(std::make_unique<QHttpServer>()) {
}

QiSyncServer::~QiSyncServer() = default;

void QiSyncServer::setBasePath(const QString &path) {
    QString p = path;
    if (!p.startsWith(QLatin1Char('/')))
        p.prepend(QLatin1Char('/'));
    while (p.size() > 1 && p.endsWith(QLatin1Char('/')))
        p.chop(1);
    m_basePath = p == QLatin1String("/") ? QString() : p;
}

void QiSyncServer::setAuthenticator(std::function<bool(const QHttpServerRequest &)> authenticator) {
    m_authenticator = std::move(authenticator);
}

void QiSyncServer::setupRoutes() {
    if (m_routed)
        return;
    m_routed = true;

    auto allowed = [this](const QHttpServerRequest &request) {
        return !m_authenticator || m_authenticator(request);
    };

    m_http->route(m_basePath + QStringLiteral("/push"), QHttpServerRequest::Method::Post, this,
                  [this, allowed](const QHttpServerRequest &request) {
        QiSyncResponse r;
        if (!allowed(request)) {
            r = qiSyncErrorResponse(401, QStringLiteral("unauthorized"), QStringLiteral("not allowed to sync"));
        } else {
            QJsonParseError parse;
            const QJsonDocument doc = QJsonDocument::fromJson(request.body(), &parse);
            if (!doc.isObject())
                r = qiSyncErrorResponse(400, QStringLiteral("bad_request"),
                                        QStringLiteral("the body must be a JSON object: %1").arg(parse.errorString()));
            else
                r = m_hub.push(doc.object());
        }
        emit handled(QStringLiteral("POST"), QStringLiteral("push"), r.status);
        return qiSyncReply(r);
    });

    m_http->route(m_basePath + QStringLiteral("/pull"), QHttpServerRequest::Method::Get, this,
                  [this, allowed](const QHttpServerRequest &request) {
        QiSyncResponse r;
        if (!allowed(request)) {
            r = qiSyncErrorResponse(401, QStringLiteral("unauthorized"), QStringLiteral("not allowed to sync"));
        } else {
            const QUrlQuery q = request.query();
            r = m_hub.pull(q.queryItemValue(QStringLiteral("since")),
                           q.queryItemValue(QStringLiteral("node"), QUrl::FullyDecoded),
                           q.queryItemValue(QStringLiteral("limit")));
        }
        emit handled(QStringLiteral("GET"), QStringLiteral("pull"), r.status);
        return qiSyncReply(r);
    });
}

bool QiSyncServer::bind(QTcpServer *server) {
    setupRoutes();
    if (!server || !m_http->bind(server))
        return false;
    m_servers << server;
    return true;
}

quint16 QiSyncServer::listen(const QHostAddress &address, quint16 port) {
    auto *tcp = new QTcpServer;
    if (!tcp->listen(address, port)) {
        delete tcp;
        return 0;
    }
    if (!bind(tcp)) {
        delete tcp;
        return 0;
    }
    return tcp->serverPort();
}

quint16 QiSyncServer::port() const {
    for (QTcpServer *s : m_servers) {
        if (s->isListening())
            return s->serverPort();
    }
    return 0;
}
