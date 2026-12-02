import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

import { sqliteStore } from '../local/sqlite.js';
import { dumpBytes, report } from './harness.js';
import { registerWorkerModules } from './legacy_worker_loader.js';

registerWorkerModules();
const current = await import('../src/worker.js');
const repo = fileURLToPath(new URL('../../../', import.meta.url));
const token = 'legacy-dashboard-test-token-123';
const origin = 'https://sons-of-sparta-bug-report.saulobenigno.workers.dev';
const versions = ['v0.1.0', 'v0.1.1', 'v0.1.2'];

const released = (tag, file) => execFileSync('git', ['show', `${tag}:${file}`], { cwd: repo, encoding: 'utf8' });

function releaseRequests(tag) {
  const packageSource = released(tag, 'launcher/bug_report.cpp');
  const link = released(tag, 'launcher/bug_report_link.cpp');
  const reportLink = released(tag, 'src/net/report_link.cpp');
  const [, address] = link.match(/kDefaultBugReportUrl\[\] = "([^"]+)"/);
  assert.match(reportLink, /url \+ "\?client=" \+ client_id/);
  assert.match(reportLink, /envelope\.set\("op", op\);\s+envelope\.set\("seq", int64_t\(\+\+seq_\)\)/);
  assert.match(reportLink, /\["re"\]\.as_int\(-1\) != int64_t\(seq_\)/);
  assert.match(packageSource, /body\.set\(field\.key, field\.value\)/);
  assert.match(packageSource, /body\.set\("dump_file", package\.crash_dump->name\)/);
  assert.match(packageSource, /body\.set\("dump_bytes", int64_t\(package\.crash_dump->bytes\)\)/);
  const [, fieldTable] = packageSource.match(/constexpr FieldName kFieldNames\[\] = \{([\s\S]+?)\n\};/);
  const keys = new Map([...packageSource.matchAll(/constexpr char (k\w+Key)\[\] = "([^"]+)"/g)].map((m) => [m[1], m[2]]));
  const fields = [...fieldTable.matchAll(/\{("[^"]+"|k\w+Key),/g)].map((m) => keys.get(m[1]) ?? JSON.parse(m[1]));
  const operations = new Set([...link.matchAll(/\.call\("(incident\.[a-z_]+)"/g)].map((m) => m[1]));
  const [, bytes] = link.match(/kDumpFrameHeader\[\] = \{([^}]+)\}/);
  const dumpHeader = Uint8Array.from(bytes.split(',').map((byte) => Number(byte.trim())));
  const [, chunkKiB] = released(tag, 'launcher/bug_report.h').match(/kDumpChunkBytes = (\d+) \* 1024/);
  assert.deepEqual([...dumpHeader], [0x44, 0x49, 1, 1]);
  assert.match(link, /claim\.set\("ticket", ticket\);\s+claim\.set\("receipt", receipt\)/);
  assert.match(link, /body\.set\("reports", std::move\(list\)\)/);
  assert.match(link, /body\.set\("revision", report\.status_updated_at\)/);
  assert.match(link, /body\.set\("result", std::string\(result\)\)/);
  assert.match(link, /body\.set\("launcher_version", facts\.launcher_version\)/);
  assert.match(link, /body\.set\("game_build", facts\.game_build\)/);

  const raw = (operation, seq, body) => {
    const op = 'incident.' + operation;
    assert.ok(operations.has(op), `${tag} emitted ${op}`);
    return JSON.stringify({ op, seq, ...body });
  };
  const sample = report({ launcher_version: tag.slice(1), dump_available: 'yes', dump_included: 'yes' });
  const body = Object.fromEntries(fields.map((field) => {
    assert.ok(Object.hasOwn(sample, field), `${tag} report field ${field}`);
    return [field, sample[field]];
  }));
  return {
    raw, body, dumpHeader, chunkBytes: Number(chunkKiB) * 1024,
    url: address.replace('wss://', 'https://') + '?client=' + '2'.repeat(32),
  };
}

class Socket {
  messages = [];
  bufferedAmount = 0;

  serializeAttachment(value) { this.value = structuredClone(value); }
  deserializeAttachment() { return structuredClone(this.value); }
  send(message) { this.messages.push(JSON.parse(message)); }
  close() {}
}

globalThis.WebSocketPair = class {
  0 = new Socket();
  1 = new Socket();
};
globalThis.WebSocketRequestResponsePair = class {
  constructor(request, response) { Object.assign(this, { request, response }); }
};
const NativeResponse = globalThis.Response;
globalThis.Response = class extends NativeResponse {
  constructor(body, init) {
    super(body, init?.status === 101 ? {} : init);
    if (init?.status === 101) {
      Object.defineProperty(this, 'status', { value: init.status });
      this.webSocket = init.webSocket;
    }
  }
};

function bind(module, sql) {
  const sockets = [];
  const ctx = {
    storage: { sql: { exec(query, ...args) {
      if (/^\s*(SELECT|PRAGMA)\b/i.test(query)) return { toArray: () => sql.all(query, ...args) };
      sql.run(query, ...args.map((arg) => arg instanceof ArrayBuffer ? new Uint8Array(arg) : arg));
      return { toArray: () => [] };
    } }, transactionSync: sql.transaction },
    blockConcurrencyWhile: (work) => work(),
    setWebSocketAutoResponse: (pair) => { assert.deepEqual([pair.request, pair.response], ['ping', 'pong']); },
    getWebSocketAutoResponseTimestamp: () => null,
    getWebSockets: () => sockets,
    acceptWebSocket: (socket) => sockets.push(socket),
  };
  const env = {
    SOS_DASHBOARD_TOKEN: token,
    REPORTS: { idFromName: (name) => name, get: (id) => {
      assert.equal(id, 'global');
      return { fetch: (input, init) => object.fetch(new Request(input, init)) };
    } },
  };
  const object = new module.ReportObject(ctx, env);
  return {
    request: (url, init) => module.default.fetch(new Request(url, init), env),
    async connect(url) {
      const response = await this.request(url, { headers: { Upgrade: 'websocket', 'CF-Connecting-IP': '192.0.2.1' } });
      assert.equal(response.status, 101);
      const socket = sockets.at(-1);
      return {
        text(raw) {
          object.webSocketMessage(socket, raw);
          const reply = socket.messages.pop();
          assert.equal(reply.re, JSON.parse(raw).seq);
          return reply;
        },
        binary(bytes) { object.webSocketMessage(socket, bytes.buffer); },
      };
    },
  };
}

const auth = { Authorization: `Bearer ${token}` };

for (const tag of versions) {
  test(`${tag} report, receipt, resumed dump, My Reports and feedback reach the updated Worker`, async () => {
    const legacy = await import(`release-worker://${tag}/src/worker.js`);
    const { raw, body, dumpHeader, chunkBytes, url } = releaseRequests(tag);
    assert.equal(url, `${origin}/ws?client=${'2'.repeat(32)}`);
    const sql = sqliteStore();
    try {
      const before = bind(legacy, sql);
      const original = await before.connect(url);
      const bytes = dumpBytes(chunkBytes + 32);
      const frame = (payload) => {
        const packet = new Uint8Array(dumpHeader.length + payload.length);
        packet.set(dumpHeader);
        packet.set(payload, dumpHeader.length);
        return packet;
      };
      const filed = original.text(raw('file', 1, { ...body, dump_file: 'sons_of_sparta_009.dmp', dump_bytes: bytes.length }));
      assert.equal(filed.code, 'ok');
      assert.match(filed.ticket, /^SOS-/);
      assert.match(filed.receipt, /^[a-f0-9]{64}$/);
      assert.equal(filed.dump, 'expected');
      assert.equal(filed.dump_chunk_bytes, chunkBytes);
      const claim = { ticket: filed.ticket, receipt: filed.receipt };
      assert.equal(original.text(raw('dump', 2, claim)).stored, 0);
      original.binary(frame(bytes.subarray(0, chunkBytes)));

      const path = `/admin/api/incidents/${filed.ticket}`;
      const change = await before.request(origin + path + '/status', { method: 'POST', headers: auth,
        body: JSON.stringify({ status: 'awaiting_player_test', player_message: 'Please test again.', fixed_version: '' }) });
      assert.equal(change.status, 200);

      const after = bind(current, sql);
      const resumed = await after.connect(url);
      assert.deepEqual(resumed.text(raw('dump', 1, claim)), { re: 1, code: 'ok', stored: chunkBytes, bytes: bytes.length, complete: false });
      resumed.binary(frame(bytes.subarray(chunkBytes)));
      assert.deepEqual(resumed.text(raw('dump_end', 2, claim)), { re: 2, code: 'ok', stored: bytes.length, bytes: bytes.length, complete: true });

      const myReports = await after.connect(url);
      const list = myReports.text(raw('status', 1, { reports: [claim] }));
      assert.equal(list.code, 'ok');
      const [entry] = list.reports;
      assert.equal(entry.ticket, filed.ticket);
      assert.equal(entry.status, 'awaiting_player_test');
      assert.equal(entry.player_message, 'Please test again.');
      const read = (await after.connect(url)).text(raw('read', 1, claim));
      assert.equal(read.code, 'ok');
      assert.equal(read.report.log_text, body.log_text);
      assert.equal(read.report.launcher_version, tag.slice(1));
      const rejected = (await after.connect(url)).text(raw('read', 1, { ...claim, receipt: '1'.repeat(64) }));
      assert.equal(rejected.code, 'not_found');
      const answered = (await after.connect(url)).text(raw('feedback', 1, { ...claim, revision: entry.status_updated_at,
        result: 'fixed', launcher_version: body.launcher_version, game_build: body.game_build }));
      assert.equal(answered.code, 'ok');
      assert.equal((await after.connect(url)).text(raw('status', 1, { reports: [claim] })).reports[0].test_feedback, 'fixed');

      assert.deepEqual(await (await after.request(origin + '/')).json(), await (await before.request(origin + '/')).json());
      assert.equal((await after.request(origin + '/admin')).status, 200);
      assert.equal((await after.request(origin + '/admin/')).status, 200);
      assert.equal((await after.request(origin + '/admin/app.css')).status, 200);
      assert.equal((await after.request(origin + '/admin/app.js')).status, 200);
      assert.equal((await after.request(origin + path)).status, 401);
      const index = await (await after.request(origin + '/admin/api/incidents', { headers: auth })).json();
      assert.equal(index.incidents[0].ticket, filed.ticket);
      const detail = await (await after.request(origin + path, { headers: auth })).json();
      assert.equal(detail.player_feedback, 'fixed');
      assert.equal(detail.dump_status, 'stored');
      assert.equal(await (await after.request(origin + path + '/log', { headers: auth })).text(), body.log_text);
      assert.deepEqual(new Uint8Array(await (await after.request(origin + path + '/dump', { headers: auth })).arrayBuffer()), bytes);

      const newReport = (await after.connect(url)).text(raw('file', 1, { ...body, dump_included: 'no' }));
      assert.equal(newReport.code, 'ok');
      assert.match(newReport.receipt, /^[a-f0-9]{64}$/);
      const newPath = origin + `/admin/api/incidents/${newReport.ticket}`;
      assert.equal((await after.request(newPath + '/status', { method: 'POST', headers: auth,
        body: JSON.stringify({ status: 'investigating', player_message: 'Reading the log.', fixed_version: '' }) })).status, 200);
      assert.equal((await after.request(newPath, { method: 'DELETE', headers: auth })).status, 200);
      assert.equal((await after.request(newPath, { headers: auth })).status, 404);
    } finally {
      sql.close();
    }
  });
}

test('the released Worker identity, bindings and migration are an exact prefix of the current configuration', () => {
  const config = readFileSync(new URL('../wrangler.toml', import.meta.url), 'utf8').replaceAll('\r', '');
  for (const tag of versions) {
    const prior = released(tag, 'server/bug-report/wrangler.toml');
    const bindings = [...prior.matchAll(/\[\[durable_objects\.bindings\]\]\n[^\[]+/g)].map((m) => m[0].trim());
    const original = [...prior.matchAll(/\[\[migrations\]\]\ntag = "([^"]+)"\nnew_sqlite_classes = \[(.*)\]/g)].map((m) => m.slice(1));
    assert.ok(config.startsWith(prior.slice(0, prior.indexOf('[[durable_objects.bindings]]'))));
    for (const binding of bindings) assert.ok(config.includes(binding));
    const migrations = [...config.matchAll(/\[\[migrations\]\]\ntag = "([^"]+)"\nnew_sqlite_classes = \[(.*)\]/g)].map((m) => m.slice(1));
    assert.deepEqual(migrations, [...original, ['v2', '"SOSLobby"']]);
  }
  assert.match(config, /\[\[ratelimits\]\]\nname = "WS_UPGRADE_LIMITER"\nnamespace_id = "4101"\nsimple = \{ limit = 30, period = 60 \}/);
});
