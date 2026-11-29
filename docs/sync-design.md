# Offline sync: design

Status: built and tested. The merge engine (`QiSyncReplica`, `qiUlid()`), the
wire format (`QiSyncWire`), the server logic (`QiSyncHub`), the device API
(`QiSync`, `QiSyncHttpTransport`) and both servers (`QiSyncServer`, Qt 6.8+, and
[server/node](../server/node)). `tools/run-sync-tests.sh` runs the protocol
suite and three devices over HTTP against each server.
[`examples/syncnotes`](../examples/syncnotes) tries it from the command line.

Qivot apps keep their data in SQLite on the device. Offline sync lets several
devices edit that data while disconnected, and brings every copy to the same
state through a server once they reconnect. This document says how. The wire
format is in [sync-protocol.md](sync-protocol.md).

## Goals

- An app opts models into sync and keeps using Qivot as before: `save()`,
  `remove()`, bulk `update()`, even raw SQL. Every write is captured.
- Edits made offline are never lost silently. Two devices that edited different
  fields of the same record both keep their edit.
- Every copy converges: once all changes have reached everyone, all devices and
  the server hold identical data, whatever order the changes arrived in.
- Syncing is safe to interrupt and repeat. Sending the same changes twice does
  nothing the second time.
- The server can be Qivot's own (`QiSyncServer`, Qt 6) or anything that speaks
  the protocol. A Node server ships as the second implementation.

## Not in version 1

- Per-user data partitioning. Everyone who can reach the server syncs all of
  every synced table. Authentication is a hook; authorization by row is not.
- Schema changes between app versions. All devices and the server must declare
  the same synced columns.
- A SQL server database. Devices and the Qivot server both use SQLite.
- Changing a record's primary key.
- Custom conflict resolution. The app is told about conflicts but the rule is
  fixed (below).

## The model

### Every node is a replica

A device and the Qivot server run the same replica code: the same bookkeeping
tables and the same change capture. The server differs in one way: it gives
every change it accepts a global sequence number, which clients use as their
place in the stream. Because the server is a replica too, server-side code that
edits synced tables directly is captured like a device's edits.

### Records need ids nobody else will pick

A synced model must have a single string primary key (`QI_DECLARE_MODEL_NOID`
with `QiPrimary`). Auto-increment ids can't work: two offline devices would both
create row 17. Qivot adds `qiUlid()`, which makes sortable random ids
(`01JD3Q7…`), as the default way to fill one.

### Each field has a version

The unit of sync is one field of one record: `(table, key, column)`. Every such
field carries a version: a timestamp from a *hybrid logical clock* (HLC) plus the
id of the node that wrote it.

An HLC is a 64-bit number: milliseconds since 1970 in the high bits, a counter in
the low 16 bits. A node's clock never goes backwards: each new stamp is
`max(last + 1, now_ms << 16)`, and on receiving a stamp from elsewhere the node
moves its clock up to at least that stamp. So stamps respect cause and effect even
when device clocks disagree: an edit made after seeing another edit always
carries a later stamp.

Versions are compared as `(hlc, node)`. The node id only breaks exact ties, so
every node picks the same winner.

### Merging: per field, newest wins

When a field arrives from elsewhere:

- If it's newer than the local version of that field, take its value and its
  version.
- Otherwise ignore it. The local value is newer, or it's the same edit seen
  again.

That's the whole rule. A phone that changed `status` and a server that changed
`address` both win, because they touched different fields. If both changed
`status`, the later edit wins on every node.

### Conflicts: edits that didn't see each other

Every recorded edit also remembers its *base*: the version of the field it
replaced. An incoming edit whose base isn't the local version was made without
seeing it. If it wins, the local value is gone without its author's knowledge:
that's a conflict, and the node that notices tells the app
(`QiSync::conflict`). An edit made after seeing the other one is not a conflict,
even though it replaces it.

While a device has edits the server hasn't received yet, further edits to the
same field keep the first one's base, so the server learns what the device last
saw from elsewhere.

In practice a device is told when one of its edits was replaced by a concurrent
one, which it discovers on the pull that brings the winner. The outcome is the
same everywhere either way; conflicts are information, not a choice.

### Deletes win

A delete is recorded as a version on a pseudo-field `_deleted`. Once a record is
deleted, it stays deleted: later edits to its fields, from any node, are
discarded. This is simpler and more predictable than letting a concurrent edit
bring back half a record. To restore something, create a new record.

A record whose parent (through a foreign key) is deleted is deleted too. This
happens when one device deletes a note while another adds a tag to it offline:
the node that notices the orphan deletes it and records that delete, so it
reaches everyone. An edit that arrives for a deleted record, made after the
delete, is reported as a conflict.

The bookkeeping row for a deleted record is kept as a tombstone so the delete
reaches every node. Tombstones can be purged after a retention period (a server
setting); a device that has been offline longer than that must resync from
scratch.

## Capturing changes

The change hooks Qivot already has report the table and row, but not which
columns changed, and nothing for bulk updates or raw SQL. Sync needs both, so it
uses SQLite triggers. Qivot already keeps its full-text indexes in step with
triggers, so this is a known pattern here.

For each synced table, `QiSync` installs three triggers, generated from the
model's fields:

- **After insert:** stamp every column of the new row.
- **After update:** stamp each column whose value changed
  (`OLD.col IS NOT NEW.col`).
- **After delete:** stamp `_deleted`.

The clock runs inside SQLite, so a trigger can stamp without calling back into
C++. It uses `julianday('now')` converted to milliseconds, and keeps the last
stamp in a one-row table.

