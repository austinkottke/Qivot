#!/usr/bin/env node
// A Qivot offline-sync server in plain Node (22.13+): node:http + node:sqlite,
// no dependencies. Speaks docs/sync-protocol.md.
//
//   node server.mjs --schema schema.json [--db sync.db] [--port 8080]
//                   [--host 127.0.0.1] [--base /sync] [--token SECRET]
//
// The schema is what QiSyncReplica::schema() (or QiSyncServer) writes: which
// tables and columns are synced, and which columns point at other tables.
// With --token, requests need "Authorization: Bearer SECRET".

import { createServer } from 'node:http';
import { readFileSync } from 'node:fs';
import { timingSafeEqual } from 'node:crypto';
import { parseArgs } from 'node:util';
import { SyncStore, SyncError, PROTOCOL } from './store.mjs';

const MAX_BODY = 64 * 1024 * 1024;

export function createSyncServer({ store, base = '/sync', token = null, log = () => {} }) {
  const basePath = base === '/' ? '' : base.replace(/\/+$/, '');

  const send = (res, status, body) => {
    const text = JSON.stringify(body);
    res.writeHead(status, { 'Content-Type': 'application/json; charset=utf-8',
                            'Content-Length': Buffer.byteLength(text) });
    res.end(text);
  };
  const fail = (res, e) => {
    if (e instanceof SyncError) {
      send(res, e.status, { protocol: PROTOCOL, error: e.code, message: e.message });
      return e.status;
    }
    console.error(e);
    send(res, 500, { protocol: PROTOCOL, error: 'server_error', message: String(e?.message ?? e) });
    return 500;
  };
  const authorized = (req) => {
    if (!token) return true;
    const given = Buffer.from(req.headers.authorization ?? '');
    const wanted = Buffer.from(`Bearer ${token}`);
    return given.length === wanted.length && timingSafeEqual(given, wanted);
  };

  return createServer((req, res) => {
    const url = new URL(req.url, 'http://localhost');
    const route = url.pathname.startsWith(basePath + '/') ? url.pathname.slice(basePath.length) : null;
    const done = (status) => log(`${req.method} ${url.pathname} ${status}`);

    if (route !== '/push' && route !== '/pull') {
      send(res, 404, { protocol: PROTOCOL, error: 'not_found', message: `no ${url.pathname}` });
      return done(404);
    }
    if (!authorized(req)) {
      send(res, 401, { protocol: PROTOCOL, error: 'unauthorized', message: 'not allowed to sync' });
      return done(401);
    }

    if (route === '/pull') {
      if (req.method !== 'GET') {
        send(res, 405, { protocol: PROTOCOL, error: 'bad_request', message: 'pull is a GET' });
        return done(405);
      }
      try {
        const q = url.searchParams;
        const body = store.pull(q.get('since') ?? '', q.get('node') ?? '', q.get('limit') ?? '');
        send(res, 200, body);
        return done(200);
      } catch (e) {
        return done(fail(res, e));
      }
    }

    if (req.method !== 'POST') {
      send(res, 405, { protocol: PROTOCOL, error: 'bad_request', message: 'push is a POST' });
      return done(405);
    }
    const chunks = [];
    let size = 0;
    req.on('data', (chunk) => {
      size += chunk.length;
      if (size > MAX_BODY) {
        send(res, 413, { protocol: PROTOCOL, error: 'bad_request', message: 'request too large' });
        req.destroy();
        return;
      }
      chunks.push(chunk);
    });
    req.on('end', () => {
      if (res.writableEnded) return;
      let request;
      try {
        request = JSON.parse(Buffer.concat(chunks).toString('utf8'));
      } catch (e) {
        send(res, 400, { protocol: PROTOCOL, error: 'bad_request', message: `the body must be JSON: ${e.message}` });
        return done(400);
      }
      try {
        const { accepted, ignored } = store.push(request);
        send(res, 200, { protocol: PROTOCOL, accepted, ignored, hlc: String(store.clock()) });
        done(200);
      } catch (e) {
        done(fail(res, e));
      }
    });
  });
}

// --- command line ------------------------------------------------------------

const isMain = import.meta.url === new URL(`file://${process.argv[1]}`).href;
if (isMain) {
  const { values } = parseArgs({
    options: {
      schema: { type: 'string' },
      db: { type: 'string', default: 'sync.db' },
      port: { type: 'string', default: '8080' },
      host: { type: 'string', default: '127.0.0.1' },
      base: { type: 'string', default: '/sync' },
      token: { type: 'string' },
      quiet: { type: 'boolean', default: false },
    },
  });
  if (!values.schema) {
    console.error('usage: node server.mjs --schema schema.json [--db sync.db] [--port 8080] '
                  + '[--host 127.0.0.1] [--base /sync] [--token SECRET]');
    process.exit(2);
  }
  const store = new SyncStore(values.db, JSON.parse(readFileSync(values.schema, 'utf8')));
  const server = createSyncServer({
    store, base: values.base, token: values.token ?? process.env.QIVOT_SYNC_TOKEN ?? null,
    log: values.quiet ? () => {} : (line) => console.log(line),
  });
  server.listen(Number(values.port), values.host, () => {
    // The first line says where we are, for scripts that start us.
    console.log(`listening on http://${values.host}:${server.address().port}${values.base}`);
  });
}
