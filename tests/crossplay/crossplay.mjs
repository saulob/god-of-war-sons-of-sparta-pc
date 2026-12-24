// Crossplay between the real online runtimes of Windows, Linux (WSL) and Android ARM64, as simultaneous processes on the lobby
// server of server/lobby run locally. No game, launcher, window, audio device or production service is used.
//   node crossplay.mjs CONFIG.json     prints CROSSPLAY|area|case|PASS, FAIL or BLOCKED|detail
import fs from 'node:fs';
import { monitorEventLoopDelay } from 'node:perf_hooks';

import { startLocalServer } from '../../server/lobby/local/server.js';
import { addressTowards, Bridge, kinds, Peer, stopAll } from './machines.mjs';

const config = JSON.parse(fs.readFileSync(process.argv[2], 'utf8'));
const started = Date.now();
const seconds = config.seconds ?? 240;
const cross = 0x4000, circle = 0x2000;
const results = [];
const only = config.only ?? [];

function report(area, name, state, detail = '') {
  results.push({ area, name, state });
  console.log(`CROSSPLAY|${area}|${name}|${state}|${detail}`);
}

const machines = {}, missing = {};
const delay = monitorEventLoopDelay({ resolution: 10 });
delay.enable();
async function abandon(reason) {
  console.log(`CROSSPLAY|run|crossplay|FAIL|${reason}`);
  await Promise.all(Object.values(machines).map((machine) => machine.close()));
  stopAll();
  process.exit(1);
}
const watchdog = setTimeout(() => abandon(`the run did not finish in ${seconds} s`), seconds * 1000);
process.on('uncaughtException', (error) => abandon(error.stack));

// In memory: a file's synchronous writes would hold up every session for as long as the disk takes.
const server = await startLocalServer({ host: '127.0.0.1', port: 0 });
for (const [name, Kind] of Object.entries(kinds)) {
  const given = config.machines[name];
  if (!given || given.blocked) { missing[name] = given?.blocked ?? 'not selected'; continue; }
  const machine = new Kind(given, server);
  try { await machine.open(); machines[name] = machine; } catch (error) { missing[name] = error.message; }
}

const ini = (machine, name, extra = {}) => Object.entries({
  online_enabled: 1, online_name: name, online_lobby: machine.lobby, online_lobby_visible: 1, online_stun: 'off', online_upnp: 0,
  leaderboards_notice: 1, leaderboard_participation: 1, ...extra,
}).map(([key, value]) => `${key}=${value}\n`).join('');

const check = (ok, what) => { if (!ok) throw new Error(what); };
const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
const row = (sql, ...args) => server.lobbySql.all(sql, ...args)[0];
const friend = (state, code) => state.friends.find((f) => f.player === code);

let serial = 0, port = 17201;
// Two players who are friends, with the network a Windows peer needs.
async function meet(hostKind, guestKind, builds, options = {}) {
  const pair = await open(hostKind, guestKind, builds, options);
  await online(pair);
  return pair;
}

// Starts both; their programs are ended by the caller through pair.close, whatever happens next.
async function open(hostKind, guestKind, builds, options) {
  const tag = `${++serial}`;
  const pair = {};
  for (const [role, kind, build] of [['host', hostKind, builds[0]], ['guest', guestKind, builds[1]]]) {
    const machine = machines[kind], name = `${role === 'host' ? 'Kratos' : 'Deimos'}${tag}`;
    await machine.write(`${role}${tag}`, { 'sons_of_sparta.ini': ini(machine, name, { online_udp_port: port++, ...options.ini?.[role] }) });
    pair[role] = new Peer(machine, `${role}${tag}`, build, config.peerSeconds ?? 110, { exe: options.exe?.[role], env: options.env?.[role] });
    pair[`${role}Name`] = name;
  }
  pair.close = async () => { await pair.bridge?.close(); pair.bridge = null; return Promise.all([pair.host.exit(), pair.guest.exit()]); };
  return pair;
}

async function online(pair) {
  const { host, guest } = pair;
  await Promise.all([host, guest].map(async (peer) => {
    await peer.until('the online runtime starts from the settings file', (s) => s.enabled && s.active, 10);
    await peer.until('the lobby gives a friend code', (s) => s.code !== '' && s.port > 0, 15);
  }));
  const near = host.machine.name === 'windows' ? host : guest, other = near === host ? guest : host;
  if (near.machine.name === 'windows' && other.machine.name !== 'windows') {
    pair.bridge = await Bridge.open(await addressTowards(other.machine.address), near.state.port, { address: other.machine.address, port: other.state.port });
  }
}

