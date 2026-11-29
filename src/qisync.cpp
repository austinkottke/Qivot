#include <QJsonArray>
#include <QJsonDocument>
#include <QSqlDatabase>
#include <QThread>
#include <qisql.h>
#include "qisync.h"
#include "qisyncwire.h"
#include "qiulid.h"

// --- QiSyncLocalTransport -----------------------------------------------------

namespace {

/// The body as it would arrive over the wire: JSON text, parsed again.
QJsonObject qiSyncThroughText(const QJsonObject &body) {
    return QJsonDocument::fromJson(QJsonDocument(body).toJson(QJsonDocument::Compact)).object();
}

QiSyncResponse qiSyncNetworkDown(const QString &message) {
    QiSyncResponse r;
    r.status = 0;
    r.body = QiSyncWire::errorBody(QStringLiteral("network"), message);
    return r;
}

} // namespace

QiSyncLocalTransport::QiSyncLocalTransport(QiSyncHub *hub, QObject *hubContext)
    : m_hub(hub), m_context(hubContext), m_offline(std::make_shared<bool>(false)) {
}

QiSyncResponse QiSyncLocalTransport::call(const std::function<QiSyncResponse()> &request) {
    if (*m_offline)
        return qiSyncNetworkDown(QStringLiteral("offline"));
    QiSyncResponse r;
    if (m_context && m_context->thread() != QThread::currentThread()) {
        // Hand the call to the hub's thread and wait for it.
        QPointer<QObject> context = m_context;
        if (!QMetaObject::invokeMethod(context, [&r, &request] { r = request(); },
                                       Qt::BlockingQueuedConnection))
            return qiSyncNetworkDown(QStringLiteral("the hub's thread is gone"));
    } else {
        r = request();
    }
    r.body = qiSyncThroughText(r.body);
    return r;
}

QiSyncResponse QiSyncLocalTransport::push(const QJsonObject &body) {
    const QJsonObject sent = qiSyncThroughText(body);
    QiSyncHub *hub = m_hub;
    return call([hub, sent] { return hub->push(sent); });
}

QiSyncResponse QiSyncLocalTransport::pull(qint64 since, const QString &node, int limit) {
    QiSyncHub *hub = m_hub;
    const QString s = QString::number(since);
    const QString l = limit > 0 ? QString::number(limit) : QString();
    return call([hub, s, node, l] { return hub->pull(s, node, l); });
}

QiSyncTransport *QiSyncLocalTransport::cloneForThread() const {
    if (!m_context)
        return nullptr;
    auto *copy = new QiSyncLocalTransport(m_hub, m_context);
    copy->m_offline = m_offline;            // shares the switch
    return copy;
}

// --- one sync -----------------------------------------------------------------

QiSync::Run QiSync::run(QiSyncReplica &replica, QiSyncTransport &transport, int pageLimit) {
    Run out;
    auto fail = [&out](const QString &error, const QString &message, int status) {
        out.ok = false;
        out.error = error;
        out.message = message;
        out.status = status;
        return out;
    };
    auto failWith = [&](const QiSyncResponse &r) {
        return fail(r.error().isEmpty() ? QStringLiteral("server_error") : r.error(),
                    r.message(), r.status);
    };
    auto observe = [&replica](const QJsonObject &body) {
        qint64 hlc = 0;
        if (QiSyncWire::decodeNumber(body.value(QStringLiteral("hlc")), &hlc))
            replica.observeClock(hlc);
    };

    const QString node = replica.nodeId();
    if (node.isEmpty())
        return fail(QStringLiteral("not_installed"), QStringLiteral("call install() first"), 0);

    // Push this device's edits, a page at a time.
    for (;;) {
        const qint64 pushed = replica.pushedSeq();
        qint64 cursor = pushed;
        bool more = false, read = false;
        const QList<QiSyncChange> changes =
            replica.changesSince(pushed, node, QString(), pageLimit, &cursor, &more, &read);
        if (!read)
            return fail(QStringLiteral("local_error"), replica.lastError(), 0);
        if (changes.isEmpty())
            break;
        QJsonObject body;
        body.insert(QStringLiteral("protocol"), QiSyncWire::protocolVersion);
        body.insert(QStringLiteral("node"), node);
        body.insert(QStringLiteral("changes"), QiSyncWire::encodeChanges(changes));
        const QiSyncResponse r = transport.push(body);
        if (!r.ok())
            return failWith(r);
        observe(r.body);
        replica.setPushedSeq(cursor);
        out.stats.pushed += changes.size();
        if (!more)
            break;
    }

    // Pull everyone else's, a page at a time.
    qint64 since = replica.state(QStringLiteral("pulled")).toLongLong();
    for (;;) {
        const QiSyncResponse r = transport.pull(since, node, pageLimit);
        if (!r.ok())
            return failWith(r);
        QList<QiSyncChange> changes;
        QString why;
        qint64 cursor = 0;
        if (!QiSyncWire::decodeChanges(r.body.value(QStringLiteral("changes")).toArray(), &changes, &why)
            || !QiSyncWire::decodeNumber(r.body.value(QStringLiteral("cursor")), &cursor))
            return fail(QStringLiteral("bad_response"), why.isEmpty() ? QStringLiteral("no cursor") : why, r.status);
        const QiSyncApplyResult applied = replica.apply(changes);
        if (!applied.ok)
            return fail(applied.error, applied.message, 0);
        out.conflicts << applied.conflicts;
        out.stats.pulled += applied.accepted;
        observe(r.body);
        since = cursor;
        replica.setState(QStringLiteral("pulled"), QString::number(since));
        if (!r.body.value(QStringLiteral("more")).toBool())
            break;
    }

    out.stats.conflicts = out.conflicts.size();
    out.ok = true;
    out.status = 200;
    return out;
}

