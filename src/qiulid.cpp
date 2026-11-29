#include <QDateTime>
#include <QMutex>
#include <QRandomGenerator>
#include <cstring>
#include "qiulid.h"

namespace {

const char qiUlidAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

/// 128 bits: 6 bytes of time, 10 bytes of randomness, big-endian.
struct QiUlidBits {
    quint8 b[16];
};

QString qiUlidEncode(const QiUlidBits &bits) {
    // 26 characters x 5 bits = 130 bits: the first character holds the top
    // 3 bits (with two leading zero bits).
    QString out(26, QChar('0'));
    for (int i = 0; i < 26; ++i) {
        const int start = i * 5 - 2;            // first bit of this character
        int value = 0;
        for (int k = 0; k < 5; ++k) {
            const int bit = start + k;
            value <<= 1;
            if (bit >= 0)
                value |= (bits.b[bit / 8] >> (7 - bit % 8)) & 1;
        }
        out[i] = QLatin1Char(qiUlidAlphabet[value]);
    }
    return out;
}

void qiUlidSetTime(QiUlidBits *bits, qint64 ms) {
    for (int i = 0; i < 6; ++i)
        bits->b[i] = quint8((quint64(ms) >> (8 * (5 - i))) & 0xff);
}

void qiUlidRandomize(QiUlidBits *bits) {
    quint32 words[3];
    QRandomGenerator::system()->fillRange(words, 3);
    for (int i = 0; i < 10; ++i)
        bits->b[6 + i] = quint8(words[i / 4] >> (8 * (i % 4)));
}

/// Add one to the 80-bit random part. FALSE if it overflowed.
bool qiUlidIncrement(QiUlidBits *bits) {
    for (int i = 15; i >= 6; --i) {
        if (++bits->b[i] != 0)
            return true;
    }
    return false;
}

QMutex qiUlidMutex;
qint64 qiUlidLastMs = -1;
QiUlidBits qiUlidLast;

} // namespace

QString qiUlid() {
    QMutexLocker lock(&qiUlidMutex);
    qint64 ms = QDateTime::currentMSecsSinceEpoch();
    if (ms <= qiUlidLastMs) {
        // Same millisecond (or the clock stepped back): count up, so ids from
        // this process keep sorting in the order they were made.
        ms = qiUlidLastMs;
        if (!qiUlidIncrement(&qiUlidLast)) {
            ms = ++qiUlidLastMs;                 // 2^80 ids in one ms: borrow the next
            qiUlidSetTime(&qiUlidLast, ms);
            qiUlidRandomize(&qiUlidLast);
        }
        return qiUlidEncode(qiUlidLast);
    }
    qiUlidLastMs = ms;
    qiUlidSetTime(&qiUlidLast, ms);
    qiUlidRandomize(&qiUlidLast);
    return qiUlidEncode(qiUlidLast);
}

QString qiUlid(qint64 msecsSinceEpoch) {
    QiUlidBits bits;
    qiUlidSetTime(&bits, msecsSinceEpoch);
    qiUlidRandomize(&bits);
    return qiUlidEncode(bits);
}

qint64 qiUlidTime(const QString &ulid) {
    if (ulid.size() != 26)
        return -1;
    quint64 ms = 0;
    for (int i = 0; i < 10; ++i) {       // the first 10 characters: 50 bits, 48 used
        const char c = ulid.at(i).toUpper().toLatin1();
        const char *p = c ? strchr(qiUlidAlphabet, c) : nullptr;
        if (!p)
            return -1;
        ms = (ms << 5) | quint64(p - qiUlidAlphabet);
    }
    if (ms >> 48)                        // the top 2 bits must be zero
        return -1;
    for (int i = 10; i < 26; ++i) {
        const char c = ulid.at(i).toUpper().toLatin1();
        if (!c || !strchr(qiUlidAlphabet, c))
            return -1;
    }
    return qint64(ms);
}