async function befriend({ host, guest }) {
  host.say(`add ${guest.state.code}`);
  await guest.until('the friend request arrives', (s) => s.incoming.includes(host.state.code));
  guest.say(`befriend ${host.state.code}`);
  const known = await host.until('both are friends', (s) => friend(s, guest.state.code)?.online);
  await guest.until('both are friends', (s) => friend(s, host.state.code)?.online);
  return friend(known, guest.state.code);
}

async function invite({ host, guest, hostName }, player) {
  host.say('pit selecting');
  await host.until('Select Challengers offers the invitation', (s) => s.can_invite);
  host.say(`invite ${player}`);
  return guest.until('the invitation arrives', (s) => s.invites.some((n) => n.startsWith(hostName)));
}

async function seat({ host, guest }) {
  guest.say('accept');
  await guest.until('the guest watches the host\'s game', (s) => s.seat === 1 && s.phase === 3 && s.pictures > 20, 25);
  await host.until('the guest is the second player', (s) => s.seat === 0 && s.players === 2 && s.challengers === 2 && s.second);
}

async function session(pair) {
  const { host, guest } = pair;
  const evidence = [];
  const hosted = await host.until('a direct path', (s) => s.paths.includes('direct'));
  check(!hosted.paths.includes('relay'), 'the session used the relay');

  guest.say(`pad ${cross} 255 200`);
  await host.until('the guest\'s buttons, stick and trigger reach the host\'s game', (s) => s.second_buttons === cross && s.second_x === 255 && s.second_r2 === 200, 5);
  await guest.until('the host\'s picture shows the guest\'s button', (s) => s.echo === cross, 5);
  if (guest.machine.name === 'android') {
    guest.say('pad 0 128 0');
    await host.until('the on-screen controller is released', (s) => s.second_buttons === 0, 5);
    guest.say('gamepad down');
    await host.until('a gamepad on the phone plays the second player', (s) => (s.second_buttons & cross) !== 0, 5);
    guest.say('gamepad up');
  } else {
    guest.say(`pad ${circle} 0 0`);
    await host.until('a changed button', (s) => s.second_buttons === circle && s.second_x === 0, 5);
    guest.say('pad 0 128 0');
  }
  await host.until('released controls', (s) => s.second_buttons === 0 && s.second_x === 128, 5);

  await guest.until('the picture has the size of the host\'s game', (s) => s.width === 640 && s.height === 360, 5);
  const before = guest.state;
  await sleep(2500);
  await guest.until('more pictures', (s) => s.pictures > before.pictures);
  const after = guest.state;
  const rate = (after.pictures - before.pictures) / ((after.time - before.time) / 1000);
  const frames = after.audio_frames - before.audio_frames, loud = after.audio_loud - before.audio_loud;
  const tone = frames ? (after.audio_rising - before.audio_rising) * 48000 / frames : 0;
  check(rate > 20, `only ${rate.toFixed(1)} pictures a second`);
  check(after.backwards === 0, `${after.backwards} pictures went backwards`);
  check(frames > 48000 && loud > frames * 0.7 && Math.abs(tone - 480) < 40, `the sound is ${frames} frames, ${tone.toFixed(0)} Hz`);
  const lag = host.state.sent_index - guest.state.index;
  // The two report 100 ms apart: the guest's report may be the newer one.
  check(lag > -15 && lag < 60, `the guest is ${lag} pictures behind`);
  check(host.state.ping >= 0 && guest.state.ping >= 0, `no latency is measured (${host.state.ping}, ${guest.state.ping})`);
  evidence.push(`${rate.toFixed(0)} fps`, `${lag} pictures behind`, `${tone.toFixed(0)} Hz`, `ping ${host.state.ping} ms`);
  const encoder = host.lines.map((line) => /host encoder (h264_\w+|libx264) /.exec(line)?.[1]).filter(Boolean).at(-1);
  if (encoder) evidence.push(encoder);
  const refused = host.lines.filter((line) => /host encoder try .*(opened=0|working=0)/.test(line)).map((line) => line.replace(/.*encoder try /, ''));
  if (refused.length) evidence.push(`refused ${[...new Set(refused)].join('; ')}`);
  return evidence.join(', ');
}

