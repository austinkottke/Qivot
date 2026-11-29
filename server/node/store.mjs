// The sync store: Qivot's offline-sync protocol (docs/sync-protocol.md) over
// node:sqlite. It keeps field versions and their values, not the app's tables,
// so it needs no copy of the app's schema beyond the list of what is synced.

import { DatabaseSync } from 'node:sqlite';
import { randomBytes } from 'node:crypto';

export const PROTOCOL = 1;
const DELETED = '_deleted';

/** A protocol error: HTTP status + error code + message. */
export class SyncError extends Error {
  constructor(status, code, message) {
    super(message);
    this.status = status;
    this.code = code;
  }
}

const CROCKFORD = '0123456789ABCDEFGHJKMNPQRSTVWXYZ';

/** A ULID: 48 bits of milliseconds, 80 random bits, Crockford base32. */
export function ulid(ms = Date.now()) {
  let time = BigInt(ms);
  let out = '';
  for (let i = 0; i < 10; i++) {
    out = CROCKFORD[Number(time & 31n)] + out;
    time >>= 5n;
  }
  const random = randomBytes(10);
  let bits = 0n;
  for (const b of random) bits = (bits << 8n) | BigInt(b);
  let tail = '';
  for (let i = 0; i < 16; i++) {
    tail = CROCKFORD[Number(bits & 31n)] + tail;
    bits >>= 5n;
  }
  return out + tail;
}

/** "123" (or a safe JSON integer) -> BigInt, or null if it isn't one. */
function parseNumber(value) {
  if (typeof value === 'string' && /^\d+$/.test(value)) return BigInt(value);
  if (typeof value === 'number' && Number.isSafeInteger(value) && value >= 0) return BigInt(value);
  return null;
}

/** Check a wire value: null, string, number, boolean, {"$int"}, {"$bytes"}. */
function checkValue(value) {
  if (value === null || ['string', 'number', 'boolean'].includes(typeof value)) {
    if (typeof value === 'number' && !Number.isFinite(value)) return 'numbers must be finite';
    return null;
  }
  if (typeof value === 'object' && !Array.isArray(value)) {
    const keys = Object.keys(value);
    if (keys.length === 1 && keys[0] === '$int' && typeof value.$int === 'string'
        && /^-?\d+$/.test(value.$int)) return null;
    if (keys.length === 1 && keys[0] === '$bytes' && typeof value.$bytes === 'string'
        && /^[A-Za-z0-9+/]*={0,2}$/.test(value.$bytes) && value.$bytes.length % 4 === 0) return null;
  }
  return 'a value must be null, a string, a number, a boolean, {"$int"} or {"$bytes"}';
}

/** Version a is newer than b: higher hlc, or the same hlc and a later node. */
function newer(a, b) {
  if (a.hlc !== b.hlc) return a.hlc > b.hlc;
  return a.node > b.node;
}

const key = (table, pk) => `${table}\u001f${pk}`;

export class SyncStore {
  /**
   * @param {string} path   SQLite file (':memory:' for tests)
   * @param {object} schema {"tables": {name: {key, columns: [...], parents: {col: table}}}},
   *                        as written by QiSyncReplica::schema().
   */
  constructor(path, schema) {
    if (!schema || typeof schema.tables !== 'object')
      throw new Error('a schema with "tables" is required (see QiSyncReplica::schema())');
    this.schema = schema.tables;
    this.db = new DatabaseSync(path);
    this.db.exec(`
      PRAGMA journal_mode = WAL;
      CREATE TABLE IF NOT EXISTS sync_meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
      CREATE TABLE IF NOT EXISTS sync_fields (
        tbl TEXT NOT NULL, pk TEXT NOT NULL, col TEXT NOT NULL,
        hlc INTEGER NOT NULL, node TEXT NOT NULL, seq INTEGER NOT NULL,
        base_hlc INTEGER, base_node TEXT,
        value TEXT NOT NULL,                       -- the wire value, as JSON text
        PRIMARY KEY (tbl, pk, col)) WITHOUT ROWID;
      CREATE INDEX IF NOT EXISTS sync_fields_seq ON sync_fields (seq);
    `);
    this.q = {
      meta: this.db.prepare('SELECT value FROM sync_meta WHERE key = ?'),
      setMeta: this.db.prepare(
        'INSERT INTO sync_meta (key, value) VALUES (?, ?) ON CONFLICT (key) DO UPDATE SET value = excluded.value'),
      record: this.db.prepare(
        'SELECT col, hlc, node, base_hlc, base_node, value FROM sync_fields WHERE tbl = ? AND pk = ?'),
      deleteRecord: this.db.prepare('DELETE FROM sync_fields WHERE tbl = ? AND pk = ?'),
      upsert: this.db.prepare(`
        INSERT INTO sync_fields (tbl, pk, col, hlc, node, seq, base_hlc, base_node, value)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT (tbl, pk, col) DO UPDATE SET hlc = excluded.hlc, node = excluded.node,
          seq = excluded.seq, base_hlc = excluded.base_hlc, base_node = excluded.base_node,
          value = excluded.value`),
      since: this.db.prepare(
        'SELECT tbl, pk, seq FROM sync_fields WHERE seq > ? AND node <> ? ORDER BY seq LIMIT ?'),
      anyAfter: this.db.prepare('SELECT 1 FROM sync_fields WHERE seq > ? AND node <> ? LIMIT 1'),
    };
    for (const s of [this.q.record, this.q.since]) s.setReadBigInts(true);
    if (!this.getMeta('node')) this.setMeta('node', ulid());
    if (!this.getMeta('hlc')) this.setMeta('hlc', '0');
    if (!this.getMeta('seq')) this.setMeta('seq', '0');
    this.nodeId = this.getMeta('node');
  }

