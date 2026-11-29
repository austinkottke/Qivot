# Offline sync protocol, version 1

Status: draft for review.

This is the contract between a device running `QiSync` and a sync server. Both
`QiSyncServer` and the Node server in `server/node/` implement it, and a shared
test suite checks them against it. [sync-design.md](sync-design.md) explains the
model behind it.

## Basics

- HTTP, with JSON bodies (`Content-Type: application/json`, UTF-8).
- Everything lives under a base URL chosen by the server, written `{base}` below,
  for example `https://example.com/sync`.
- Every request and response carries `"protocol": 1`.
- Authentication is up to the server. Devices send whatever headers the app sets,
  typically `Authorization: Bearer …`.

## Change

The unit that travels in both directions is a change: a new version of one field
of one record.

```json
{
  "table": "note",
  "pk":    "01JD3Q7Z8X5V0K2M4N6P8R0T2V",
  "col":   "title",
  "hlc":   "113040209297358848",
  "node":  "01JD3Q5A1B2C3D4E5F6G7H8J9K",
  "value": "Shopping list",
  "base":  { "hlc": "113040209201234944", "node": "01JD3Q4ZZZ…" }
}
```

| Key | Meaning |
|---|---|
| `table` | The table name. |
| `pk` | The record's primary key: a string. |
| `col` | The column, or `_deleted` for a delete. |
| `hlc` | The version: a hybrid logical clock stamp, as a decimal string, because it doesn't fit in a JSON number. Milliseconds since 1970 times 65536, plus a counter. |
| `node` | The id of the node that made this edit. Pulled changes always have it; on a push it's the pushing device, so it may be left out. |
| `value` | The new value (see [Values](#values)). For `_deleted`, `true`. |
| `base` | The version this edit replaced, or `null` if the field had none (and for a delete). Used only to detect conflicts. Relay it unchanged. |

### Ordering versions

Version *a* is newer than *b* if `a.hlc > b.hlc` numerically or, when they're
equal, if `a.node > b.node` comparing the strings byte by byte. Two changes with
the same `hlc` and `node` are the same edit.

### Merging a change

Every receiver, server or device, applies the same rule:

1. If the record has a `_deleted` version, ignore the change. A delete is final.
2. If the change is `_deleted`, delete the record and keep the version as a
   tombstone.
3. Otherwise, if the change is newer than the receiver's version of that field,
   or the receiver has none, store the value, the version and the base.
4. Otherwise ignore it.
5. After a batch, a record whose foreign key points at a deleted record is
   deleted too, as a new delete made by the receiver.

A receiver may report a conflict when a change from another node wins although
its `base` isn't the receiver's version: the two edits didn't see each other.

A receiver must also move its own clock up to at least the change's `hlc`.

### Values

Values are the stored SQL form of the column:

| SQL value | JSON |
|---|---|
| NULL | `null` |
| TEXT | a string |
| INTEGER, within ±(2^53 − 1) | a number with no fraction or exponent |
| INTEGER, outside that range | `{"$int": "9223372036854775807"}` |
| REAL | a number. A whole-valued REAL may arrive as `1`, so receivers store values by the column's type. |
| BLOB | `{"$bytes": "<standard base64>"}` |

Booleans, dates, lists and JSON fields are whatever Qivot stores for them in SQL
(integers and text).

## Push

`POST {base}/push`

The device sends each record it edited that the server hasn't confirmed yet,
whole, as in a pull.

```json
{
  "protocol": 1,
  "node": "01JD3Q5A1B2C3D4E5F6G7H8J9K",
  "changes": [ { "table": "note", "pk": "…", "col": "title", "hlc": "…", "value": "…" } ]
}
```

The server merges the whole batch in one transaction: all of it or none of it.
Each change it stores gets the next number in the server's global sequence. On
success:

```json
{ "protocol": 1, "accepted": 12, "ignored": 3, "hlc": "113040209297420288" }
```

- `accepted`: changes that were newer and stored.
- `ignored`: changes that lost, were already known, or hit a deleted record. A
  repeated push is all `ignored` and is not an error.
- `hlc`: the server's clock. The device moves its clock up to at least this.

Once the device gets a success, it marks those changes as pushed. If the reply is
lost, it pushes them again later; that's safe.

## Pull

`GET {base}/pull?since=<cursor>&node=<device id>&limit=<n>`

- `since`: the last `cursor` this device received, or `0` on its first sync.
- `node`: the device's id. The server leaves out changes made by that node.
- `limit`: optional, at most this many changes per page. The server picks the
  default (Qivot's is 1000).

```json
{
  "protocol": 1,
  "changes": [ { "table": "note", "pk": "…", "col": "title", "hlc": "…", "node": "…", "value": "…" } ],
  "cursor": "4821",
  "more": true,
  "hlc": "113040209297420288"
}
```

- `changes`: each record touched since `since`, whole: every field with its
  current value and version, or a deleted record as its `_deleted` change alone.
  Records come in server-sequence order, each after the records its foreign
  keys point at. Fields the device already has are simply ignored.
- `limit` counts field versions changed since `since`; a page may hold more
  fields than that, to send records whole and with their parents.
- `cursor`: the sequence number of the last change in the page, as a decimal
  string. If no changes were left, it's the server's current sequence.
- `more`: `true` if the device should pull again right away with the new
  `cursor`.
- `hlc`: the server's clock, as for push.

The device applies a page in one transaction, with foreign-key checks deferred to
the end, then stores `cursor`.

## Errors

Any failure is a non-2xx status with this body:

```json
{ "protocol": 1, "error": "unknown_column", "message": "note.colour is not synced" }
```

| Status | `error` | Meaning and what the device does |
|---|---|---|
| 400 | `bad_request` | Malformed JSON or a missing key. A bug: report it, don't retry. |
| 401 | `unauthorized` | Report it to the app, which needs to sign in again. |
| 409 | `protocol_mismatch` | Different protocol versions. Report it; the app needs updating. |
| 410 | `resync_required` | `since` is older than the server keeps tombstones for. The device clears its synced tables and pulls from `0`. |
| 422 | `unknown_table`, `unknown_column` | The device and the server disagree on what's synced. Report it. |
| 422 | `invalid_data` | The batch breaks a constraint the merge can't resolve, e.g. a record pointing at a parent that doesn't exist and was never deleted. Report it; sending it again won't help. |
| 5xx | any | Retry later, with backoff. |

## Ids

Node ids and record keys are ULIDs: 26 characters of Crockford base32, the first
10 being the creation time. Any string is accepted, but keys must be unique
across all nodes, and ULIDs make that easy.
