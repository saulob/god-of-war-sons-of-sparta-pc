// Crossplay between the real online runtimes of Windows, Linux (WSL) and Android ARM64, as simultaneous processes on the lobby
// server of server/lobby run locally. No game, launcher, window, audio device or production service is used.
//   node crossplay.mjs CONFIG.json     prints CROSSPLAY|area|case|PASS, FAIL or BLOCKED|detail
import dgram from 'node:dgram';
import fs from 'node:fs';

import { startLocalServer } from '../../server/lobby/local/server.js';
import { addressTowards, Bridge, kinds, Peer, stopAll, Unanswered, watchStalls } from './machines.mjs';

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
const stalls = watchStalls();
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
const short = (build) => build.slice(-4);
const friend = (state, code) => state.friends.find((f) => f.player === code);

let serial = 0;
// A port the system reports free now, so suites running side by side on this PC never share one.
const handedOut = new Set();
async function freePort() {
  for (;;) {
    const socket = dgram.createSocket('udp4');
    await new Promise((resolve, reject) => socket.once('error', reject).bind(0, '127.0.0.1', resolve));
    const { port } = socket.address();
    await new Promise((resolve) => socket.close(resolve));
    if (!handedOut.has(port)) { handedOut.add(port); return port; }
  }
}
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
    await machine.write(`${role}${tag}`, { 'sons_of_sparta.ini': ini(machine, name, { online_udp_port: await freePort(), ...options.ini?.[role] }) });
    pair[role] = new Peer(machine, `${role}${tag}`, build, config.peerSeconds ?? 110, { exe: options.exe?.[role], env: options.env?.[role] });
    pair[`${role}Name`] = name;
  }
  pair.close = async () => { await pair.bridge?.close(); pair.bridge = null; return Promise.all([pair.host.exit(), pair.guest.exit()]); };
  return pair;
}

