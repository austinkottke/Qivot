#include <QJsonArray>
#include "qisynchub.h"
#include "qisyncwire.h"

namespace {

QiSyncResponse qiSyncError(int status, const QString &code, const QString &message) {
    QiSyncResponse r;
    r.status = status;
    r.body = QiSyncWire::errorBody(code, message);
    return r;
}

/// 409 unless the request speaks our protocol version.
bool qiSyncProtocolOk(const QJsonObject &request, QiSyncResponse *error) {
    const QJsonValue v = request.value(QStringLiteral("protocol"));
    if (v.isDouble() && v.toInt() == QiSyncWire::protocolVersion)
        return true;
    *error = qiSyncError(409, QStringLiteral("protocol_mismatch"),
                         QStringLiteral("this server speaks sync protocol %1").arg(QiSyncWire::protocolVersion));
    return false;
}

} // namespace

QiSyncHub::QiSyncHub(QiConnection connection) : m_replica(connection) {
}

void QiSyncHub::setPageLimit(int defaultLimit, int maxLimit) {
    m_maxLimit = qMax(1, maxLimit);
    m_defaultLimit = qBound(1, defaultLimit, m_maxLimit);
}

void QiSyncHub::setConflictHandler(std::function<void(const QiSyncConflict &)> handler) {
    m_onConflict = std::move(handler);
}

QiSyncResponse QiSyncHub::push(const QJsonObject &request) {
    QiSyncResponse error;
    if (!qiSyncProtocolOk(request, &error))
        return error;
    const QJsonValue node = request.value(QStringLiteral("node"));
    if (!node.isString() || node.toString().isEmpty())
        return qiSyncError(400, QStringLiteral("bad_request"), QStringLiteral("a push needs \"node\""));
    const QJsonValue changes = request.value(QStringLiteral("changes"));
    if (!changes.isArray())
        return qiSyncError(400, QStringLiteral("bad_request"), QStringLiteral("a push needs a \"changes\" array"));

    QList<QiSyncChange> list;
    QString why;
    if (!QiSyncWire::decodeChanges(changes.toArray(), &list, &why, node.toString()))
        return qiSyncError(400, QStringLiteral("bad_request"), why);

    const QiSyncApplyResult r = m_replica.apply(list);
    if (!r.ok) {
        if (r.error == QLatin1String("unknown_table") || r.error == QLatin1String("unknown_column"))
            return qiSyncError(422, r.error, r.message);
        if (r.error == QLatin1String("bad_request"))
            return qiSyncError(400, r.error, r.message);
        // A record that breaks a constraint (a missing parent, a NOT NULL):
        // sending it again won't help.
        return qiSyncError(422, QStringLiteral("invalid_data"), r.message);
    }
    if (m_onConflict) {
        for (const QiSyncConflict &c : r.conflicts)
            m_onConflict(c);
    }

    QiSyncResponse ok;
    ok.body.insert(QStringLiteral("protocol"), QiSyncWire::protocolVersion);
    ok.body.insert(QStringLiteral("accepted"), r.accepted);
    ok.body.insert(QStringLiteral("ignored"), r.ignored);
    ok.body.insert(QStringLiteral("hlc"), QiSyncWire::encodeNumber(m_replica.clock()));
    return ok;
}

QiSyncResponse QiSyncHub::pull(const QString &since, const QString &node, const QString &limit) {
    qint64 after = 0;
    if (!since.isEmpty() && !QiSyncWire::decodeNumber(QJsonValue(since), &after))
        return qiSyncError(400, QStringLiteral("bad_request"), QStringLiteral("\"since\" must be a decimal number"));
    if (node.isEmpty())
        return qiSyncError(400, QStringLiteral("bad_request"), QStringLiteral("a pull needs \"node\""));
    int pageLimit = m_defaultLimit;
    if (!limit.isEmpty()) {
        bool ok = false;
        pageLimit = limit.toInt(&ok);
        if (!ok || pageLimit < 1)
            return qiSyncError(400, QStringLiteral("bad_request"), QStringLiteral("\"limit\" must be a positive number"));
        pageLimit = qMin(pageLimit, m_maxLimit);
    }

    qint64 cursor = after;
    bool more = false, read = false;
    const QList<QiSyncChange> changes =
        m_replica.changesSince(after, QString(), node, pageLimit, &cursor, &more, &read);
    if (!read)
        return qiSyncError(500, QStringLiteral("server_error"), m_replica.lastError());

    QiSyncResponse ok;
    ok.body.insert(QStringLiteral("protocol"), QiSyncWire::protocolVersion);
    ok.body.insert(QStringLiteral("changes"), QiSyncWire::encodeChanges(changes));
    ok.body.insert(QStringLiteral("cursor"), QiSyncWire::encodeNumber(cursor));
    ok.body.insert(QStringLiteral("more"), more);
    ok.body.insert(QStringLiteral("hlc"), QiSyncWire::encodeNumber(m_replica.clock()));
    return ok;
}