// A whole online co-op run: the lobby binds it to both players and each one's records are published.
async function record({ host, guest }) {
  host.say('run begin');
  host.say('pit playing');
  await guest.until('the guest knows the fight started', (s) => s.host_state === 2);
  await sleep(700);
  host.say('run clear');
  const accounts = [host, guest].map((peer) => row('SELECT player FROM players WHERE name = ?', peer.state.name)?.player);
  const deadline = Date.now() + 15000;
  let run;
  while (Date.now() < deadline && !run) {
    run = row('SELECT * FROM pit_events WHERE account = ? AND kind = 1', accounts[0]);
    if (!run) await sleep(100);
  }
  check(run, 'the host\'s run did not reach the leaderboards');
  check(run.guest === accounts[1] && run.eligible === 1 && run.outcome === 0, `the run is stored as ${JSON.stringify(run)}`);
  check(accounts.every((account) => row('SELECT clears FROM lb_pit WHERE account = ?', account)?.clears === 1), 'one of the players has no record');
  check(row('SELECT COUNT(*) AS n FROM lb_pit_duo WHERE a IN (?, ?) AND b IN (?, ?)', ...accounts, ...accounts).n > 0, 'the duo has no record');
}

// The lobby connection of one player drops and returns; the game keeps running on the direct channel.
async function reconnect({ host, guest }) {
  const account = row('SELECT player FROM players WHERE name = ?', guest.state.name).player;
  const connection = server.hub.host.sockets().find((c) => c.attachment()?.player === account);
  check(connection, 'the guest has no lobby connection');
  const before = guest.state.pictures;
  connection.close(1012, 'restart');
  await guest.until('the lobby connection drops', (s) => !s.online || s.reconnecting, 5);
  await guest.until('the player is back in the same session', (s) => s.online === 1 && !s.reconnecting && s.seat === 1 && s.players === 2, 20);
  await guest.until('the picture went on', (s) => s.pictures > before + 30 && s.phase === 3, 5);
  await host.until('the host kept its second player', (s) => s.second && s.players === 2, 5);
}

// One case: every program it started is ended and shown when it fails.
async function attempt(area, name, body) {
  const steps = [], pairs = [];
  const keep = async (promise) => { const pair = await promise; pairs.push(pair); return pair; };
  try {
    report(area, name, 'PASS', await body(steps, keep));
  } catch (error) {
    report(area, name, 'FAIL', `after ${steps.join(', ') || 'nothing'}: ${error.message}`);
    const carried = pairs.map((pair) => pair.bridge).filter(Boolean).map((bridge) => bridge.carried);
    console.log(`  --- at ${(performance.now() / 1000).toFixed(2)} s; this program was busy for ${(delay.max / 1e6).toFixed(0)} ms at most; bridge ${carried.join('; ') || 'not used'}`);
    for (const peer of pairs.flatMap((pair) => [pair.host, pair.guest]).filter(Boolean)) {
      console.log(`  --- ${peer.machine.label} ${peer.folder}: ${JSON.stringify(peer.state)}`);
      for (const line of peer.lines.slice(-25)) console.log(`  ${peer.folder}: ${line}`);
    }
  } finally {
    await Promise.all(pairs.map((pair) => pair.close()));
  }
}

const alone = (s) => !s.second && s.challengers === 0 && s.players < 2;

async function combination(steps, keep, hostKind, guestKind, build) {
  const pair = await keep(open(hostKind, guestKind, [build, build], {}));
  const { host, guest } = pair;
  await online(pair);
  steps.push('settings');
  host.say('refresh');
  guest.say('refresh');
  await host.until('the guest is in the public lobby', (s) => s.lobby.includes(pair.guestName));
  await guest.until('the host is in the public lobby', (s) => s.lobby.includes(pair.hostName));
  const known = await befriend(pair);
  check(known.compatible, 'the same build is shown as incompatible');
  check(known.platform === guest.machine.label, `the guest is shown on ${known.platform}`);
  steps.push('friends');
  await invite(pair, known.player);
  guest.say('decline');
  await guest.until('the invitation is gone', (s) => s.invites.length === 0);
  await host.until('the host may invite again', (s) => s.can_invite && s.players < 2);
  await invite(pair, known.player);
  await seat(pair);
  steps.push('invitation');
  const evidence = await session(pair);
  steps.push('play');
  await record(pair);
  steps.push('records');
  await reconnect(pair);
  steps.push('reconnection');
  host.say('entrance');
  await guest.until('the guest is told the run is over', (s) => s.departure === 3 && s.phase === 0 && !s.saves_held);
  await host.until('the host plays alone', alone);
  steps.push('end of the run');
  guest.say('acknowledge');
  host.say('pit inactive');
  await host.until('the host left the Pit', (s) => !s.can_invite);
  await invite(pair, known.player);
  await seat(pair);
  host.say('leave');
  await guest.until('the guest is told the host left', (s) => s.departure === 1 && s.phase === 0);
  steps.push('second session');
  const codes = await pair.close();
  check(codes.every((code) => code === 0), `the programs ended with ${codes.join(' and ')}`);
  return evidence;
}