// --- QiSync -------------------------------------------------------------------

QiSync::QiSync(QiConnection connection, QObject *parent)
    : QObject(parent), m_connection(connection), m_replica(connection) {
    qRegisterMetaType<QiSyncStats>();
    qRegisterMetaType<QiSyncConflict>();
    m_soon.setSingleShot(true);
    m_soon.setInterval(1000);
    connect(&m_soon, &QTimer::timeout, this, &QiSync::syncNow);
    connect(&m_interval, &QTimer::timeout, this, &QiSync::syncNow);
}

QiSync::~QiSync() {
    if (m_hook >= 0)
        m_connection.removeChangeHook(m_hook);
    if (m_thread)
        m_thread->wait();                   // its report to us is dropped with us
}

bool QiSync::addModel(QiModelMetaInfo *metaInfo) {
    if (!m_replica.addModel(metaInfo))
        return false;
    m_models << metaInfo;
    return true;
}

bool QiSync::install() {
    if (!m_replica.install())
        return false;
    if (m_replica.state(QStringLiteral("pushed")).isEmpty())
        m_replica.setPushedSeq(0);          // a device: nothing pushed yet
    return true;
}

void QiSync::setTransport(QiSyncTransport *transport) {
    m_transport.reset(transport);
}

void QiSync::setPageLimit(int limit) {
    m_pageLimit = qMax(1, limit);
}

void QiSync::setAutoSync(int intervalMs) {
    if (intervalMs <= 0) {
        m_interval.stop();
        if (m_hook >= 0) {
            m_connection.removeChangeHook(m_hook);
            m_hook = -1;
        }
        return;
    }
    m_interval.start(intervalMs);
    if (m_hook < 0) {
        const QStringList tables = m_replica.tables();
        m_hook = m_connection.addRowChangeHook([this, tables](const QiChange &change) {
            if (tables.contains(change.table) && !m_soon.isActive())
                m_soon.start();
        }, this);
    }
}

bool QiSync::canUseWorker() const {
    const QSqlDatabase db = const_cast<QiConnection &>(m_connection).sql().database();
    const QString name = db.databaseName();
    return db.driverName() == QLatin1String("QSQLITE") && !name.isEmpty()
        && name != QLatin1String(":memory:") && !name.startsWith(QLatin1String("file::memory:"))
        && !name.contains(QLatin1String("mode=memory"));
}

bool QiSync::sync() {
    if (m_running) {
        m_again = true;
        return false;
    }
    if (!m_transport) {
        finish(Run{ false, {}, {}, QStringLiteral("no_transport"), QStringLiteral("call setTransport() first"), 0 });
        return false;
    }
    m_running = true;
    emit started();
    const Run result = run(m_replica, *m_transport, m_pageLimit);
    finish(result);
    return result.ok;
}

void QiSync::syncNow() {
    if (m_running) {
        m_again = true;
        return;
    }
    if (!m_transport) {
        finish(Run{ false, {}, {}, QStringLiteral("no_transport"), QStringLiteral("call setTransport() first"), 0 });
        return;
    }
    m_running = true;
    emit started();

    std::unique_ptr<QiSyncTransport> worker(canUseWorker() ? m_transport->cloneForThread() : nullptr);
    if (!worker) {
        // No worker possible: run from the event loop, on this thread.
        QTimer::singleShot(0, this, [this] { finish(run(m_replica, *m_transport, m_pageLimit)); });
        return;
    }

    const QSqlDatabase db = m_connection.sql().database();
    const QString path = db.databaseName();
    const QList<QiModelMetaInfo *> models = m_models;
    const int pageLimit = m_pageLimit;
    QiSyncTransport *transport = worker.release();
    QPointer<QiSync> self(this);

    m_thread = QThread::create([self, path, models, pageLimit, transport] {
        std::unique_ptr<QiSyncTransport> owned(transport);
        const QString name = QStringLiteral("qivot-sync-") + qiUlid();
        Run result;
        {
            QSqlDatabase wdb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), name);
            wdb.setDatabaseName(path);
            wdb.setConnectOptions(QStringLiteral("QSQLITE_BUSY_TIMEOUT=10000"));
            QiConnection connection;
            if (!wdb.open() || !connection.open(wdb, false)) {
                result.error = QStringLiteral("local_error");
                result.message = QStringLiteral("could not open %1 on the sync thread").arg(path);
                result.status = 0;
            } else {
                QiSyncReplica replica(connection);
                for (QiModelMetaInfo *m : models)
                    replica.addModel(m);            // triggers already installed
                result = run(replica, *owned, pageLimit);
                connection.close();
            }
        }
        QSqlDatabase::removeDatabase(name);
        // ~QiSync waits for this thread, so `self` is alive while we post.
        QMetaObject::invokeMethod(self.data(), [self, result] {
            if (self)
                self->finish(result);
        }, Qt::QueuedConnection);
    });
    connect(m_thread, &QThread::finished, m_thread, &QObject::deleteLater);
    m_thread->start();
}

void QiSync::finish(const Run &result) {
    m_running = false;
    m_thread = nullptr;
    m_lastStatus = result.status;
    m_lastError = result.error;
    m_lastMessage = result.message;
    if (result.ok)
        m_lastStats = result.stats;
    for (const QiSyncConflict &c : result.conflicts)
        emit conflict(c);
    if (result.ok)
        emit synced(result.stats);
    else
        emit failed(result.error, result.message, result.status);
    if (m_again) {
        m_again = false;
        syncNow();
    }
}
