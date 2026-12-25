// Reports of the Android app (ANDROID-ODIN2-FREEZE-REPORT-C8F4A7), as APK 0.3.0 sends them and as the current one does.
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { readFileSync } from 'node:fs';
import path from 'node:path';
import test from 'node:test';
import { fileURLToPath } from 'node:url';

import { startLocalServer } from '../local/server.js';
import { INCIDENT, dumpDownloadName, dumpNameOf, logDownloadName, readIncident } from '../src/incidents.js';
import { analyzeSessionOutcome } from '../src/session_outcome.js';
import { claim, dumpBytes, fileReport, isolatedDatabaseDirectory, makeService, report, uploadDump } from './harness.js';
import { registerWorkerModules } from './legacy_worker_loader.js';

registerWorkerModules();
const root = process.env.SOS_SOURCE_ROOT ? new URL(`file:///${process.env.SOS_SOURCE_ROOT}/`) : new URL('../../../', import.meta.url);
const TOKEN = 'local-test-dashboard-token-01234567';
const LOG = 'sos_android_014.log';
const bytesOf = (text) => new TextEncoder().encode(text);

function expandLog(text) {
  return text.split('\n').flatMap((line) => {
    const repeated = /^@@(\d+) (.*)$/.exec(line);
    return repeated ? Array.from({ length: Number(repeated[1]) }, (_, i) => repeated[2].replaceAll('{n}', String(i + 1))) : [line];
  }).join('\n');
}
const session = expandLog(readFileSync(new URL('tests/fixtures/android_freeze_session.txt', root), 'utf8'));

function lastBytes(text, most) {
  const bytes = bytesOf(text);
  let start = Math.max(0, bytes.length - most);
  while (start < bytes.length && (bytes[start] & 0xc0) === 0x80) start += 1;
  const tail = new TextDecoder().decode(bytes.subarray(start));
  return start ? tail.slice(tail.indexOf('\n') + 1) : tail;
}

// BuildBugReportPackage of 0.3.0: the session's facts, then the end of the log.
function clipped030(log) {
  const facts = log.split('\n').slice(0, 200).filter((line) => /\[session\]|\[device\]|native library|guest CPU|GPU: |Swapchain: |VideoOut/.test(line));
  const prefix = `== session facts from the start of the log ==\n${facts.join('\n')}\n== end of the log ==\n`;
  return prefix + lastBytes(log, INCIDENT.logBytes - bytesOf(prefix).length);
}

const apk030 = (overrides = {}) => report({
  description: 'It freezes after the first fights in the tutorial.',
  launcher_version: '0.3.0',
  operating_system: 'Android 13 (API 33)',
  log_file: LOG,
  log_clipped: 'yes',
  log_text: clipped030(session),
  crash_detected: 'no',
  crash_kind: 'none',
  last_startup_stage: 'guest code',
  ...overrides,
});

function talk(url) {
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url);
    let seq = 0;
    socket.addEventListener('error', () => reject(new Error('WebSocket open failed')), { once: true });
    socket.addEventListener('open', () => resolve({
      close: () => socket.close(),
      call: (op, body = {}) => new Promise((answer, fail) => {
        const timer = setTimeout(() => fail(new Error(`${op} was not answered`)), 5000);
        socket.addEventListener('message', (event) => { clearTimeout(timer); answer(JSON.parse(event.data)); }, { once: true });
        socket.send(JSON.stringify({ op, seq: ++seq, ...body }));
      }),
    }), { once: true });
  });
}

test('the fixture has the size and the structure of the received log', () => {
  const size = bytesOf(session).length;
  assert.ok(size > 270_000 && size < 300_000, `${size} bytes`);
  assert.match(session, /^[0-9:.]{12} \[session\] game session sos_android_014\.log/);
  assert.ok(size - bytesOf(session.slice(0, session.indexOf('Frame stall: no guest flip'))).length > 40 * 1024);
});