// The launcher's settings, as the player sets them, up to the game that reads them.
async function settings(steps, keep, kind, exe) {
  const machine = machines[kind], folder = `settings${++serial}`, name = `Player${serial}`, first = port++, second = port++;
  await machine.write(folder, {});
  const launcher = async (...actions) => {
    const program = machine.program(kind === 'windows' ? `${exe}.exe` : exe, [`@${folder}`, ...actions]);
    let text = '';
    program.stdout.on('data', (chunk) => { text += chunk; });
    program.stderr.on('data', (chunk) => { text += chunk; });
    const code = await new Promise((resolve) => program.on('close', resolve));
    check(code === 0, `the launcher's settings program ended with ${code}: ${text}`);
    const lines = text.split(/\r?\n/);
    return { shown: JSON.parse(lines.filter((l) => l.startsWith('@{')).at(-1).slice(1)),
      env: Object.fromEntries(lines.filter((l) => l.startsWith('env ')).map((l) => { const at = l.indexOf('='); return [l.slice(4, at), l.slice(at + 1)]; })) };
  };
  const game = async (env) => {
    const peer = new Peer(machine, folder, 'CUSA57767-1.01', 40, { env });
    await keep({ host: peer, close: () => peer.exit() });
    await peer.until('the game reports its state', () => true, 10);
    return peer;
  };

  const fresh = (await launcher('show')).shown;
  check(!fresh.on && !fresh.locked && !fresh.listed && !fresh.publish, `a clean install shows ${JSON.stringify(fresh)}`);
  let peer = await game({});
  check(!peer.state.enabled && !peer.state.active, 'a clean install goes online by itself');
  await peer.exit();
  steps.push('clean install');

  const chosen = await launcher('show', `set:online_lobby=${machine.lobby}`, 'set:online_stun=off', 'set:online_upnp=0', `set:online_name=${name}`,
    `set:online_udp_port=${first}`, 'on', 'play', 'show');
  check(chosen.shown.on && chosen.shown.publish, 'Online Play is not on after PLAY');
  if (kind === 'android') {
    check(!chosen.shown.locked, 'Online Play is locked when the launcher returns after PLAY');
    check(Object.keys(chosen.env).length === 0, 'Android hands the game an environment it never receives');
  } else check(chosen.env.SOS_ONLINE === '1', 'the desktop game does not inherit Online Play');
  peer = await game(chosen.env);
  await peer.until('the game goes online with the launcher\'s settings', (s) => s.enabled && s.active && s.online === 1 && s.code !== '' && s.name === name);
  const code = peer.state.code;
  await peer.exit();
  steps.push('Online Play on');

  const reopened = (await launcher('show')).shown;
  check(reopened.on && !reopened.locked && reopened.name === name, `the reopened launcher shows ${JSON.stringify(reopened)}`);
  check(!(await launcher('off', 'play', 'show')).shown.on, 'Online Play stays on after it was turned off');
  peer = await game({});
  check(!peer.state.enabled && !peer.state.active, 'the game is online after Online Play was turned off');
  await peer.exit();
  steps.push('Online Play off');

  // The file and the identity an earlier release left behind.
  await machine.write(folder, { 'sons_of_sparta.ini': `# Sons of Sparta PC\nonline_enabled=1\nonline_name=${name}\nonline_lobby=${machine.lobby}\nonline_stun=off\nonline_upnp=0\nonline_udp_port=${second}\nleaderboards_notice=1\nresolution=1920x1080\n` });
  const updated = (await launcher('show')).shown;
  check(updated.on && !updated.locked && updated.name === name && updated.port === second && updated.publish, `after an update the launcher shows ${JSON.stringify(updated)}`);
  peer = await game({});
  await peer.until('the updated game is the same player', (s) => s.online === 1 && s.code === code);
  await peer.exit();
  return `clean install off, on reaches the game${kind === 'android' ? ' without an environment' : ''}, off stays off, an update keeps ${code}`;
}

