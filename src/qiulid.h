#ifndef QiULID_H
#define QiULID_H

#include <QString>
#include <QtGlobal>

/// A new ULID: a unique id that sorts by creation time
/**
  26 characters of Crockford base32 (`01JD3Q7Z8X5V0K2M4N6P8R0T2V`): 48 bits of
  milliseconds since 1970, then 80 random bits from the system's secure random
  source. Use it to fill a string primary key, so records created offline on
  different devices never collide:

\code
    Note n;
    n.noteId = qiUlid();
    n.save();
\endcode

  Ids made in this process sort in the order they were made, even within one
  millisecond: the random part then counts up instead of being redrawn.

  @threadsafe
 */
QString qiUlid();

/// The ULID for a given time, with fresh random bits (for tests and backfills).
QString qiUlid(qint64 msecsSinceEpoch);

/// The creation time stored in a ULID, in milliseconds since 1970, or -1 if
/// `ulid` is not a valid ULID.
qint64 qiUlidTime(const QString &ulid);

#endif // QiULID_H
