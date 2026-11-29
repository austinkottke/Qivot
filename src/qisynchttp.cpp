#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QTimer>
#include <QUrlQuery>
#include <memory>
#include "qisynchttp.h"
#include "qisyncwire.h"

namespace {

/// Send one request and wait for its reply, on the calling thread.
QiSyncResponse qiSyncHttp(const QByteArray &verb, const QUrl &url, const QByteArray &body,
                          const QList<QPair<QByteArray, QByteArray>> &headers, int timeoutMs) {
    QNetworkAccessManager nam;                  // one per request: safe on any thread
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QByteArrayLiteral("application/json"));
    request.setRawHeader("Accept", "application/json");
    for (const auto &h : headers)
        request.setRawHeader(h.first, h.second);

    std::unique_ptr<QNetworkReply> reply(
        verb == "POST" ? nam.post(request, body) : nam.get(request));

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec();

    QiSyncResponse r;
    if (!reply->isFinished()) {
        reply->abort();
        r.status = 0;
        r.body = QiSyncWire::errorBody(QStringLiteral("network"),
                                       QStringLiteral("no reply from %1 within %2 ms")
                                           .arg(url.toString(QUrl::RemoveQuery)).arg(timeoutMs));
        return r;
    }

    r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray data = reply->readAll();
    if (r.status == 0) {
        r.body = QiSyncWire::errorBody(QStringLiteral("network"), reply->errorString());
        return r;
    }
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parse);
    if (doc.isObject()) {
        r.body = doc.object();
    } else {
        // Not our protocol (a proxy's error page, say).
        r.body = QiSyncWire::errorBody(r.status >= 200 && r.status < 300 ? QStringLiteral("bad_response")
                                                                         : QStringLiteral("server_error"),
                                       QStringLiteral("HTTP %1 without a JSON body: %2")
                                           .arg(r.status).arg(QString::fromUtf8(data.left(200))));
        if (r.status >= 200 && r.status < 300)
            r.status = 502;
    }
    return r;
}

} // namespace

QiSyncHttpTransport::QiSyncHttpTransport(const QUrl &base) : m_base(base) {
}

void QiSyncHttpTransport::setRawHeader(const QByteArray &name, const QByteArray &value) {
    for (auto &h : m_headers) {
        if (h.first.compare(name, Qt::CaseInsensitive) == 0) {
            h.second = value;
            return;
        }
    }
    m_headers << qMakePair(name, value);
}

QUrl QiSyncHttpTransport::endpoint(const QString &name) const {
    QUrl url = m_base;
    QString path = url.path();
    if (!path.endsWith(QLatin1Char('/')))
        path += QLatin1Char('/');
    url.setPath(path + name);
    return url;
}

QiSyncResponse QiSyncHttpTransport::push(const QJsonObject &body) {
    return qiSyncHttp("POST", endpoint(QStringLiteral("push")),
                      QJsonDocument(body).toJson(QJsonDocument::Compact), m_headers, m_timeoutMs);
}

QiSyncResponse QiSyncHttpTransport::pull(qint64 since, const QString &node, int limit) {
    QUrl url = endpoint(QStringLiteral("pull"));
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("since"), QString::number(since));
    query.addQueryItem(QStringLiteral("node"), node);
    if (limit > 0)
        query.addQueryItem(QStringLiteral("limit"), QString::number(limit));
    url.setQuery(query);
    return qiSyncHttp("GET", url, QByteArray(), m_headers, m_timeoutMs);
}

QiSyncTransport *QiSyncHttpTransport::cloneForThread() const {
    return new QiSyncHttpTransport(*this);
}