async function versions(steps, keep, hostKind, guestKind) {
  const pair = await keep(open(hostKind, guestKind, config.builds, {}));
  const { host, guest } = pair;
  await online(pair);
  const known = await befriend(pair);
  check(!known.compatible, 'two game versions are shown as compatible');
  host.say('pit selecting');
  await host.until('Select Challengers offers the invitation', (s) => s.can_invite);
  const notices = host.state.notices.length;
  host.say(`invite ${known.player}`);
  await sleep(2000);
  check(guest.state.invites.length === 0 && host.state.players < 2, 'an invitation crossed game versions');
  return `refused: ${host.state.notices.slice(notices).join(' ') || 'the invitation is not sent'}`;
}

// The network between the two breaks in the ways it does at home; the bridge of a Windows peer is what breaks.
async function network(steps, keep, hostKind, guestKind) {
  const options = { ini: { host: { leaderboard_participation: 0 } }, env: { host: { SOS_STREAM_SOFTWARE: '1' } } };
  const pair = await keep(open(hostKind, guestKind, [config.builds[1], config.builds[1]], options));
  const { host, guest } = pair;
  await online(pair);
  const known = await befriend(pair);
  pair.bridge.blocked = true;
  await invite(pair, known.player);
  guest.say('accept');
  await host.until('both are told only the relay is left', (s) => s.notices.some((n) => n.startsWith('Only a relayed connection')), 25);
  await guest.until('the guest is back in its own game', (s) => s.phase === 0 && s.seat < 0);
  await host.until('the host is alone again', alone);
  guest.say('acknowledge');
  steps.push('relay refused');
  pair.bridge.blocked = false;
  await invite(pair, known.player);
  await seat(pair);
  check(host.lines.some((line) => / encoder libx264 /.test(line)), 'the software encoder was not used');
  steps.push('direct again');

  pair.bridge.loss = 0.03;
  const lossy = guest.state;
  await sleep(4000);
  const shown = guest.state.pictures - lossy.pictures;
  check(shown > 60 && guest.state.backwards === 0, `with 3% loss only ${shown} pictures in 4 s`);
  pair.bridge.loss = 0;
  steps.push('packet loss');

  pair.bridge.blocked = true;
  guest.say(`pad ${cross} 128 0`);
  await sleep(3000);
  const frozen = guest.state.pictures;
  pair.bridge.blocked = false;
  await guest.until('the picture returns after 3 s without a network', (s) => s.pictures > frozen + 30 && s.phase === 3, 10);
  await host.until('the controls return', (s) => s.second_buttons === cross, 5);
  guest.say('pad 0 128 0');
  steps.push('outage');

  host.say('run begin');
  await sleep(500);
  host.say('run clear');
  await sleep(1500);
  const account = row('SELECT player FROM players WHERE name = ?', host.state.name).player;
  check(!row('SELECT 1 AS n FROM lb_pit WHERE account = ?', account), 'a host without participation is on the leaderboards');
  steps.push('participation off');

  guest.crash();
  await host.until('the host plays alone after the guest\'s program dies', alone, 30);
  return `relay refused, ${(shown / 4).toFixed(0)} fps with 3% loss, back after 3 s without a network, guest crash survived`;
}

async function hostCrash(steps, keep, hostKind, guestKind) {
  const pair = await keep(open(hostKind, guestKind, [config.builds[0], config.builds[0]], {}));
  const { host, guest } = pair;
  await online(pair);
  const known = await befriend(pair);
  await invite(pair, known.player);
  await seat(pair);
  guest.say('leave');
  await guest.until('the guest left', (s) => s.seat < 0 && s.phase === 0 && !s.saves_held);
  await host.until('the host plays alone', alone);
  steps.push('guest leaves');
  host.say('pit inactive');
  await host.until('the host left the Pit', (s) => !s.can_invite);
  await invite(pair, known.player);
  await seat(pair);
  host.crash();
  const lost = await guest.until('the guest is told the host is gone', (s) => s.departure !== 0 && s.phase === 0 && !s.saves_held, 40);
  return `guest leaves, host crash ends the guest's session (departure ${lost.departure})`;
}

async function codec(encoder, exe = 'crossplay_codec') {
  const result = await machines.android.tool(exe, `--encoder ${encoder} --decoder software`, 100);
  const text = `${result.text}${result.error}`.trim().split('\n').map((line) => line.trim());
  check(result.ok, text.slice(-6).join(' / '));
  return text.filter((line) => /1080p60 at|checks passed/.test(line)).join('; ');
}

