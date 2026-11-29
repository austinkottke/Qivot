#ifndef QiSYNCWIRE_H
#define QiSYNCWIRE_H

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>
#include <QVariant>
#include <qisyncreplica.h>

/// The JSON form of sync messages (docs/sync-protocol.md)
namespace QiSyncWire {

/// The protocol version this build speaks.
const int protocolVersion = 1;

/// A stored SQL value as JSON: null, string, number, true/false,
/// {"$int": "..."} for integers beyond 2^53, {"$bytes": "<base64>"}.
QJsonValue encodeValue(const QVariant &value);

/// The reverse of encodeValue(). FALSE (with `error` set) for malformed input.
bool decodeValue(const QJsonValue &json, QVariant *value, QString *error);

/// An HLC stamp or sequence number as a decimal string (64 bits don't fit a JSON number).
QString encodeNumber(qint64 value);

/// Accepts a decimal string or a JSON integer. FALSE if neither, or negative.
bool decodeNumber(const QJsonValue &json, qint64 *value);

QJsonObject encodeChange(const QiSyncChange &change);

/// `defaultNode` fills in a change's node when it has none (a push may omit it).
bool decodeChange(const QJsonObject &json, QiSyncChange *change, QString *error,
                  const QString &defaultNode = QString());

QJsonArray encodeChanges(const QList<QiSyncChange> &changes);
bool decodeChanges(const QJsonArray &json, QList<QiSyncChange> *changes, QString *error,
                   const QString &defaultNode = QString());

/// {"protocol": 1, "error": code, "message": message}
QJsonObject errorBody(const QString &code, const QString &message);

} // namespace QiSyncWire

#endif // QiSYNCWIRE_H
