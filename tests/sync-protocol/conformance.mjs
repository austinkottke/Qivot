// The sync protocol (docs/sync-protocol.md), checked over HTTP against any
// server. Both QiSyncServer and server/node must pass it.
//
//   SYNC_URL=http://127.0.0.1:8080/sync SYNC_TOKEN=secret node --test tests/sync-protocol/conformance.mjs
//
// The server must sync tests/sync-protocol/schema.json (the test models) and
// require "Authorization: Bearer $SYNC_TOKEN". Every run uses fresh ids, so the
// suite can run again against the same server.

import { test } from 'node:test';
import assert from 'node:assert/strict';
import { randomBytes } from 'node:crypto';

const BASE = (process.env.SYNC_URL ?? '').replace(/\/+$/, '');
const TOKEN = process.env.SYNC_TOKEN ?? '';
if (!BASE) throw new Error('set SYNC_URL to the server base, e.g. http://127.0.0.1:8080/sync');

const auth = TOKEN ? { Authorization: `Bearer ${TOKEN}` } : {};
const id = () => randomBytes(13).toString('hex').toUpperCase();
const NOW = BigInt(Date.now()) << 16n;
let tick = 0n;
const stamp = () => String(NOW + (++tick) * 10n);       // increasing, near "now"

async function push(node, changes, { protocol = 1, headers = auth, raw } = {}) {
  const res = await fetch(`${BASE}/push`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json', ...headers },
    body: raw ?? JSON.stringify({ protocol, node, changes }),
  });
  return { status: res.status, body: await res.json() };
}

async function pull(node, since = '0', limit, headers = auth) {
  const q = new URLSearchParams({ since, node });
  if (limit !== undefined) q.set('limit', String(limit));
  const res = await fetch(`${BASE}/pull?${q}`, { headers });
  return { status: res.status, body: await res.json() };
}

/** Pull every page; returns all changes and the final cursor. */
async function pullAll(node, since = '0', limit) {
  const all = [];
  let cursor = since;
  for (let i = 0; i < 1000; i++) {
    const r = await pull(node, cursor, limit);
    assert.equal(r.status, 200, JSON.stringify(r.body));
    all.push(...r.body.changes);
    assert.ok(BigInt(r.body.cursor) >= BigInt(cursor), 'the cursor never goes back');
    cursor = r.body.cursor;
    if (!r.body.more) return { changes: all, cursor };
  }
  throw new Error('too many pages');
}

const change = (table, pk, col, value, extra = {}) =>
  ({ table, pk, col, hlc: stamp(), value, ...extra });

const noteChanges = (pk, title, extra = {}) => [
  change('sync_note', pk, 'title', title, extra),
  change('sync_note', pk, 'body', null, extra),
  change('sync_note', pk, 'done', 0, extra),
  change('sync_note', pk, 'rank', 1, extra),
];

const fieldsOf = (changes, pk) =>
  Object.fromEntries(changes.filter((c) => c.pk === pk).map((c) => [c.col, c]));

// --- requests ---------------------------------------------------------------------

test('refuses a request without the token', async () => {
  if (!TOKEN) return;
  const r = await pull(id(), '0', undefined, {});
  assert.equal(r.status, 401);
  assert.equal(r.body.error, 'unauthorized');
  assert.equal(r.body.protocol, 1);
});

test('refuses another protocol version', async () => {
  const r = await push(id(), [], { protocol: 2 });
  assert.equal(r.status, 409);
  assert.equal(r.body.error, 'protocol_mismatch');
});

test('refuses malformed pushes with 400', async () => {
  const pk = id();
  for (const raw of [
    'not json',
    JSON.stringify({ protocol: 1, changes: [] }),                                // no node
    JSON.stringify({ protocol: 1, node: 'N' }),                                  // no changes
    JSON.stringify({ protocol: 1, node: 'N', changes: [{ table: 'sync_note' }] }),
    JSON.stringify({ protocol: 1, node: 'N', changes: [{ ...change('sync_note', pk, 'title', 'x'), hlc: 'soon' }] }),
    JSON.stringify({ protocol: 1, node: 'N', changes: [change('sync_note', pk, 'title', { $int: '12x' })] }),
    JSON.stringify({ protocol: 1, node: 'N', changes: [change('sync_note', pk, 'title', { odd: 1 })] }),
    JSON.stringify({ protocol: 1, node: 'N', changes: [change('sync_note', pk, 'title', 'x', { base: 'yesterday' })] }),
  ]) {
    const r = await push('N', null, { raw });
    assert.equal(r.status, 400, raw);
    assert.equal(r.body.error, 'bad_request', raw);
  }
});

