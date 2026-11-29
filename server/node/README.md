# Qivot sync server for Node

A server for Qivot's offline sync (`QiSync`), in plain Node: `node:http` and
`node:sqlite`, with no npm dependencies. It speaks the same protocol as
`QiSyncServer` ([docs/sync-protocol.md](../../docs/sync-protocol.md)) and passes
the same test suite.

Use it when your backend runs Node rather than Qt. It stores field versions and
their values, not your app's tables, so it doesn't need your C++ models. It only
needs to know what is synced.

## Run it

Node 22.13 or newer.

1. Write the sync schema from your app. It's whatever your `QiSync` (or
   `QiSyncReplica`) syncs:

   ```c++
   QFile f("schema.json");
   f.open(QIODevice::WriteOnly);
   f.write(QJsonDocument(sync.replica().schema()).toJson());
   ```

2. Start the server:

   ```sh
   node server.mjs --schema schema.json --db sync.db --port 8080 --token "$SECRET"
   ```

   | Option | Default | |
   |---|---|---|
   | `--schema` | (required) | What's synced: tables, columns, and which columns point at other tables |
   | `--db` | `sync.db` | The SQLite file the server keeps |
   | `--port` | `8080` | `0` picks a free port |
   | `--host` | `127.0.0.1` | Use `0.0.0.0` to listen on every interface |
   | `--base` | `/sync` | Where `push` and `pull` live |
   | `--token` | none (or `$QIVOT_SYNC_TOKEN`) | Require `Authorization: Bearer <token>` |

3. Point devices at it:

   ```c++
   auto *http = new QiSyncHttpTransport(QUrl("https://example.com/sync"));
   http->setRawHeader("Authorization", "Bearer " + token);
   sync.setTransport(http);
   ```

For anything beyond a local network, put it behind a proxy that does TLS.

## Use it in your own server

`store.mjs` holds the protocol logic, and `createSyncServer()` wraps it in a
`node:http` server. To add the endpoints to an existing app, call the store
yourself:

```js
import { SyncStore, SyncError } from './store.mjs';
const store = new SyncStore('sync.db', schema);

app.post('/sync/push', (req, res) => {
  try { res.json({ protocol: 1, ...store.push(req.body), hlc: String(store.clock()) }); }
  catch (e) { res.status(e.status ?? 500).json({ protocol: 1, error: e.code, message: e.message }); }
});
app.get('/sync/pull', (req, res) => {
  try { res.json(store.pull(req.query.since, req.query.node, req.query.limit)); }
  catch (e) { res.status(e.status ?? 500).json({ protocol: 1, error: e.code, message: e.message }); }
});
```

Check permissions before calling the store: as in `QiSyncServer`, anyone
allowed to sync sees every synced table.

## Test it

`tools/run-sync-tests.sh <cmake build dir>` runs the protocol suite and three
C++ devices against this server and against `QiSyncServer`.
