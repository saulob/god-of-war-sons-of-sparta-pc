import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { test } from 'node:test';

import { compatible, SUPPORTED_IMAGES } from '../src/lobby/protocol.js';
import { makeHub } from './hub_harness.js';

const V100 = 'CUSA57767-1.00', V101 = 'CUSA57767-1.01';
const PROTOCOL = 17;
const pairs = [[V100, V100], [V100, V101], [V101, V100], [V101, V101]];
const platforms = ['Windows', 'Linux', 'Android'];

const root = process.env.SOS_SOURCE_ROOT ? new URL(`file:///${process.env.SOS_SOURCE_ROOT}/`) : new URL('../../../', import.meta.url);
const read = (name) => readFileSync(new URL(name, root), 'utf8');

const befriend = (a, b) => {
  assert.equal(a.call('friends.add', { code: b.player }).code, 'ok');
  assert.equal(b.call('friends.accept', { player: a.player }).code, 'ok');
};
const friendOf = (viewer, player) => viewer.call('friends.list').friends.find((f) => f.player === player.player);

function couple(hostFields, guestFields) {
  const env = makeHub();
  const host = env.player('Host', { build: PROTOCOL, ...hostFields });
  const guest = env.player('Guest', { build: PROTOCOL, ...guestFields });
  befriend(host, guest);
  return { env, host, guest };
}

test('the port and the Worker share one compatibility table', () => {
  const cases = read('tests/fixtures/online_compatibility_cases.txt').split(/\r?\n/).filter((line) => line && !line.startsWith('#'))
    .map((line) => line.split('|').map((field) => field.trim()));
  assert.equal(cases.length, 8);
  for (const [image, build, hostImage, hostBuild, together] of cases) {
    const player = { image, build: Number(build) }, host = { image: hostImage, build: Number(hostBuild) };
    assert.equal(compatible(player, host), together === 'yes', `${image} ${build} joins ${hostImage} ${hostBuild}`);
    assert.equal(compatible(host, player), together === 'yes', `${hostImage} ${hostBuild} joins ${image} ${build}`);
  }
});

test('the port announces the protocol of the table and only game versions the Worker accepts', () => {
  const [, build] = /kBuildNumber = (\d+);/.exec(read('src/online/constants.h'));
  assert.equal(Number(build), PROTOCOL);
  const profiles = [...read('launcher/game_profile.cpp').matchAll(/"(1\.\d\d)"/g)].map((m) => `CUSA57767-${m[1]}`);
  assert.deepEqual([...new Set(profiles)].sort(), [...SUPPORTED_IMAGES].sort());
});

for (const [hostImage, guestImage] of pairs) {
  test(`host ${hostImage.slice(-4)} and guest ${guestImage.slice(-4)}: friends, invitation, session and return`, () => {
    for (const hostPlatform of platforms) for (const guestPlatform of platforms) {
      const { env, host, guest } = couple({ image: hostImage, platform: hostPlatform }, { image: guestImage, platform: guestPlatform });
      const seenByHost = friendOf(host, guest), seenByGuest = friendOf(guest, host);
      assert.equal(seenByHost.compatible, true, 'the host sees the guest as incompatible');
      assert.equal(seenByGuest.compatible, true, 'the guest sees the host as incompatible');
      assert.equal(seenByHost.image, guestImage);
      assert.equal(seenByGuest.image, hostImage);
      assert.equal(seenByHost.platform, guestPlatform);

      const hosted = host.call('room.host', { capacity: 2 });
      assert.equal(hosted.room.image, hostImage);
      assert.equal(host.call('invite.send', { player: guest.player }).code, 'ok');
      const [declined] = guest.events('invite.received').slice(-1);
      assert.equal(declined.invite.image, hostImage);
      assert.equal(guest.call('invite.decline', { invite: declined.invite.id }).code, 'ok');
      assert.equal(host.call('invite.send', { player: guest.player }).code, 'ok');
      const [invited] = guest.events('invite.received').slice(-1);
      const joined = guest.call('invite.accept', { invite: invited.invite.id });
      assert.equal(joined.code, 'ok', JSON.stringify(joined));
      assert.equal(joined.seat, 1);
      assert.equal(joined.room.image, hostImage, 'the room keeps the game version of its host');

      guest.disconnect();
      const back = env.connect();
      Object.assign(back, { token: guest.token, player: guest.player });
      assert.equal(back.hello('Guest', { build: PROTOCOL, image: guestImage, platform: guestPlatform }).resume, hosted.room.room);
    }
  });

  test(`a guest on ${guestImage.slice(-4)} finds and joins the open room of a friend on ${hostImage.slice(-4)}`, () => {
    const { host, guest } = couple({ image: hostImage }, { image: guestImage });
    assert.equal(host.call('room.host', { capacity: 2 }).code, 'ok');
    const { rooms } = guest.call('room.search');
    assert.equal(rooms.length, 1);
    assert.equal(guest.call('room.join', { handle: rooms[0].handle }).code, 'ok');
  });

  test(`another online protocol is refused everywhere: host ${hostImage.slice(-4)}, guest ${guestImage.slice(-4)}`, () => {
    for (const build of [PROTOCOL - 1, PROTOCOL + 1]) {
      const { env, host, guest } = couple({ image: hostImage }, { image: guestImage, build });
      assert.equal(friendOf(host, guest).compatible, false);
      assert.equal(friendOf(guest, host).compatible, false);
      host.call('room.host', { capacity: 2 });
      assert.equal(guest.call('room.search').rooms.length, 0);
      assert.equal(host.call('invite.send', { player: guest.player }).code, 'version_mismatch');
      assert.equal(guest.events('invite.received').length, 0);

      const current = env.player('Third', { build: PROTOCOL, image: guestImage });
      befriend(host, current);
      const { handle } = current.call('room.search').rooms[0];
      current.disconnect();
      const older = env.connect();
      Object.assign(older, { token: current.token, player: current.player });
      assert.equal(older.hello('Third', { build, image: guestImage }).code, 'ok');
      assert.equal(older.call('room.join', { handle }).code, 'version_mismatch');
    }
  });
}