test('refuses malformed pulls with 400', async () => {
  assert.equal((await pull(id(), 'abc')).status, 400);
  assert.equal((await pull('', '0')).status, 400);
  assert.equal((await pull(id(), '0', 0)).status, 400);
});

test('refuses tables and columns it does not sync, all or nothing', async () => {
  const good = id();
  let r = await push(id(), [...noteChanges(good, 'kept?'), change('nope', id(), 'a', 1)]);
  assert.equal(r.status, 422);
  assert.equal(r.body.error, 'unknown_table');
  r = await push(id(), [change('sync_note', id(), 'colour', 'red')]);
  assert.equal(r.status, 422);
  assert.equal(r.body.error, 'unknown_column');
  const all = await pullAll(id());
  assert.equal(fieldsOf(all.changes, good).title, undefined, 'nothing from the refused batch was stored');
});

// --- push and pull ----------------------------------------------------------------

test('a pushed record reaches other nodes whole, and not its author', async () => {
  const author = id(), reader = id(), pk = id();
  const r = await push(author, noteChanges(pk, 'Shopping'));
  assert.equal(r.status, 200);
  assert.equal(r.body.accepted, 4);
  assert.equal(r.body.ignored, 0);
  assert.match(r.body.hlc, /^\d+$/);
  assert.ok(BigInt(r.body.hlc) >= NOW, 'the server clock has seen our stamps');

  const theirs = await pullAll(reader);
  const f = fieldsOf(theirs.changes, pk);
  assert.deepEqual(Object.keys(f).sort(), ['body', 'done', 'rank', 'title']);
  assert.equal(f.title.value, 'Shopping');
  assert.equal(f.title.node, author);
  assert.equal(f.body.value, null);
  assert.match(f.title.hlc, /^\d+$/);
  assert.equal(f.title.base, null);

  const mine = await pullAll(author);
  assert.equal(fieldsOf(mine.changes, pk).title, undefined, 'a node does not get its own edits back');
});

test('pushing the same changes again changes nothing', async () => {
  const node = id(), pk = id();
  const changes = noteChanges(pk, 'once');
  assert.equal((await push(node, changes)).body.accepted, 4);
  const again = await push(node, changes);
  assert.equal(again.status, 200);
  assert.equal(again.body.accepted, 0);
  assert.equal(again.body.ignored, 4);
});

test('values arrive exactly: big integers, bytes, unicode, reals', async () => {
  const node = id(), pk = id();
  const values = {
    title: 'ünïcödé ✓ 日本語 😀 "quoted" \\ back',
    body: { $bytes: Buffer.from([0, 1, 2, 255, 254]).toString('base64') },
    done: { $int: '9223372036854775807' },
    rank: -0.125,
  };
  await push(node, Object.entries(values).map(([col, v]) => change('sync_note', pk, col, v)));
  const f = fieldsOf((await pullAll(id())).changes, pk);
  assert.equal(f.title.value, values.title);
  assert.deepEqual(f.body.value, values.body);
  assert.deepEqual(f.done.value, values.done);
  assert.equal(f.rank.value, -0.125);
});

test('per field, the newer version wins', async () => {
  const a = id(), b = id(), reader = id(), pk = id();
  await push(a, noteChanges(pk, 'v1'));
  const { cursor } = await pullAll(reader);

  const older = { ...change('sync_note', pk, 'title', 'older'), hlc: String(NOW - 1000n) };
  let r = await push(b, [older]);
  assert.equal(r.body.accepted, 0, 'an older version is ignored');

  r = await push(b, [change('sync_note', pk, 'title', 'newer')]);
  assert.equal(r.body.accepted, 1);
  r = await push(a, [change('sync_note', pk, 'body', 'from A')]);  // another field: both stay
  assert.equal(r.body.accepted, 1);

  const f = fieldsOf((await pullAll(reader, cursor)).changes, pk);
  assert.equal(f.title.value, 'newer');
  assert.equal(f.title.node, b);
  assert.equal(f.body.value, 'from A');
});

test('the same hlc is decided by the node id', async () => {
  const pk = id(), hlc = stamp();
  await push('NODE-A', [{ ...change('sync_note', pk, 'title', 'from A'), hlc }]);
  const r = await push('NODE-B', [{ ...change('sync_note', pk, 'title', 'from B'), hlc }]);
  assert.equal(r.body.accepted, 1, '"NODE-B" > "NODE-A"');
  const back = await push('NODE-A', [{ ...change('sync_note', pk, 'title', 'from A again'), hlc }]);
  assert.equal(back.body.accepted, 0, 'the same version is known');
  const f = fieldsOf((await pullAll(id())).changes, pk);
  assert.equal(f.title.value, 'from B');
});