  getMeta(k) { return this.q.meta.get(k)?.value; }
  setMeta(k, v) { this.q.setMeta.run(k, String(v)); }
  clock() { return BigInt(this.getMeta('hlc')); }
  lastSeq() { return BigInt(this.getMeta('seq')); }

  /** A new stamp from this server: max(last + 1, now << 16). */
  stamp(atLeast) {
    const base = atLeast > this.clock() ? atLeast : this.clock();
    const now = BigInt(Date.now()) << 16n;
    return base + 1n > now ? base + 1n : now;
  }

  loadRecord(table, pk) {
    const fields = new Map();
    for (const r of this.q.record.all(table, pk)) {
      fields.set(r.col, {
        hlc: r.hlc, node: r.node,
        baseHlc: r.base_hlc, baseNode: r.base_node,
        value: JSON.parse(r.value),
      });
    }
    return fields;
  }

  // --- push ------------------------------------------------------------------

  decodeChanges(list, defaultNode) {
    if (!Array.isArray(list)) throw new SyncError(400, 'bad_request', 'a push needs a "changes" array');
    return list.map((c, i) => {
      const where = `change ${i}`;
      if (!c || typeof c !== 'object') throw new SyncError(400, 'bad_request', `${where} is not an object`);
      for (const k of ['table', 'pk', 'col'])
        if (typeof c[k] !== 'string' || !c[k])
          throw new SyncError(400, 'bad_request', `${where} needs a non-empty "${k}" string`);
      const hlc = parseNumber(c.hlc);
      if (hlc === null) throw new SyncError(400, 'bad_request', `${where} needs "hlc" as a decimal string`);
      const node = typeof c.node === 'string' && c.node ? c.node : defaultNode;
      if (!('value' in c)) throw new SyncError(400, 'bad_request', `${where} needs a "value"`);
      const bad = checkValue(c.value);
      if (bad) throw new SyncError(400, 'bad_request', `${where}: ${bad}`);
      let baseHlc = null, baseNode = null;
      if (c.base !== undefined && c.base !== null) {
        baseHlc = parseNumber(c.base?.hlc);
        if (baseHlc === null || typeof c.base?.node !== 'string')
          throw new SyncError(400, 'bad_request', `${where}: "base" needs "hlc" and "node"`);
        baseNode = c.base.node;
      }
      const table = this.schema[c.table];
      if (!table) throw new SyncError(422, 'unknown_table', `${c.table} is not synced`);
      if (c.col !== DELETED && !table.columns.includes(c.col))
        throw new SyncError(422, 'unknown_column', `${c.table}.${c.col} is not synced`);
      return { table: c.table, pk: c.pk, col: c.col, hlc, node, value: c.value, baseHlc, baseNode };
    });
  }

  /** Merge a push. All or nothing. Returns {accepted, ignored}. */
  push(request) {
    if (request?.protocol !== PROTOCOL)
      throw new SyncError(409, 'protocol_mismatch', `this server speaks sync protocol ${PROTOCOL}`);
    if (typeof request.node !== 'string' || !request.node)
      throw new SyncError(400, 'bad_request', 'a push needs "node"');
    const changes = this.decodeChanges(request.changes, request.node);

    this.db.exec('BEGIN IMMEDIATE');
    try {
      const result = this.apply(changes);
      this.db.exec('COMMIT');
      return result;
    } catch (e) {
      this.db.exec('ROLLBACK');
      throw e;
    }
  }