test('the Worker released with v0.3.0 refuses the log name of the app, and the current one stores that report', async () => {
  const released = await import('release-worker://v0.3.0/src/incidents.js');
  assert.deepEqual(released.readIncident(apk030()), { code: 'bad_request', detail: 'log_file' });
  assert.ok(released.readIncident(apk030({ log_file: 'sons_of_sparta_014.log' })).incident, 'only its name was refused');
  assert.equal(readIncident(apk030()).incident?.log_file, LOG);
});

test('APK 0.3.0 sends the fields this Worker reads, and no other', () => {
  const source = execFileSync('git', ['show', 'v0.3.0:launcher/bug_report.cpp'], { cwd: fileURLToPath(root), encoding: 'utf8' });
  const [, table] = source.match(/constexpr FieldName kFieldNames\[\] = \{([\s\S]+?)\n\};/);
  const keys = new Map([...source.matchAll(/constexpr char (k\w+Key)\[\] = "([^"]+)"/g)].map((m) => [m[1], m[2]]));
  const fields = [...table.matchAll(/\{("[^"]+"|k\w+Key),/g)].map((m) => keys.get(m[1]) ?? JSON.parse(m[1]));
  assert.deepEqual(Object.keys(apk030()).sort(), fields.sort());
});

test('the log names of the desktop and of the Android app, and nothing else', () => {
  for (const name of [LOG, 'sos_android_001.log', 'sos_android_999.log', 'sos_android_1000.log', 'sos_android_1234567890.log',
    'sons_of_sparta_001.log', 'sons_of_sparta_999.log', 'sons_of_sparta_1000.log', 'sons_of_sparta_1234567890.log']) {
    assert.equal(readIncident(report({ log_file: name })).incident?.log_file, name, name);
  }
  for (const name of ['', '014', 'sos_android_.log', 'sos_android_1.log', 'sos_android_14.log', 'sos_android_12345678901.log', 'sos_android_01a.log',
    'sos_android_-14.log', 'sos_android_014', 'sos_android_014.txt', 'sos_android_014.dmp', 'sos_android_014.log.exe', 'sos_android_014.log.log',
    'SOS_ANDROID_014.log', 'sos_android_014.LOG', 'sos_androids_014.log', 'xsos_android_014.log', 'android_014.log', 'sos_ios_014.log',
    'sos_android_sons_of_sparta_014.log', 'sons_of_sparta_sos_android_014.log', 'logcat.log', '../sos_android_014.log', '..\\sos_android_014.log',
    '/data/data/app/files/logs/sos_android_014.log', 'C:\\logs\\sos_android_014.log', 'logs/sos_android_014.log', 'sos_android_/014.log',
    'sos_android_014.log/', 'sos_android_%30%31.log', 'sos_android_014.log\n', '\nsos_android_014.log', 'sos_android_014.log\0', 'sos_android_014\u0000.log',
    'sos_android_014.log\r\n', 'sos_android_014.log\u2028', 'sos_android_\u0660\u0661\u0664.log', 'sos_android_\uff10\uff11\uff14.log', ' sos_android_014.log',
    'sos_android_014.log ', 'sos_android_014.log;x', 'sos_android_014.log" onload="x', `sos_android_${'1'.repeat(40)}.log`]) {
    assert.equal(readIncident(report({ log_file: name })).code, 'bad_request', JSON.stringify(name));
  }
  assert.deepEqual(readIncident(report({ log_file: `sos_android_${'1'.repeat(200)}.log` })), { code: 'too_large', detail: 'log_file' });
  assert.equal(readIncident(report({ log_file: 14 })).code, 'bad_request');
  assert.equal(readIncident(report({ log_file: [LOG] })).code, 'bad_request');
});

test('a desktop log still brings its minidump, and an Android log never has one', () => {
  const service = makeService();
  const bytes = dumpBytes(4096);
  const client = service.connect();
  const desktop = fileReport(client, { dump_available: 'yes', dump_included: 'yes', dump_file: 'sons_of_sparta_009.dmp', dump_bytes: bytes.length });
  assert.equal(desktop.code, 'ok');
  assert.equal(uploadDump(client, desktop, bytes).complete, true);
  assert.equal(service.service.forAdmin(desktop.ticket).dump_file, 'sons_of_sparta_009.dmp');
  for (const name of ['sos_android_014.dmp', 'sons_of_sparta_014.dmp', 'sos_android_014.log', '.dmp', '']) {
    assert.deepEqual(readIncident(apk030({ dump_file: name, dump_bytes: bytes.length })), { code: 'bad_request', detail: 'dump_file' }, name);
  }
  assert.equal(readIncident(report({ dump_file: 'sos_android_009.dmp', dump_bytes: bytes.length })).detail, 'dump_file');

  const filed = fileReport(client, apk030());
  assert.equal(filed.code, 'ok');
  assert.notEqual(filed.dump, 'expected');
  assert.notEqual(uploadDump(client, filed, bytes)?.complete, true);
  assert.equal(service.service.forAdmin(filed.ticket).dump_status, 'none');
  assert.equal(service.service.dumpContent(filed.ticket), null);
});

test('download names come from the two validated names only', () => {
  const ticket = 'SOS-ABC234';
  assert.equal(logDownloadName({ ticket, log_file: LOG }), `${ticket}-${LOG}`);
  assert.equal(logDownloadName({ ticket, log_file: 'sons_of_sparta_009.log' }), `${ticket}-sons_of_sparta_009.log`);
  assert.equal(logDownloadName({ ticket, log_file: '"; x=../../sos_android_014.log' }), `${ticket}.log`);
  assert.equal(dumpNameOf('sons_of_sparta_009.log'), 'sons_of_sparta_009.dmp');
  assert.equal(dumpNameOf(LOG), '');
  assert.equal(dumpDownloadName({ ticket, log_file: 'sons_of_sparta_009.log' }), `${ticket}-sons_of_sparta_009.dmp`);
  assert.equal(dumpDownloadName({ ticket, log_file: LOG }), `${ticket}.dmp`);
});

test('the large log of APK 0.3.0 crosses a real WebSocket, is read back, answered, listed and downloaded', async () => {
  const { directory, close } = await isolatedDatabaseDirectory();
  const files = { dbFile: path.join(directory, 'reports.db'), lobbyDbFile: path.join(directory, 'lobby.db') };
  const seen = [];
  const headers = { Authorization: `Bearer ${TOKEN}` };
  const sent = apk030();
  let filed;
  try {
    let server = await startLocalServer({ port: 0, dashboardToken: TOKEN, log: (line) => seen.push(line), ...files });
    let app = await talk(`${server.baseUrl}/ws?client=${'e'.repeat(32)}`);
    try {
      filed = await app.call('incident.file', sent);
      assert.equal(filed.code, 'ok', filed.detail);
      assert.match(filed.ticket, /^SOS-[A-HJ-NP-Z2-9]{6}$/);
      assert.match(filed.receipt, /^[0-9a-f]{64}$/);
    } finally {
      app.close();
      await server.close();
    }

    server = await startLocalServer({ port: 0, dashboardToken: TOKEN, log: (line) => seen.push(line), ...files });
    const api = `http://127.0.0.1:${server.port}/admin/api/incidents`;
    app = await talk(`${server.baseUrl}/ws?client=${'e'.repeat(32)}`);
    try {
      assert.equal((await app.call('incident.status', { reports: [claim(filed)] })).reports[0].status, 'new');
      assert.deepEqual((await app.call('incident.status', { reports: [{ ...claim(filed), receipt: '0'.repeat(64) }] })).reports, []);
      const { report: stored } = await app.call('incident.read', claim(filed));
      for (const field of Object.keys(sent)) assert.equal(stored[field], sent[field], field);

      const ask = await fetch(`${api}/${filed.ticket}/status`, { method: 'POST', headers,
        body: JSON.stringify({ status: 'awaiting_player_test', player_message: 'Please test 0.3.1.', fixed_version: '' }) });
      assert.equal(ask.status, 200);
      const [entry] = (await app.call('incident.status', { reports: [claim(filed)] })).reports;
      assert.equal(entry.player_message, 'Please test 0.3.1.');
      const answer = await app.call('incident.feedback', { ...claim(filed), revision: entry.status_updated_at, result: 'not_fixed',
        launcher_version: '0.3.0', game_build: 'CUSA57767 1.01' });
      assert.equal(answer.code, 'ok');

      assert.equal((await fetch(api)).status, 401);
      const [listed] = (await (await fetch(api, { headers })).json()).incidents;
      assert.equal(listed.ticket, filed.ticket);
      assert.equal(listed.log_file, LOG);
      assert.equal(listed.operating_system, 'Android 13 (API 33)');
      assert.equal(listed.session_outcome, 'frozen');
      assert.equal(listed.dump_status, 'none');
      assert.equal(listed.player_feedback, 'not_fixed');
      const detail = await (await fetch(`${api}/${filed.ticket}`, { headers })).json();
      assert.match(detail.session_outcome_detail, /^no new frame for 37\.3 s; left with Exit Game; the shutdown did not finish/);
      assert.equal(detail.log_text, sent.log_text);
      const log = await fetch(`${api}/${filed.ticket}/log`, { headers });
      assert.equal(log.headers.get('content-disposition'), `attachment; filename="${filed.ticket}-${LOG}"`);
      assert.equal(await log.text(), sent.log_text);
      assert.equal((await fetch(`${api}/${filed.ticket}/dump`, { headers })).status, 404);
    } finally {
      app.close();
      await server.close();
    }
  } finally {
    await close();
  }
  const lines = seen.join('\n');
  assert.equal(lines.includes('Frame stall'), false);
  assert.equal(lines.includes(filed.receipt), false);
});

test('a log of exactly the limit is stored, one byte more is refused, and characters are never cut', () => {
  const service = makeService();
  const letters = '\u00e9\u20ac\u{1F3AE}';
  const exact = `${'x'.repeat(INCIDENT.logBytes % 9)}${letters.repeat(Math.floor(INCIDENT.logBytes / 9))}`;
  assert.equal(bytesOf(exact).length, INCIDENT.logBytes);
  assert.equal(readIncident(apk030({ log_text: exact })).incident?.log_text, exact);
  assert.equal(readIncident(apk030({ log_text: `x${exact}` })).code, 'too_large');
  assert.equal(readIncident(apk030({ log_text: exact.slice(0, -1) })).code, 'bad_request');
  const filed = fileReport(service.connect(), apk030({ log_text: exact }));
  assert.equal(service.service.forAdmin(filed.ticket).log_text, exact);
});

test('the end of an Android session, as the admin sees it', () => {
  const end = (result, body = '') => analyzeSessionOutcome(`09:00:00.100 [session] game session ${LOG}, build x
09:00:00.160 [native] Runtime: first present
${body}09:05:03.954 [outcome] failed: yes
09:05:03.954 [outcome] result: ${result}
`);
  assert.equal(analyzeSessionOutcome(session).key, 'frozen');
  assert.equal(analyzeSessionOutcome(clipped030(session)).key, 'frozen', 'the clipped log keeps what tells a freeze');
  assert.equal(end('left with Exit Game while the game was not responding').key, 'frozen');
  assert.equal(end('left with Exit Game, but the shutdown did not finish').key, 'exit_incomplete');
  assert.equal(end('ended by SIGKILL').key, 'killed');
  assert.equal(end('ended by the system for low memory').key, 'memory_failure');
  assert.equal(end('native crash (SIGSEGV)').key, 'crash');
  assert.equal(end('Java crash').key, 'crash');
  assert.equal(end('ended normally').key, 'normal_exit');
  const outcomes = new Set(['frozen', 'exit_incomplete', 'killed', 'memory_failure', 'crash', 'normal_exit']);
  const page = readFileSync(new URL('../src/admin_page.js', import.meta.url), 'utf8');
  const [, table] = page.match(/OUTCOME_SHORT = \{([\s\S]+?)\}/);
  for (const key of outcomes) assert.match(table, new RegExp(`\\b${key}: '`), `the admin page names ${key}`);
});
