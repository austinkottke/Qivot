# syncnotes: offline sync from the command line

Every `--db` file is a device. Edit notes on several devices while they're
"offline" (between syncs), then sync them through a server and watch the edits
merge.

## Build

```sh
qmake && make                       # Qt 5.15+; `serve` needs Qt 6.8+ with HttpServer
```

Or with CMake from the repository root: `-DQIVOT_BUILD_EXAMPLES=ON`, target
`syncnotes`.

## Try it

One terminal runs the server:

```sh
./syncnotes --db server.db serve                  # http://127.0.0.1:8080/sync
```

On Qt 5, or if you'd rather, run the Node server instead:

```sh
./syncnotes schema > schema.json
node ../../server/node/server.mjs --schema schema.json
```

Two more terminals are the devices:

```sh
./syncnotes --db phone.db add "Shopping" "milk"   # added 8KQ2ZV
./syncnotes --db phone.db sync
./syncnotes --db laptop.db sync
./syncnotes --db laptop.db list                   # 8KQ2ZV  [ ] Shopping -- milk

./syncnotes --db phone.db edit 8KQ2ZV title Groceries          # offline...
./syncnotes --db laptop.db edit 8KQ2ZV body "milk, eggs"       # ...both of them
./syncnotes --db phone.db sync
./syncnotes --db laptop.db sync
./syncnotes --db phone.db sync
./syncnotes --db phone.db list                    # 8KQ2ZV  [ ] Groceries -- milk, eggs
```

| Command | |
|---|---|
| `add <title> [body]` | A new note, with a ULID key made on this device |
| `list` | This device's notes |
| `edit <id> title\|body\|done <value>` | Change one field |
| `delete <id>` | Delete a note |
| `sync [--server URL] [--token T]` | Push this device's edits, pull everyone else's |
| `serve [--port N] [--token T]` | Run `QiSyncServer` on `--db` |
| `schema` | Print the sync schema, for the Node server |

`demo.sh` runs four scenarios end to end with a phone and a laptop:
1. A new note reaches the other device.
2. Edits to different fields both survive.
3. Edits to the same field: the later one wins, and the other device is told.
4. A delete beats a concurrent edit.

```sh
./demo.sh ./syncnotes           # with QiSyncServer
./demo.sh ./syncnotes --node    # with server/node
```

## What's in the code

`main.cpp` covers the whole of offline sync for a device:
- a model with a string key (`QI_DECLARE_MODEL_NOID` + `qiUlid()`);
- `QiSync` set up on every start (`addModel`, then `install`);
- `QiSyncHttpTransport` to reach the server;
- the `conflict` signal.

Saving and deleting notes is ordinary Qivot. Sync records those changes on its
own.