const jobs = [];
const wanted = (name) => !only.length || only.some((text) => name.includes(text));
const label = (kind) => ({ windows: 'Windows', linux: 'Linux', android: 'Android' })[kind];
function add(area, key, name, needs, body) {
  if (!wanted(key)) return;
  const absent = [...new Set(needs)].filter((kind) => !machines[kind]);
  const apart = needs.includes('android') && needs.some((kind) => kind !== 'android') ? machines.android?.reaches : '';
  if (absent.length || apart) report(area, name, 'BLOCKED', absent.length ? absent.map((kind) => `${kind}: ${missing[kind]}`).join('; ') : apart);
  else jobs.push(() => attempt(area, name, body));
}

const order = ['windows', 'linux', 'android'];
for (const kind of order) add('settings', `settings ${kind}`, `${label(kind)} launcher to game`, [kind], (steps, keep) => settings(steps, keep, kind, 'crossplay_launcher'));
for (const build of config.builds) {
  for (const host of order) {
    for (const guest of order) {
      add('session', `${host}>${guest} ${build}`, `${label(host)} host x ${label(guest)} guest ${build.slice(-4)}`, [host, guest],
        (steps, keep) => combination(steps, keep, host, guest, build));
    }
  }
}
for (const [host, guest] of [['windows', 'android'], ['android', 'linux']]) {
  add('versions', `versions ${host}>${guest}`, `${label(host)} 1.00 x ${label(guest)} 1.01`, [host, guest], (steps, keep) => versions(steps, keep, host, guest));
}
for (const [host, guest] of [['android', 'windows'], ['windows', 'android'], ['linux', 'windows']]) {
  add('network', `network ${host}>${guest}`, `${label(host)} host x ${label(guest)} guest`, [host, guest], (steps, keep) => network(steps, keep, host, guest));
}
for (const [host, guest] of [['android', 'windows'], ['linux', 'android']]) {
  add('crash', `crash ${host}>${guest}`, `${label(host)} host x ${label(guest)} guest`, [host, guest], (steps, keep) => hostCrash(steps, keep, host, guest));
}

for (const encoder of ['h264_mediacodec', 'libx264']) add('codec', `codec ${encoder}`, `Android ${encoder}`, ['android'], () => codec(encoder));

// A mutated Android program must fail where the lost feature is needed, and not elsewhere.
async function mutation(m) {
  const pairs = [];
  const keep = async (promise) => { const pair = await promise; pairs.push(pair); return pair; };
  const partner = order.find((kind) => machines[kind] && (kind === 'android' || !machines.android.reaches));
  let failure = '';
  try {
    if (m.program === 'launcher') await settings([], keep, 'android', m.exe);
    else if (m.program === 'codec') await codec('h264_mediacodec', m.exe);
    else {
      const kindsOf = m.role === 'host' ? ['android', partner] : [partner, 'android'];
      const pair = await keep(open(...kindsOf, [config.builds[1], config.builds[1]], { exe: { [m.role]: m.exe } }));
      await online(pair);
      const known = await befriend(pair);
      check(known.compatible, 'the same build is shown as incompatible');
      await invite(pair, known.player);
      await seat(pair);
      await session(pair);
    }
  } catch (error) { failure = error.message; } finally { await Promise.all(pairs.map((pair) => pair.close())); }
  if (failure.includes(m.expect)) report('mutation', m.name, 'PASS', `detected: ${failure}`);
  else report('mutation', m.name, 'FAIL', failure ? `failed for another reason: ${failure}` : 'not detected');
}
for (const m of config.mutations ?? []) if (machines.android && wanted(`mutation ${m.name}`)) jobs.push(() => mutation(m));

if (!jobs.length && !results.length) report('run', only.join(', '), 'FAIL', 'no case has this name');

const workers = Array.from({ length: config.atOnce ?? 3 }, async () => { while (jobs.length) await jobs.shift()(); });
await Promise.all(workers);

await Promise.all(Object.values(machines).map((machine) => machine.close()));
stopAll();
clearTimeout(watchdog);
const count = (state) => results.filter((r) => r.state === state).length;
console.log(`crossplay: ${count('PASS')} passed, ${count('FAIL')} failed, ${count('BLOCKED')} blocked in ${((Date.now() - started) / 1000).toFixed(0)} s`);
process.exit(count('FAIL') ? 1 : 0);