  apply(changes) {
    let seq = this.lastSeq();
    let hlc = this.clock();
    let accepted = 0, ignored = 0;

    const order = [];
    const byRecord = new Map();
    for (const c of changes) {
      const k = key(c.table, c.pk);
      if (!byRecord.has(k)) { byRecord.set(k, []); order.push(c); }
      byRecord.get(k).push(c);
      if (c.hlc > hlc) hlc = c.hlc;
    }

    const touched = [];
    for (const first of order) {
      const incoming = byRecord.get(key(first.table, first.pk));
      const local = this.loadRecord(first.table, first.pk);

      if (local.has(DELETED)) { ignored += incoming.length; continue; }   // deletes are final

      let del = null;
      for (const c of incoming)
        if (c.col === DELETED && (!del || newer(c, del))) del = c;
      if (del) {
        seq += 1n;
        this.q.deleteRecord.run(first.table, first.pk);
        this.q.upsert.run(first.table, first.pk, DELETED, del.hlc, del.node, seq, null, null, 'true');
        accepted += 1;
        ignored += incoming.length - 1;
        continue;
      }

      const newest = new Map();
      for (const c of incoming) {
        const n = newest.get(c.col);
        if (!n || newer(c, n)) newest.set(c.col, c);
      }
      ignored += incoming.length - newest.size;

      const winners = [];
      for (const c of newest.values()) {
        const l = local.get(c.col);
        if (l && l.hlc === c.hlc && l.node === c.node) { ignored += 1; continue; }   // known
        if (!l || newer(c, l)) winners.push(c); else ignored += 1;
      }
      if (!winners.length) continue;
      seq += 1n;                                       // one sequence number per record
      for (const c of winners)
        this.q.upsert.run(c.table, c.pk, c.col, c.hlc, c.node, seq, c.baseHlc, c.baseNode,
                          JSON.stringify(c.value));
      accepted += winners.length;
      touched.push(first);
    }

    // A record whose parent is deleted is deleted too; one whose parent never
    // existed can't be stored.
    for (const r of touched) {
      const parents = this.schema[r.table].parents ?? {};
      const fields = this.loadRecord(r.table, r.pk);
      if (fields.has(DELETED)) continue;
      for (const [col, parentTable] of Object.entries(parents)) {
        const ref = fields.get(col)?.value;
        if (ref === null || ref === undefined) continue;
        const parent = this.loadRecord(parentTable, String(ref));
        if (parent.has(DELETED)) {
          hlc = this.stamp(hlc);
          seq += 1n;
          this.q.deleteRecord.run(r.table, r.pk);
          this.q.upsert.run(r.table, r.pk, DELETED, hlc, this.nodeId, seq, null, null, 'true');
          break;
        }
        if (parent.size === 0)
          throw new SyncError(422, 'invalid_data',
            `${r.table} ${r.pk} points at ${parentTable} ${ref}, which doesn't exist`);
      }
    }

    this.setMeta('seq', seq);
    this.setMeta('hlc', hlc);
    return { accepted, ignored };
  }

  // --- pull ------------------------------------------------------------------

  /** Changes since `since` from nodes other than `node`. */
  pull(sinceText, node, limitText, defaultLimit = 1000, maxLimit = 10000) {
    const since = sinceText === undefined || sinceText === '' ? 0n : parseNumber(sinceText);
    if (since === null) throw new SyncError(400, 'bad_request', '"since" must be a decimal number');
    if (!node) throw new SyncError(400, 'bad_request', 'a pull needs "node"');
    let limit = defaultLimit;
    if (limitText !== undefined && limitText !== '') {
      limit = Number(limitText);
      if (!Number.isInteger(limit) || limit < 1)
        throw new SyncError(400, 'bad_request', '"limit" must be a positive number');
      limit = Math.min(limit, maxLimit);
    }

    const rows = this.q.since.all(since, node, limit);
    let last = since;
    const records = [];
    const listed = new Set();
    for (const r of rows) {
      if (r.seq > last) last = r.seq;
      const k = key(r.tbl, r.pk);
      if (!listed.has(k)) { listed.add(k); records.push([r.tbl, r.pk]); }
    }
    let more = false;
    if (rows.length === limit) more = !!this.q.anyAfter.get(last, node);
    if (!more && this.lastSeq() > last) last = this.lastSeq();

    // Each record whole, after the records it points at.
    const out = [];
    const emitted = new Set();
    const emit = (table, pk) => {
      const k = key(table, pk);
      if (emitted.has(k)) return;
      emitted.add(k);
      const t = this.schema[table];
      if (!t) return;
      const fields = this.loadRecord(table, pk);
      const del = fields.get(DELETED);
      if (del) { out.push(this.change(table, pk, DELETED, del)); return; }
      for (const [col, parentTable] of Object.entries(t.parents ?? {})) {
        const ref = fields.get(col)?.value;
        if (ref !== null && ref !== undefined && this.schema[parentTable]) emit(parentTable, String(ref));
      }
      for (const col of t.columns) {
        const f = fields.get(col);
        if (f) out.push(this.change(table, pk, col, f));
      }
    };
    for (const [table, pk] of records) emit(table, pk);

    return { protocol: PROTOCOL, changes: out, cursor: String(last), more, hlc: String(this.clock()) };
  }

  change(table, pk, col, f) {
    return {
      table, pk, col, hlc: String(f.hlc), node: f.node,
      value: col === DELETED ? true : f.value,
      base: f.baseHlc !== null && f.baseHlc !== undefined && f.baseNode
        ? { hlc: String(f.baseHlc), node: f.baseNode } : null,
    };
  }
}