test('base is stored and relayed', async () => {
  const pk = id();
  await push(id(), [change('sync_note', pk, 'title', 'edited',
    { base: { hlc: '12345', node: 'EARLIER-NODE' } })]);
  const f = fieldsOf((await pullAll(id())).changes, pk);
  assert.deepEqual(f.title.base, { hlc: '12345', node: 'EARLIER-NODE' });
});

test('a delete is final, and sent alone', async () => {
  const a = id(), pk = id();
  await push(a, noteChanges(pk, 'doomed'));
  let r = await push(a, [change('sync_note', pk, '_deleted', true)]);
  assert.equal(r.body.accepted, 1);
  r = await push(id(), [change('sync_note', pk, 'title', 'too late')]);
  assert.equal(r.body.accepted, 0);
  assert.equal(r.body.ignored, 1);
  const f = fieldsOf((await pullAll(id())).changes, pk);
  assert.deepEqual(Object.keys(f), ['_deleted']);
  assert.equal(f._deleted.value, true);
});

test('a record whose parent was deleted is deleted too', async () => {
  const a = id(), note = id(), tag = id();
  await push(a, noteChanges(note, 'parent'));
  await push(a, [change('sync_note', note, '_deleted', true)]);
  const r = await push(id(), [change('sync_tag', tag, 'label', 'late'), change('sync_tag', tag, 'note', note)]);
  assert.equal(r.status, 200);
  const f = fieldsOf((await pullAll(id())).changes, tag);
  assert.deepEqual(Object.keys(f), ['_deleted'], 'the orphan tag is deleted');
});

test('a record pointing at a parent that never existed is refused, all or nothing', async () => {
  const kept = id(), tag = id();
  const r = await push(id(), [
    ...noteChanges(kept, 'should not stay'),
    change('sync_tag', tag, 'label', 'orphan'), change('sync_tag', tag, 'note', 'NO-SUCH-NOTE'),
  ]);
  assert.equal(r.status, 422);
  assert.equal(r.body.error, 'invalid_data');
  const all = await pullAll(id());
  assert.equal(fieldsOf(all.changes, kept).title, undefined);
});

test('paging: every record arrives, whole, after its parent', async () => {
  const author = id(), notes = [], tags = [];
  const batch = [];
  for (let i = 0; i < 12; i++) {
    const note = id();
    notes.push(note);
    batch.push(...noteChanges(note, `n${i}`));
  }
  await push(author, batch);
  // Tags pushed later; then the notes edited, so each note's latest version
  // comes after its tag in the server's sequence.
  const tagBatch = [];
  for (const note of notes) {
    const tag = id();
    tags.push(tag);
    tagBatch.push(change('sync_tag', tag, 'label', 'l'), change('sync_tag', tag, 'note', note));
  }
  await push(author, tagBatch);
  await push(author, notes.map((n) => change('sync_note', n, 'title', 'edited')));

  const reader = id();
  const pages = [];
  let cursor = '0';
  for (let i = 0; i < 1000; i++) {
    const r = await pull(reader, cursor, 5);
    assert.equal(r.status, 200);
    pages.push(r.body.changes);
    cursor = r.body.cursor;
    if (!r.body.more) break;
  }
  assert.ok(pages.length > 3, `several pages (${pages.length})`);
  const seen = new Set();
  for (const page of pages) {
    const inPage = new Set();
    for (const c of page) {
      inPage.add(`${c.table}/${c.pk}`);
      if (c.table === 'sync_tag' && c.col === 'note')
        assert.ok(inPage.has(`sync_note/${c.value}`) || seen.has(`sync_note/${c.value}`),
                  'a tag never arrives before its note');
    }
    for (const k of inPage) seen.add(k);
  }
  for (const n of notes) assert.ok(seen.has(`sync_note/${n}`));
  for (const t of tags) assert.ok(seen.has(`sync_tag/${t}`));
  const all = pages.flat();
  for (const n of notes) assert.equal(fieldsOf(all, n).title.value, 'edited');
});

test('a pull with nothing new returns the current cursor and no changes', async () => {
  const reader = id();
  const first = await pullAll(reader);
  const again = await pull(reader, first.cursor);
  assert.equal(again.status, 200);
  assert.deepEqual(again.body.changes, []);
  assert.equal(again.body.more, false);
  assert.equal(again.body.cursor, first.cursor);
});