async function online(pair) {
  const { host, guest } = pair;
  await Promise.all([host, guest].map(async (peer) => {
    const first = await peer.until('the game reports its state', () => true, 10);
    check(first.enabled, `the ${peer.machine.label} game ignores the saved Online Play`);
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

// Each player sees the other as compatible, and with the version that player's own game is.
function versionsShown({ host, guest }, builds) {
  for (const [viewer, other, build] of [[host, guest, builds[1]], [guest, host, builds[0]]]) {
    const shown = friend(viewer.state, other.state.code);
    check(shown.compatible, `${builds[0] === builds[1] ? 'the same game version is' : 'the two game versions are'} shown as incompatible on ${viewer.machine.label}`);
    check(shown.image === build, `the ${other.machine.label} game is ${build} and announces ${shown.image}`);
  }
}

async function invite({ host, guest, hostName }, player) {
  host.say('pit selecting');
  await host.until('Select Challengers offers the invitation', (s) => s.can_invite);
  host.say(`invite ${player}`);
  return guest.until('the invitation arrives', (s) => s.invites.some((n) => n.startsWith(hostName)));
}

async function seat({ host, guest }) {
  check(await guest.ask('accept'), `the ${guest.machine.label} game refuses the invitation it shows`);
  await Promise.all([
    guest.until('the guest watches the host\'s game', (s) => s.seat === 1 && s.phase === 3 && s.pictures > 20, 25),
    host.until('the guest is the second player', (s) => s.seat === 0 && s.players === 2 && s.challengers === 2 && s.second && guest.state.pictures > 20, 30),
  ]);
  check(guest.state.saves_held && !host.state.saves_held, `saves held: guest ${guest.state.saves_held}, host ${host.state.saves_held}`);
}

async function session(pair) {
  const { host, guest } = pair;
  const evidence = [];
  const hosted = await host.until('a direct path', (s) => s.paths.includes('direct'));
  check(!hosted.paths.includes('relay'), 'the session used the relay');

  guest.say(`pad ${cross} 255 200`);
  await host.until('the guest\'s stick and trigger reach the host\'s game', (s) => s.second_x === 255 && s.second_r2 === 200, 5);
  for (let i = 0; i < 40 && host.state.second_buttons !== cross; ++i) await sleep(50);
  check(host.state.second_buttons === cross, `the guest's stick reaches the host's game without its buttons (${host.state.second_buttons})`);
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
  // The new size is a new stream: its rate is measured once its encoder, decoder and picture queue are running.
  const settled = guest.state.pictures + 30;
  await guest.until('the stream of the new size runs', (s) => s.pictures > settled, 5);
  const before = guest.state, source = host.state;
  await sleep(2500);
  await guest.until('more pictures', (s) => s.pictures > before.pictures);
  const after = guest.state;
  const rate = (after.pictures - before.pictures) / ((after.time - before.time) / 1000);
  const frames = after.audio_frames - before.audio_frames, loud = after.audio_loud - before.audio_loud;
  const tone = frames ? (after.audio_rising - before.audio_rising) * 48000 / frames : 0;
  const drawn = (host.state.sent_index - source.sent_index) / ((host.state.time - source.time) / 1000);
  check(rate > 20, `only ${rate.toFixed(1)} pictures a second of a game drawing ${drawn.toFixed(1)}`);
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
async function record({ host, guest }, builds) {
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
  check(run.build === builds[0], `a run on ${builds[0]} is stored as ${run.build}`);
  check(row('SELECT COUNT(*) AS n FROM pit_events WHERE account = ?', accounts[1]).n === 0, 'the guest delivered a run of a game it only watched');
  check(accounts.every((account) => row('SELECT clears FROM lb_pit WHERE account = ?', account)?.clears === 1), 'one of the players has no record');
  check(row('SELECT COUNT(*) AS n FROM lb_pit_duo WHERE a IN (?, ?) AND b IN (?, ?)', ...accounts, ...accounts).n > 0, 'the duo has no record');
}

// The lobby connection of one player drops and returns; the game keeps running on the direct channel.
async function reconnect({ host, guest }) {
  const account = row('SELECT player FROM players WHERE name = ?', guest.state.name).player;
  const connection = server.hub.host.sockets().find((c) => c.attachment()?.player === account);
  check(connection, 'the guest has no lobby connection');
  const from = guest.lines.length, dropped = performance.now();
  const since = () => (performance.now() - dropped) / 1000;
  const logged = (text) => guest.lines.slice(from).some((line) => line.includes(text));
  // One limit for the whole way back: how a loaded PC divides it between its steps says nothing about the session.
  const left = () => Math.max(0, 30 - since());
  connection.close(1012, 'restart');
  await guest.until('the player signs in again after the lobby connection dropped', () => logged('online signed in (reconnected)'), left());
  check(logged('online service disconnected'), 'the guest signed in again without having noticed the lost connection');
  const signed = guest.state.time;
  await guest.until('the player is back in the same session', (s) => s.time > signed + 200 && s.online === 1 && !s.reconnecting && s.seat === 1 && s.players === 2, left());
  const back = since(), before = guest.state.pictures;
  await guest.until('the picture went on', (s) => s.pictures > before + 30 && s.phase === 3, left());
  const whole = since();
  await host.until('the host kept its second player', (s) => s.second && s.players === 2, 5);
  return `back in the session ${back.toFixed(1)} s after a lobby drop, playing after ${whole.toFixed(1)} s`;
}

function show(pair) {
  for (const peer of [pair.host, pair.guest].filter(Boolean)) {
    console.log(`  --- ${peer.machine.label} ${peer.folder}: ${JSON.stringify(peer.state)}`);
    for (const line of peer.lines.slice(-25)) console.log(`  ${peer.folder}: ${line}`);
  }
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
    const stopped = stalls.map((stall) => `${(stall.ms / 1000).toFixed(1)} s until ${(stall.at / 1000).toFixed(2)} s`).join(', ');
    console.log(`  --- at ${(performance.now() / 1000).toFixed(2)} s; this program stopped for ${stopped || 'never over 1 s'}; bridge ${carried.join('; ') || 'not used'}`);
    pairs.forEach(show);
  } finally {
    await Promise.all(pairs.map((pair) => pair.close()));
  }
}

const alone = (s) => !s.second && s.challengers === 0 && s.players < 2;

async function combination(steps, keep, hostKind, guestKind, builds) {
  const pair = await keep(open(hostKind, guestKind, builds, {}));
  const { host, guest } = pair;
  await online(pair);
  steps.push('settings');
  host.say('refresh');
  guest.say('refresh');
  await host.until('the guest is in the public lobby', (s) => s.lobby.includes(pair.guestName));
  await guest.until('the host is in the public lobby', (s) => s.lobby.includes(pair.hostName));
  const known = await befriend(pair);
  versionsShown(pair, builds);
  check(known.platform === guest.machine.label, `the guest is shown on ${known.platform}`);
  steps.push('friends');
  await invite(pair, known.player);
  guest.say('decline');
  await guest.until('the invitation is gone', (s) => s.invites.length === 0);
  await host.until('the host may invite again', (s) => s.can_invite && s.players < 2);
  await invite(pair, known.player);
  await seat(pair);
  const room = row('SELECT image FROM rooms WHERE host = (SELECT player FROM players WHERE name = ?)', pair.hostName);
  check(room?.image === builds[0], `the room of ${builds[0]} is kept as ${room?.image}`);
  steps.push('invitation');
  const evidence = await session(pair);
  steps.push('play');
  await record(pair, builds);
  steps.push('records');
  const returned = await reconnect(pair);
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
  if (short(builds[0]) === '1.00') {
    host.say('leave');
    await guest.until('the guest is told the host left', (s) => s.departure === 1 && s.phase === 0 && !s.saves_held);
  } else {
    guest.say('leave');
    await guest.until('the guest left', (s) => s.seat < 0 && s.phase === 0 && !s.saves_held);
    await host.until('the host plays alone', alone);
  }
  steps.push('second session');
  const codes = await pair.close();
  check(codes.every((code) => code === 0), `the programs ended with ${codes.join(' and ')}`);
  return `${evidence}, ${returned}`;
}

// The launcher's settings, as the player sets them, up to the game that reads them.
async function settings(steps, keep, kind, exe) {
  const machine = machines[kind], folder = `settings${++serial}`, name = `Player${serial}`, first = await freePort(), second = await freePort();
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

const watching = (s) => s.seat === 1 && s.phase === 3 && s.pictures > 20;
// The game of a pending invitation shows the loading screen until it joins or gives up.
const gaveUp = (s) => s.online === 1 && s.phase === 0 && s.seat < 0;
const told = (peer, text) => peer.state.notices?.some((notice) => notice.includes(text));
const entering = (peer) => (s) => s.online === 1 && s.phase === 4 && told(peer, 'Accepting the invitation');

// Two friends, the guest on the launcher's Online page: up to the invitation accepted there and left for the game.
async function launcherAccept(keep, hostKind, guestKind, builds, { exe = 'crossplay_launcher', lobby = null } = {}) {
  const tag = `${++serial}`, hostFolder = `host${tag}`, guestFolder = `guest${tag}`, ports = [await freePort(), await freePort()];
  const names = [`Kratos${tag}`, `Deimos${tag}`], sides = [machines[hostKind], machines[guestKind]];
  await Promise.all([hostFolder, guestFolder].map((folder, i) => sides[i].write(folder, { 'sons_of_sparta.ini':
    ini(sides[i], names[i], { online_udp_port: ports[i], ...lobby && { online_lobby: lobby } }) })));
  const host = new Peer(sides[0], hostFolder, builds[0], 150);
  const launcher = new Peer(sides[1], guestFolder, `watch:${builds[1]}`, 40, { exe });
  const pair = { host, guest: launcher, folder: guestFolder, machine: sides[1], name: names[1], games: [] };
  pair.close = async () => { await pair.bridge?.close(); return Promise.all([host, launcher, ...pair.games].map((program) => program.exit())); };
  pair.start = (options) => {
    pair.guest = new Peer(sides[1], guestFolder, builds[1], 90, options);
    pair.games.push(pair.guest);
    return pair.guest;
  };
  await keep(pair);
  await Promise.all([host, launcher].map((program) => program.until('the lobby gives a friend code', (s) => s.code)));
  const near = hostKind === 'windows' ? 0 : 1;
  if ((near ? guestKind : hostKind) === 'windows' && sides[1 - near].name !== 'windows') {
    pair.bridge = await Bridge.open(await addressTowards(sides[1 - near].address), ports[near], { address: sides[1 - near].address, port: ports[1 - near] });
  }
  host.say(`add ${launcher.state.code}`);
  const [shown] = (await launcher.until('the launcher lists the friend', (s) => s.friends.some((f) => f.online))).friends;
  check(!shown.incompatible, `the launcher shows a friend on ${builds[0]} as incompatible`);
  check(shown.image === builds[0], `the launcher shows a friend on ${builds[0]} as ${shown.image}`);
  const known = friend(await host.until('both are friends', (s) => friend(s, launcher.state.code)?.online), launcher.state.code);
  check(known.compatible && known.image === builds[1], `the player in the launcher is shown as ${JSON.stringify(known)}`);
  host.say('pit selecting');
  let waiting = launcher;
  // One accept on the Online page; a later one opens the launcher again, with no game of this player running.
  pair.accept = async () => {
    const program = waiting ?? new Peer(sides[1], guestFolder, `watch:${builds[1]}`, 40, { exe });
    if (!waiting) pair.games.push(program);
    waiting = null;
    await program.until('the launcher is online', (s) => s.friends?.some((f) => f.online));
    await host.until('Select Challengers offers the invitation', (s) => s.can_invite && friend(s, known.player)?.online);
    host.say(`invite ${known.player}`);
    const [offer] = (await program.until('the launcher shows the invitation', (s) => s.invitations?.length > 0)).invitations;
    check(offer.accept, `the launcher refuses an invitation from ${builds[0]}: ${offer.text}`);
    check(offer.image === builds[0], `the invitation from ${builds[0]} is shown as ${offer.image}`);
    check(await program.finish(10) === 0, 'the launcher did not save the invitation for the game');
    return `"${shown.text}", "${offer.text}"`;
  };
  pair.offer = await pair.accept();
  return pair;
}

// Accept in the launcher, start the game: it takes the seat by itself and watches the host's game.
async function page(steps, keep, hostKind, guestKind, builds, exe) {
  const pair = await launcherAccept(keep, hostKind, guestKind, builds, { exe });
  steps.push('invitation');
  const game = pair.start();
  await game.until('the launcher invitation is taken or given up', (s) => watching(s) || gaveUp(s), 45);
  check(watching(game.state), `the invitation accepted in the launcher did not reach the host's game (${game.state.notices.join(' / ')})`);
  await pair.host.until('the guest is the second player', (s) => s.players === 2 && s.second, 15);
  check(!told(pair.host, 'could not be delivered'), 'the host was told the invitation failed while the guest game started');
  return `${pair.offer}, the ${short(builds[1])} game joined by itself`;
}

// A lobby of its own, whose clock the case moves without touching the other sessions.
async function ownLobby(body) {
  let skew = 0;
  const lobby = await startLocalServer({ host: '127.0.0.1', port: 0, now: () => Date.now() + skew });
  try {
    return await body({ lobby: `ws://127.0.0.1:${lobby.port}/lobby`, server: lobby, later: (ms) => { skew += ms; } });
  } finally {
    await lobby.close();
  }
}

// A game that is still loading when its link drops, long after an unheld invitation would have expired.
async function slowStart(steps, keep, exe) {
  return ownLobby(async ({ lobby, server: own, later }) => {
    const pair = await launcherAccept(keep, 'windows', 'windows', config.builds, { lobby });
    later(90000);
    const game = pair.start({ exe, env: { SOS_CROSSPLAY_LOADING: '1' } });
    await game.until('the game has the invitation and is still loading', entering(game), 20);
    steps.push('90 s start');
    const account = own.lobbySql.all('SELECT player FROM players WHERE name = ?', pair.name)[0].player;
    const links = own.hub.host.sockets().filter((c) => c.attachment()?.player === account);
    console.log(`  dropping ${links.length} link(s)`);
    for (const link of links) link.close(1012, 'restart');
    await game.until('the link drops', (s) => s.online !== 1, 10);
    await game.until('the game signs in again', (s) => s.online === 1, 20);
    await sleep(1000);
    game.say('loading off');
    await game.until('the game joins or gives up', (s) => watching(s) || gaveUp(s), 45);
    check(watching(game.state), `the invitation did not survive a slow start and a lost link (${game.state.notices.join(' / ')})`);
    return 'joined 90 s after accepting, through a lost link';
  });
}

// Leaving the loading screen and quitting both release the host.
async function cancel(steps, keep) {
  return ownLobby(async ({ lobby }) => {
    const pair = await launcherAccept(keep, 'windows', 'windows', config.builds, { lobby });
    const declined = () => pair.host.state.notices.filter((n) => n.includes('Invitation declined')).length;
    for (const [command, before] of [['leave', 0], ['exit', 1]]) {
      if (before) await pair.accept();
      const game = pair.start({ env: { SOS_CROSSPLAY_LOADING: '1' } });
      await game.until('the game has the invitation', entering(game), 20);
      game.say(command);
      await pair.host.until(`the host hears that the guest chose ${command}`, () => declined() > before, 10);
      check(pair.host.state.players < 2, 'a cancelled invitation still seated the guest');
      if (command !== 'exit') await game.exit();
      else await game.finish(10);
      steps.push(command);
    }
    return 'cancel on the loading screen and quitting both release the host';
  });
}

// The saved invitation is worth nothing to another player, and nothing once it was used.
async function identity(steps, keep) {
  return ownLobby(async ({ lobby }) => {
    const pair = await launcherAccept(keep, 'windows', 'windows', config.builds, { lobby });
    const join = (folder) => `${pair.machine.folder}/${folder}/user/online_join.ini`;
    const saved = fs.readFileSync(join(pair.folder), 'utf8');
    const other = `other${++serial}`;
    await pair.machine.write(other, { 'sons_of_sparta.ini': ini(pair.machine, `Other${serial}`, { online_udp_port: await freePort(), online_lobby: lobby }) });
    fs.writeFileSync(join(other), saved);
    const stranger = new Peer(pair.machine, other, config.builds[1], 90);
    pair.games.push(stranger);
    await stranger.until('another player with the saved invitation gives up', (s) => gaveUp(s) || s.seat === 1, 50);
    check(stranger.state.seat < 0 && pair.host.state.players < 2, 'another player joined with the saved invitation');
    steps.push('another player');
    const game = pair.start();
    await game.until('the invited player still joins', (s) => watching(s) || gaveUp(s), 45);
    check(watching(game.state), 'the invited player lost the invitation to another one');
    check(!fs.existsSync(join(pair.folder)), 'a used invitation stays saved');
    game.say('leave');
    await pair.host.until('the host plays alone', alone);
    await game.exit();
    fs.writeFileSync(join(pair.folder), saved);
    const again = pair.start();
    await again.until('the same invitation a second time gives up', (s) => gaveUp(s) || s.seat === 1, 50);
    check(again.state.seat < 0 && pair.host.state.players < 2, 'an invitation was used twice');
    return 'not transferable to another player, single use';
  });
}

// An invitation that ran out, or whose host ended the session, is given up and never joins.
async function ended(steps, keep, how) {
  return ownLobby(async ({ lobby, later }) => {
    const pair = await launcherAccept(keep, 'windows', 'windows', config.builds, { lobby });
    if (how === 'expiry') later(181000);
    else if (how === 'left') pair.host.say('leave');
    else { pair.host.refusals = false; pair.host.crash(); }
    await sleep(500);
    const game = pair.start();
    await game.until('the game gives the invitation up', (s) => gaveUp(s) || s.seat === 1, 50);
    check(game.state.seat < 0, `the guest joined after ${how}`);
    check(game.state.notices.length > 0, 'the guest was told nothing');
    return `${how}: the guest returns to its own game, told "${game.state.notices.at(-1)}"`;
  });
}

// What stays apart: another online protocol, in both directions, and a game version the port does not support.
async function refused(steps, keep, kind, options = {}) {
  const pair = await keep(open('windows', kind, config.builds, { ...options, exe: { host: 'crossplay_other' } }));
  const { host, guest } = pair;
  host.refusals = guest.refusals = false;
  await online(pair);
  await befriend(pair);
  for (const [viewer, other] of [[host, guest], [guest, host]]) {
    const shown = friend(viewer.state, other.state.code);
    check(!shown.compatible, `another online protocol is shown as compatible on ${viewer.machine.label}${viewer === host ? ', which has it' : ''}`);
    viewer.say('pit selecting');
    await viewer.until('Select Challengers opens', (s) => s.can_invite);
    viewer.say(`invite ${shown.player}`);
  }
  await sleep(1500);
  check(![host, guest].some((peer) => peer.state.invites.length || peer.state.players > 1), 'an invitation crossed online protocols');
  steps.push('protocol');

  const machine = machines[kind], tag = `${++serial}`, folder = `unknown${tag}`, name = `Unknown${tag}`;
  await machine.write(folder, { 'sons_of_sparta.ini': ini(machine, name, { online_udp_port: await freePort(), ...options.ini?.guest }) });
  const peer = new Peer(machine, folder, 'CUSA57767-9.99', 40);
  peer.refusals = false;
  await keep({ host: peer, close: () => peer.exit() });
  const told = await peer.until('the unsupported game is refused', (s) => peer.has('sign-in refused code=bad_image') || s.online === 1);
  check(told.online !== 1 && !told.code, 'an unsupported game version signed in');
  check(!row('SELECT 1 AS n FROM players WHERE name = ?', name), 'an unsupported game version has an account');
  return `another protocol: incompatible for both, no invitation; ${short('CUSA57767-9.99')}: never signed in (bad_image)`;
}

// The network between the two breaks in the ways it does at home; the bridge of a Windows peer is what breaks.
async function network(steps, keep, hostKind, guestKind, builds) {
  const options = { ini: { host: { leaderboard_participation: 0 } }, env: { host: { SOS_STREAM_SOFTWARE: '1' } } };
  const pair = await keep(open(hostKind, guestKind, builds, options));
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

async function hostCrash(steps, keep, hostKind, guestKind, builds) {
  const pair = await keep(open(hostKind, guestKind, builds, {}));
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
  guest.refusals = false;
  host.crash();
  const lost = await guest.until('the guest is told the host is gone', (s) => s.departure !== 0 && s.phase === 0 && !s.saves_held, 40);
  return `guest leaves, host crash ends the guest's session (departure ${lost.departure})`;
}

async function codec(encoder, exe = 'crossplay_codec') {
  const result = await machines.android.tool(exe, `--encoder ${encoder} --decoder software`, 100);
  const text = `${result.text}${result.error}`.trim().split('\n').map((line) => line.trim());
  if (!result.ok && result.code !== 1) throw new Unanswered(`the codec program ended with ${result.code}`);
  check(result.ok, text.slice(-6).join(' / '));
  return text.filter((line) => /1080p60 at|checks passed/.test(line)).join('; ');
}

// The Pit hooks each game version gets from this platform's build.
async function hooks(kind, exe = 'crossplay_hooks') {
  const result = await machines[kind].tool(exe, '@', 30);
  const text = `${result.text}${result.error}`.trim().split('\n').map((line) => line.trim());
  if (!result.ok && result.code !== 1) throw new Unanswered(`the hook program ended with ${result.code}: ${text.slice(-3).join(' / ')}`);
  check(result.ok, text.filter((line) => line.startsWith('[fail]')).slice(0, 3).join(' / '));
  return text.at(-1);
}

const jobs = [];
const wanted = (name) => !only.length || only.some((text) => name.includes(text));
const label = (kind) => ({ windows: 'Windows', linux: 'Linux', android: 'Android' })[kind];
function add(area, key, name, needs, body, blocked = '') {
  if (!wanted(key)) return;
  const absent = [...new Set(needs)].filter((kind) => !machines[kind]);
  const apart = needs.includes('android') && needs.some((kind) => kind !== 'android') ? machines.android?.reaches : '';
  if (absent.length || apart || blocked) report(area, name, 'BLOCKED', absent.length ? absent.map((kind) => `${kind}: ${missing[kind]}`).join('; ') : apart || blocked);
  else jobs.push({ needs, run: () => attempt(area, name, body) });
}

const order = ['windows', 'linux', 'android'];
const [first, second] = config.builds;
const versionPairs = [[first, first], [first, second], [second, first], [second, second]];
const between = (host, guest, builds) => `${label(host)} ${short(builds[0])} host x ${label(guest)} ${short(builds[1])} guest`;
const keyOf = (host, guest, builds) => `${host}>${guest} ${builds.map(short).join('>')}`;
for (const kind of order) add('settings', `settings ${kind}`, `${label(kind)} launcher to game`, [kind], (steps, keep) => settings(steps, keep, kind, 'crossplay_launcher'));
for (const [host, guest, builds] of [['android', 'windows', [first, second]], ['windows', 'android', [second, first]], ['linux', 'windows', [second, second]]]) {
  add('network', `network ${host}>${guest}`, between(host, guest, builds), [host, guest], (steps, keep) => network(steps, keep, host, guest, builds));
}
for (const [host, guest, builds] of [['android', 'windows', [second, first]], ['linux', 'android', [first, second]]]) {
  add('crash', `crash ${host}>${guest}`, between(host, guest, builds), [host, guest], (steps, keep) => hostCrash(steps, keep, host, guest, builds));
}
for (const host of order) {
  for (const guest of order) {
    for (const builds of versionPairs) add('session', keyOf(host, guest, builds), between(host, guest, builds), [host, guest], (steps, keep) => combination(steps, keep, host, guest, builds));
  }
}
for (const host of order) {
  for (const guest of order) {
    for (const builds of versionPairs) add('launcher', `page ${keyOf(host, guest, builds)}`, `${between(host, guest, builds)} via launcher`, [host, guest], (steps, keep) => page(steps, keep, host, guest, builds));
  }
}
add('handover', 'handover slow', 'slow start and lost link', ['windows'], (steps, keep) => slowStart(steps, keep));
add('handover', 'handover cancel', 'cancel and quit before joining', ['windows'], (steps, keep) => cancel(steps, keep));
add('handover', 'handover identity', 'another player and reuse', ['windows'], (steps, keep) => identity(steps, keep));
for (const how of ['expiry', 'left', 'crash']) add('handover', `handover ${how}`, `${how} during the hand-over`, ['windows'], (steps, keep) => ended(steps, keep, how));
for (const kind of order) {
  add('refused', `refused ${kind}`, `${label(kind)}: another online protocol, unsupported game version`, ['windows', kind], (steps, keep) => refused(steps, keep, kind));
  add('hooks', `hooks ${kind}`, `${label(kind)} Pit hooks of each game version`, [kind], () => hooks(kind), config.methods ? '' : 'no boot images of both game versions');
}
for (const encoder of ['h264_mediacodec', 'libx264']) add('codec', `codec ${encoder}`, `Android ${encoder}`, ['android'], () => codec(encoder));

// A mutated program or Worker must be refused by what it does. One that crashes, hangs or does not build is not detected.
async function mutation(m) {
  const pairs = [], builds = m.versions.split('>').map((version) => config.builds.find((build) => short(build) === version));
  const keep = async (promise) => { const pair = await promise; pairs.push(pair); return pair; };
  let failure = null, worker = null;
  try {
    const options = {};
    if (m.worker) {
      worker = await (await import(m.worker)).startLocalServer({ host: '127.0.0.1', port: 0 });
      const online_lobby = `ws://127.0.0.1:${worker.port}/lobby`;
      options.ini = { host: { online_lobby }, guest: { online_lobby } };
    }
    if (m.program === 'settings') await settings([], keep, 'android', m.exe);
    else if (m.program === 'page') await page([], keep, 'android', 'android', builds, m.exe);
    else if (m.program === 'handover') await slowStart([], keep, m.exe);
    else if (m.program === 'codec') await codec('h264_mediacodec', m.exe);
    else if (m.program === 'hooks') await hooks('android', m.exe);
    else if (m.program === 'refused') await refused([], keep, 'windows', options);
    else {
      const partner = m.worker ? 'windows' : order.find((kind) => machines[kind] && (kind === 'android' || !machines.android.reaches));
      const sides = m.worker ? ['windows', 'windows'] : m.role === 'host' ? ['android', partner] : [partner, 'android'];
      if (m.exe) options.exe = { [m.role]: m.exe };
      const pair = await keep(open(...sides, builds, options));
      await online(pair);
      const known = await befriend(pair);
      versionsShown(pair, builds);
      await invite(pair, known.player);
      await seat(pair);
      await session(pair);
    }
  } catch (error) { failure = error; } finally {
    await Promise.all(pairs.map((pair) => pair.close()));
    await worker?.close();
  }
  if (failure && !(failure instanceof Unanswered) && failure.message.includes(m.expect)) report('mutation', m.name, 'PASS', `detected: ${failure.message}`);
  else {
    report('mutation', m.name, 'FAIL', failure ? `failed for another reason: ${failure.message}` : 'not detected');
    pairs.forEach(show);
  }
}
for (const m of config.mutations ?? []) {
  const needs = m.worker || m.program === 'handover' ? ['windows'] : ['android'];
  if (needs.every((kind) => machines[kind]) && wanted(`mutation ${m.name}`)) jobs.push({ needs, run: () => mutation(m) });
}

if (!jobs.length && !results.length) report('run', only.join(', '), 'FAIL', 'no case has this name');

// The device carries fewer programs at once than the PC.
const running = { all: 0, android: 0 };
const limits = { all: config.atOnce ?? 5, android: 3 };
await new Promise((resolve) => {
  const next = () => {
    if (!jobs.length && !running.all) return resolve();
    for (let i = 0; i < jobs.length && running.all < limits.all;) {
      const device = jobs[i].needs.includes('android') ? 1 : 0;
      if (running.android + device > limits.android) { ++i; continue; }
      const [job] = jobs.splice(i, 1);
      running.all += 1;
      running.android += device;
      job.run().finally(() => { running.all -= 1; running.android -= device; next(); });
    }
  };
  next();
});

await Promise.all(Object.values(machines).map((machine) => machine.close()));
stopAll();
clearTimeout(watchdog);
for (const [area, suffix, title] of [['session', '', 'in-game'], ['launcher', ' via launcher', 'launcher']]) {
  for (const host of order) {
    for (const guest of order) {
      const cells = versionPairs.map((builds) => [builds.map(short).join('>'), results.find((r) => r.area === area && r.name === between(host, guest, builds) + suffix)?.state]);
      if (cells.some(([, state]) => state)) console.log(`MATRIX ${title}: ${label(host)} host x ${label(guest)} guest: ${cells.map(([pair, state]) => `${pair} ${state ?? 'not run'}`).join(', ')}`);
    }
  }
}
const count = (state) => results.filter((r) => r.state === state).length;
console.log(`crossplay: ${count('PASS')} passed, ${count('FAIL')} failed, ${count('BLOCKED')} blocked in ${((Date.now() - started) / 1000).toFixed(0)} s`);
process.exit(count('FAIL') ? 1 : 0);
