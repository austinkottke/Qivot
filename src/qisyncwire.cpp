#include <QByteArray>
#include <cmath>
#include "qisyncwire.h"

namespace {

const qint64 qiSyncMaxSafeInteger = (qint64(1) << 53) - 1;

bool qiSyncIsIntegerType(int type) {
    switch (type) {
    case QMetaType::Int: case QMetaType::UInt: case QMetaType::Long: case QMetaType::ULong:
    case QMetaType::LongLong: case QMetaType::ULongLong: case QMetaType::Short:
    case QMetaType::UShort: case QMetaType::Char: case QMetaType::SChar: case QMetaType::UChar:
        return true;
    default:
        return false;
    }
}

bool qiSyncParseDecimal(const QString &text, qint64 *value) {
    if (text.isEmpty())
        return false;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (!(ch.isDigit() || (i == 0 && ch == QLatin1Char('-') && text.size() > 1)))
            return false;
    }
    bool ok = false;
    *value = text.toLongLong(&ok);
    return ok;
}

} // namespace

QJsonValue QiSyncWire::encodeValue(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue(QJsonValue::Null);
    const int type = value.userType();
    if (type == QMetaType::Bool)
        return QJsonValue(value.toBool());
    if (qiSyncIsIntegerType(type)) {
        if (type == QMetaType::ULongLong || type == QMetaType::ULong) {
            const qulonglong u = value.toULongLong();
            if (u <= qulonglong(qiSyncMaxSafeInteger))
                return QJsonValue(double(u));
            QJsonObject big;
            big.insert(QStringLiteral("$int"), QString::number(u));
            return big;
        }
        const qint64 n = value.toLongLong();
        if (n >= -qiSyncMaxSafeInteger && n <= qiSyncMaxSafeInteger)
            return QJsonValue(double(n));
        QJsonObject big;
        big.insert(QStringLiteral("$int"), QString::number(n));
        return big;
    }
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (!std::isfinite(d))
            return QJsonValue(QJsonValue::Null);          // SQL REAL can't hold these either
        return QJsonValue(d);
    }
    if (type == QMetaType::QByteArray) {
        QJsonObject bytes;
        bytes.insert(QStringLiteral("$bytes"), QString::fromLatin1(value.toByteArray().toBase64()));
        return bytes;
    }
    return QJsonValue(value.toString());
}

bool QiSyncWire::decodeValue(const QJsonValue &json, QVariant *value, QString *error) {
    switch (json.type()) {
    case QJsonValue::Null:
        *value = QVariant();
        return true;
    case QJsonValue::Bool:
        *value = json.toBool();
        return true;
    case QJsonValue::String:
        *value = json.toString();
        return true;
    case QJsonValue::Double: {
        const double d = json.toDouble();
        if (std::trunc(d) == d && std::fabs(d) <= double(qiSyncMaxSafeInteger))
            *value = QVariant(qint64(d));
        else
            *value = QVariant(d);
        return true;
    }
    case QJsonValue::Object: {
        const QJsonObject o = json.toObject();
        if (o.size() == 1 && o.contains(QStringLiteral("$int"))) {
            qint64 n = 0;
            const QString text = o.value(QStringLiteral("$int")).toString();
            if (qiSyncParseDecimal(text, &n)) {
                *value = QVariant(n);
                return true;
            }
            bool ok = false;
            const qulonglong u = text.toULongLong(&ok);   // beyond qint64: a quint64
            if (ok && !text.startsWith(QLatin1Char('-'))) {
                *value = QVariant(u);
                return true;
            }
            *error = QStringLiteral("bad $int: %1").arg(text);
            return false;
        }
        if (o.size() == 1 && o.contains(QStringLiteral("$bytes"))) {
            const QByteArray b64 = o.value(QStringLiteral("$bytes")).toString().toLatin1();
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            const auto decoded = QByteArray::fromBase64Encoding(b64, QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) {
                *error = QStringLiteral("bad $bytes");
                return false;
            }
            *value = QVariant(decoded.decoded);
#else
            *value = QVariant(QByteArray::fromBase64(b64));
#endif
            return true;
        }
        *error = QStringLiteral("a value object must be {\"$int\": ...} or {\"$bytes\": ...}");
        return false;
    }
    default:
        *error = QStringLiteral("unsupported value");
        return false;
    }
}

QString QiSyncWire::encodeNumber(qint64 value) {
    return QString::number(value);
}

