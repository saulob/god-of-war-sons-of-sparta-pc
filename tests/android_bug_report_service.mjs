// The service side of tests/android_bug_report_service.sh: the Worker's local server and the developer in the admin.
//   node android_bug_report_service.mjs <WSL distribution, or - on Linux itself> <repository as that Linux sees it>
// Says "SERVICE <address>", then answers each line it is given; it ends with its input. Loopback only.
import readline from 'node:readline';

import { startLocalServer } from '../server/lobby/local/server.js';
import { kinds, stopAll } from './crossplay/machines.mjs';

const [distro, repo] = process.argv.slice(2);
const token = 'local-test-dashboard-token-01234567';
let failures = 0;
function report(name, ok) {
  if (!ok) ++failures;
  console.log(`  [${ok ? 'ok' : 'fail'}]${ok ? '  ' : ''} ${name}`);
}

const limit = setTimeout(() => {
  console.log('  [fail] the local report service did not finish in 80 s');
  process.exit(1);
}, 80000);
const server = await startLocalServer({ dashboardToken: token });
let port = server.port, linux = null;
if (distro !== '-') {
  linux = new kinds.linux({ distro, repo }, server);
  await linux.open();
  port = new URL(linux.lobby).port;
}

const admin = `http://127.0.0.1:${server.port}/admin/api/incidents`;
const ask = (path, options = {}) => fetch(`${admin}${path}`, {
  ...options, signal: AbortSignal.timeout(10000), headers: { authorization: `Bearer ${token}`, 'content-type': 'application/json' } });
let ticket = '';

async function filed() {
  const listed = (await (await ask('')).json()).incidents;
  const one = listed[0] ?? {};
  report('the admin lists one Android freeze', listed.length === 1 && one.log_file === 'sos_android_014.log'
    && one.operating_system === 'Android 13 (API 33)' && one.session_outcome === 'frozen' && one.last_startup_stage === 'game running'
    && one.crash_detected === 'no' && one.dump_status === 'none');
  if (!one.ticket) return;
  ticket = one.ticket;
  const detail = await (await ask(`/${ticket}`)).json();
  const log = await ask(`/${ticket}/log`);
  report('the admin opens it and downloads its log by name', /no new frame for 37\.3 s/.test(detail.session_outcome_detail)
    && log.headers.get('content-disposition') === `attachment; filename="${ticket}-sos_android_014.log"` && await log.text() === detail.log_text);
  const change = { status: 'awaiting_player_test', player_message: 'Please test the next version.', fixed_version: '' };
  report('the developer asks for a test', (await ask(`/${ticket}/status`, { method: 'POST', body: JSON.stringify(change) })).ok);
}

async function answered() {
  report('the admin sees the answer', ticket !== '' && (await (await ask(`/${ticket}`)).json()).player_feedback === 'not_fixed');
}

console.log(`SERVICE ws://127.0.0.1:${port}/ws`);
try {
  for await (const line of readline.createInterface({ input: process.stdin })) {
    const step = { filed, answered }[line.trim()];
    if (!step) throw new Error(`unknown step '${line}'`);
    await step();
    console.log(`SERVICE ${line.trim()}`);
  }
} catch (error) {
  report(`the local report service: ${error.message}`, false);
}
clearTimeout(limit);
if (linux) {
  const ended = new Promise((resolve) => { linux.tunnel.removeAllListeners('exit').once('exit', resolve); });
  linux.tunnel.stdin.end();
  await Promise.race([ended, new Promise((resolve) => { setTimeout(resolve, 3000); })]);
  stopAll();
}
process.exit(failures ? 1 : 0);