While a node is applying changes it received, it sets a flag that the triggers
check, so incoming changes aren't recorded again as local ones.

### Bookkeeping tables

| Table | Holds |
|---|---|
| `qivot_sync_state` | key/value: this node's id, the last server sequence pulled, the last local change pushed |
| `qivot_sync_clock` | one row: the last HLC stamp, the local change counter, the "applying" flag, a clock offset used only by tests |
| `qivot_sync_fields` | one row per `(tbl, pk, col)`: `hlc`, `node`, `seq`, and the base `base_hlc`, `base_node` |

`seq` is the order in which this node recorded the change. On a device, it
decides what still has to be pushed. On the server, it's the global sequence
clients pull by. `QiSyncReplica::install()` creates the tables and (re)creates
the triggers; it's safe to call on every start.

## Syncing

A sync is a push followed by a pull. Each is one HTTP request, and either can
fail and be retried without harm.

**Push.** The device collects its own field versions with `seq` above the last
push it knows succeeded. It reads their current values from the tables and sends
them. The server merges each one, gives every field it accepts a new sequence
number, and replies. The device then records how far it got. If the reply is
lost, the device pushes the same fields again next time, and the server sees
versions it already has and ignores them.

**Pull.** The device sends the last server sequence it has. The server returns
field versions with a higher sequence that came from other nodes, with their
values, in sequence order, up to a page limit. The device merges them in one
transaction, with foreign-key checks deferred to the end, so a child record can
arrive before its parent. It then stores the new cursor. If there are more
pages, it keeps pulling.

Every record in a push or a page is sent whole (each field with its own
version), and after the records its foreign keys point at. So a new record is
inserted with all its NOT NULL columns, and a page never holds a child without
its parent. Receivers ignore the fields they already have.

## Values on the wire

Values travel as their stored SQL form, not as model fields, so a server doesn't
need the app's C++ classes to relay them. JSON can't carry bytes or exact 64-bit
integers, so those get a small wrapper: `{"$bytes": "<base64>"}` and
`{"$int": "9007199254740993"}`. Everything else is plain JSON. See the protocol
for the details.

## The pieces

| Class | Role | Qt |
|---|---|---|
| `qiUlid()` | new string ids | 5.15+ |
| `QiSyncReplica` | bookkeeping tables, triggers, collect local changes, merge incoming ones | 5.15+ |
| `QiSyncHub` | the server's logic, with no HTTP: accept a push, answer a pull | 5.15+ |
| `QiSync` | the device's API: which models, which server, `sync()`, signals | 5.15+ |
| `QiSyncWire` | the JSON form of changes and values | 5.15+ |
| `QiSyncTransport` | how `QiSync` reaches a hub: over HTTP (`QiSyncHttpTransport`), or in-process (`QiSyncLocalTransport`) | 5.15+ |
| `QiSyncServer` | serves a `QiSyncHub` over HTTP with `QHttpServer` (CMake target `Qivot::syncserver`) | 6.8+ |
| `server/node/` | a second server in Node, for backends that aren't C++: no dependencies, schemaless storage | Node 22.13+ |

Splitting the hub from the HTTP server means everything except the HTTP layer is
tested on both Qt 5.15 and Qt 6, with devices and server in one process. A
shared set of protocol tests (`tests/sync-protocol/conformance.mjs`) then runs
against both real servers.

The Node server stores field versions and values, not the app's tables, so it
only needs the sync schema (`QiSyncReplica::schema()`): which tables and
columns are synced, and which columns point at other tables. It uses that to
refuse unknown columns, to send parents before children, and to delete records
whose parent was deleted.

## Device API sketch

```c++
QiSync sync;                                   // on the default connection
sync.addModel<Note>();                         // installs triggers on "note"
sync.install();
auto *http = new QiSyncHttpTransport(QUrl("https://example.com/sync"));
http->setRawHeader("Authorization", "Bearer " + token);
sync.setTransport(http);                       // QiSync owns it

QObject::connect(&sync, &QiSync::synced, [](const QiSyncStats &s) { ... });
QObject::connect(&sync, &QiSync::failed,
                 [](const QString &error, const QString &message, int status) { ... });
QObject::connect(&sync, &QiSync::conflict, [](const QiSyncConflict &c) { ... });

sync.syncNow();                                // on a worker thread when it can
sync.setAutoSync(30 * 1000);                   // or every 30 s, and after local edits
```

## Server API sketch

```c++
QiSyncServer server;                           // Qt 6
server.addModel<Note>();
server.setAuthenticator([](const QHttpServerRequest &r) {
    return r.value("Authorization") == "Bearer secret";
});
server.listen(QHostAddress::Any, 8080);
```

## Tests that prove it

These run in-process, on two device replicas and one hub:

- A record created on device A appears on device B, whole.
- A edits `title` and B edits `body` offline: after syncing, both have both.
- A and B edit `title` offline: both end with the later edit, and the device
  whose edit was replaced is told. An edit made after seeing the other isn't
  reported.
- A deletes a note while B tags it offline: the tag is deleted everywhere.
- Clock skew: B's clock is an hour behind, yet an edit B made after seeing A's
  edit still wins.
- Delete vs edit: A deletes while B edits. After syncing the record is gone
  everywhere and stays gone.
- A reply is lost after a push, and the push is repeated: no duplicates and no
  extra versions.
- Changes from bulk `update()` and raw SQL are captured.
- A child record that arrives before its parent applies cleanly.
- Paging: 10,000 changes pulled across several pages.
- Convergence: random edits, deletes and syncs on three devices, over eight
  different histories, all end identical.