test('a game version the port does not support never signs in', () => {
  const env = makeHub();
  for (const image of ['CUSA57767-1.02', 'CUSA57767-9.99', 'CUSA00000-1.00', '', null, undefined, 17, [V100]]) {
    assert.equal(env.connect().hello('Player', { build: PROTOCOL, image }).code, 'bad_image', `${image}`);
  }
  assert.equal(env.connect().hello('Player', { build: PROTOCOL, image: V100, proto: 2 }).code, 'proto');
  for (const build of [undefined, '17', -1, 1.5, 0x10000]) {
    assert.equal(env.connect().hello('Player', { image: V100, build }).code, 'bad_request', `${build}`);
  }
});

// v0.2.0 announces protocol 17, the same fields and the same two game versions.
test('a v0.2.0 player keeps playing with v0.2.0 and with v0.3.0', () => {
  for (const [hostVersion, guestVersion] of [['0.2.0', '0.2.0'], ['0.2.0', '0.3.0'], ['0.3.0', '0.2.0']]) {
    for (const [hostImage, guestImage] of pairs) {
      const { host, guest } = couple({ version: hostVersion, image: hostImage }, { version: guestVersion, image: guestImage });
      host.call('room.host', { capacity: 2 });
      assert.equal(host.call('invite.send', { player: guest.player }).code, 'ok');
      const [{ invite }] = guest.events('invite.received');
      for (const field of ['id', 'host', 'host_name', 'players', 'capacity', 'rules', 'image', 'build', 'platform', 'version', 'expires']) {
        assert.ok(field in invite, `the invitation lost ${field}`);
      }
      assert.equal(guest.call('invite.accept', { invite: invite.id }).code, 'ok');
    }
  }
});

test('a run across versions is recorded once, under the game version of its host, for both players', () => {
  const publish = { leaderboard_publish: true, leaderboard_participation: true };
  for (const [hostImage, guestImage] of [[V100, V101], [V101, V100]]) {
    const { env, host, guest } = couple({ image: hostImage, ...publish }, { image: guestImage, ...publish });
    const { room } = host.call('room.host', { capacity: 2 }).room;
    host.call('invite.send', { player: guest.player });
    guest.call('invite.accept', { invite: guest.events('invite.received')[0].invite.id });
    const run = 'a'.repeat(32);
    assert.equal(host.call('pit.bind', { room, run }).code, 'ok');
    assert.equal(guest.call('pit.bind', { room, run }).code !== 'ok', true, 'a guest binds no run');
    env.advance(900_000);
    const levels = [{ id: 'health', level: 1 }], upgrades = new Array(14).fill(0);
    const event = { id: 'b'.repeat(32), kind: 'run', format: 1, run, outcome: 'defeat', mode: 'online_coop', humans: 2, role: 'host', build: hostImage,
      score: 1200, best_score: 1200, depth: 6, rooms_entered: 6, rooms_cleared: 5, enemies: null, elapsed_ms: 800_000, timing: 1, time_flags: [],
      agonies: levels, initial_agonies: levels, challenges: [], upgrades, initial_upgrades: upgrades, integrity: 0, attempt_flags: 0, eligible: true,
      ineligible: [], age_ms: 20, version: '0.3.0', share: false, publish: true };
    const reply = host.call('pit.report', { events: [event] });
    assert.equal(reply.code, 'ok', JSON.stringify(reply));
    const rows = env.sql.all('SELECT account, guest, build FROM pit_events WHERE kind = 1');
    assert.deepEqual(rows.map((r) => ({ ...r })), [{ account: host.player, guest: guest.player, build: hostImage }]);
  }
});