bool QiSyncWire::decodeNumber(const QJsonValue &json, qint64 *value) {
    if (json.isString())
        return qiSyncParseDecimal(json.toString(), value) && *value >= 0;
    if (json.isDouble()) {
        const double d = json.toDouble();
        if (std::trunc(d) != d || d < 0 || d > double(qiSyncMaxSafeInteger))
            return false;
        *value = qint64(d);
        return true;
    }
    return false;
}

QJsonObject QiSyncWire::encodeChange(const QiSyncChange &c) {
    QJsonObject o;
    o.insert(QStringLiteral("table"), c.table);
    o.insert(QStringLiteral("pk"), c.pk);
    o.insert(QStringLiteral("col"), c.col);
    o.insert(QStringLiteral("hlc"), encodeNumber(c.hlc));
    o.insert(QStringLiteral("node"), c.node);
    o.insert(QStringLiteral("value"), encodeValue(c.value));
    if (c.baseHlc && !c.baseNode.isEmpty()) {
        QJsonObject base;
        base.insert(QStringLiteral("hlc"), encodeNumber(c.baseHlc));
        base.insert(QStringLiteral("node"), c.baseNode);
        o.insert(QStringLiteral("base"), base);
    } else {
        o.insert(QStringLiteral("base"), QJsonValue(QJsonValue::Null));
    }
    return o;
}

bool QiSyncWire::decodeChange(const QJsonObject &o, QiSyncChange *c, QString *error,
                              const QString &defaultNode) {
    for (const char *key : { "table", "pk", "col" }) {
        const QJsonValue v = o.value(QLatin1String(key));
        if (!v.isString() || v.toString().isEmpty()) {
            *error = QStringLiteral("a change needs a non-empty \"%1\" string").arg(QLatin1String(key));
            return false;
        }
    }
    c->table = o.value(QStringLiteral("table")).toString();
    c->pk = o.value(QStringLiteral("pk")).toString();
    c->col = o.value(QStringLiteral("col")).toString();
    if (!decodeNumber(o.value(QStringLiteral("hlc")), &c->hlc)) {
        *error = QStringLiteral("a change needs \"hlc\" as a decimal string");
        return false;
    }
    const QJsonValue node = o.value(QStringLiteral("node"));
    c->node = node.isString() ? node.toString() : defaultNode;
    if (c->node.isEmpty()) {
        *error = QStringLiteral("a change needs a \"node\"");
        return false;
    }
    if (!o.contains(QStringLiteral("value"))) {
        *error = QStringLiteral("a change needs a \"value\"");
        return false;
    }
    if (!decodeValue(o.value(QStringLiteral("value")), &c->value, error))
        return false;

    c->baseHlc = 0;
    c->baseNode.clear();
    const QJsonValue base = o.value(QStringLiteral("base"));
    if (base.isObject()) {
        const QJsonObject b = base.toObject();
        if (!decodeNumber(b.value(QStringLiteral("hlc")), &c->baseHlc)
            || !b.value(QStringLiteral("node")).isString()) {
            *error = QStringLiteral("\"base\" needs \"hlc\" and \"node\"");
            return false;
        }
        c->baseNode = b.value(QStringLiteral("node")).toString();
    } else if (!base.isNull() && !base.isUndefined()) {
        *error = QStringLiteral("\"base\" must be an object or null");
        return false;
    }
    return true;
}

QJsonArray QiSyncWire::encodeChanges(const QList<QiSyncChange> &changes) {
    QJsonArray out;
    for (const QiSyncChange &c : changes)
        out.append(encodeChange(c));
    return out;
}

bool QiSyncWire::decodeChanges(const QJsonArray &json, QList<QiSyncChange> *changes,
                               QString *error, const QString &defaultNode) {
    changes->clear();
    changes->reserve(json.size());
    for (int i = 0; i < json.size(); ++i) {
        if (!json.at(i).isObject()) {
            *error = QStringLiteral("change %1 is not an object").arg(i);
            return false;
        }
        QiSyncChange c;
        if (!decodeChange(json.at(i).toObject(), &c, error, defaultNode)) {
            *error = QStringLiteral("change %1: %2").arg(i).arg(*error);
            return false;
        }
        *changes << c;
    }
    return true;
}

QJsonObject QiSyncWire::errorBody(const QString &code, const QString &message) {
    QJsonObject o;
    o.insert(QStringLiteral("protocol"), protocolVersion);
    o.insert(QStringLiteral("error"), code);
    o.insert(QStringLiteral("message"), message);
    return o;
}
