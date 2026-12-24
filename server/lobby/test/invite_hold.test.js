import assert from 'node:assert/strict';
import { test } from 'node:test';

import { makeHub } from './hub_harness.js';

const V100 = 'CUSA57767-1.00', V101 = 'CUSA57767-1.01';
const PROTOCOL = 17;
const platforms = ['Windows', 'Linux', 'Android'];

const befriend = (a, b) => {
  assert.equal(a.call('friends.add', { code: b.player }).code, 'ok');
  assert.equal(b.call('friends.accept', { player: a.player }).code, 'ok');
};

const hello = { build: PROTOCOL };

// The same player signing in again: a game that starts after its launcher, or a link that came back.
function signIn(env, player, fields = {}) {
  const client = env.connect();
  Object.assign(client, { token: player.token, player: player.player });
  assert.equal(client.hello('Guest', { ...hello, ...fields }).code, 'ok');
  return client;
}

function party(env = makeHub(), hostFields = {}, guestFields = {}) {
  const host = env.player('Host', { ...hello, ...hostFields });
  const guest = env.player('Guest', { ...hello, ...guestFields });
  befriend(host, guest);
  const room = host.call('room.host', { capacity: 2 }).room;
  return { env, host, guest, room };
}

function invite(host, guest) {
  const sent = host.call('invite.send', { player: guest.player });
  assert.equal(sent.code, 'ok', JSON.stringify(sent));
  return sent.invite;
}

function held(setup = party()) {
  const id = invite(setup.host, setup.guest);
  assert.equal(setup.guest.call('invite.hold', { invite: id }).code, 'ok');
  setup.host.inbox = [];
  setup.guest.disconnect();
  return { ...setup, id };
}

const offered = (client) => client.events('invite.received').map((e) => e.invite.id);
const ended = (client) => client.events('invite.ended').map((e) => e.reason);
const sweep = (lobby, ms) => {
  lobby.advance(ms);
  lobby.hub.alarm();
};

test('the launcher holds an accepted invitation and the game that signs in takes the seat once', () => {
  const { env: lobby, host, guest, room, id } = held();
  assert.deepEqual(ended(host), []);
  assert.deepEqual(host.events('friend.offline'), []);
  assert.equal(host.events('friend.status').at(-1).friend.online, false);

  const game = signIn(lobby, guest);
  assert.deepEqual(offered(game), [id]);
  const joined = game.call('invite.accept', { invite: id });
  assert.equal(joined.code, 'ok', JSON.stringify(joined));
  assert.equal(joined.seat, 1);
  assert.equal(joined.room.room, room.room);
  assert.deepEqual(ended(host), ['accepted']);

  assert.equal(game.call('invite.accept', { invite: id }).code, 'not_found');
  assert.equal(game.call('invite.hold', { invite: id }).code, 'not_found');
  assert.deepEqual(offered(signIn(lobby, guest)), []);
});

test('a held invitation survives every reconnect of a slow start, and only one socket can use it', () => {
  const { env: lobby, guest, id } = held();
  for (let attempt = 0; attempt < 3; attempt += 1) {
    sweep(lobby, 45_000);
    const game = signIn(lobby, guest);
    assert.deepEqual(offered(game), [id], `attempt ${attempt}`);
    game.disconnect();
  }
  const first = signIn(lobby, guest), second = signIn(lobby, guest);
  assert.equal(first.call('invite.accept', { invite: id }).code, 'ok');
  assert.equal(second.call('invite.accept', { invite: id }).code, 'not_found');
});

test('a hold expires, with or without the alarm, and asking again never extends it', () => {
  const { env: lobby, host, guest, id } = held();
  lobby.advance(100_000);
  const launcher = signIn(lobby, guest);
  const first = launcher.call('invite.hold', { invite: id });
  assert.equal(first.code, 'ok');
  assert.equal(first.expires, 1_780_000_180_000);
  lobby.advance(80_001);
  assert.equal(launcher.call('invite.accept', { invite: id }).code, 'not_found');
  assert.deepEqual(ended(host), ['expired']);
  assert.deepEqual(offered(signIn(lobby, guest)), []);

  const other = held();
  sweep(other.env, 180_000);
  assert.deepEqual(ended(other.host), ['expired']);
  assert.deepEqual(offered(signIn(other.env, other.guest)), []);
});

test('an expired invitation cannot be held', () => {
  const { env: lobby, host, guest } = party();
  const id = invite(host, guest);
  lobby.advance(60_000);
  assert.equal(guest.call('invite.hold', { invite: id }).code, 'not_found');
  assert.equal(guest.call('invite.accept', { invite: id }).code, 'not_found');
});

test('cancelling a held invitation releases the host', () => {
  const { env: lobby, host, guest, id } = held();
  const game = signIn(lobby, guest);
  assert.equal(game.call('invite.decline', { invite: id }).code, 'ok');
  assert.deepEqual(ended(host), ['declined']);
  assert.equal(game.call('invite.accept', { invite: id }).code, 'not_found');
  assert.deepEqual(offered(signIn(lobby, guest)), []);
});

test('only the invited player can hold, take or cancel an invitation', () => {
  const { env: lobby, host, guest } = party();
  const stranger = lobby.player('Stranger', hello);
  befriend(host, stranger);
  const id = invite(host, guest);
  assert.equal(stranger.call('invite.hold', { invite: id }).code, 'not_found');
  assert.equal(guest.call('invite.hold', { invite: id }).code, 'ok');
  assert.equal(stranger.call('invite.accept', { invite: id }).code, 'not_found');
  assert.equal(stranger.call('invite.decline', { invite: id }).code, 'ok');
  assert.equal(host.call('invite.hold', { invite: id }).code, 'not_found');
  assert.deepEqual(offered(signIn(lobby, stranger)), []);
  const report = signIn(lobby, guest, { presence: false });
  assert.deepEqual(offered(report), []);
  assert.equal(report.call('invite.hold', { invite: id }).code, 'bad_request');
  assert.equal(guest.call('invite.accept', { invite: id }).code, 'ok');
});

test('an invitation belongs to the session it was sent from', () => {
  const { env: lobby, host, guest, room, id } = held();
  assert.equal(host.call('room.leave', { room: room.room }).code, 'ok');
  const next = host.call('room.host', { capacity: 2 }).room;
  assert.notEqual(next.room, room.room);
  const game = signIn(lobby, guest);
  assert.deepEqual(offered(game), []);
  assert.equal(game.call('invite.accept', { invite: id }).code, 'not_found');
});

test('the host may drop and return while the guest game starts; a host that stays away ends the invitation', () => {
  const back = held();
  back.host.disconnect();
  const hostAgain = signIn(back.env, back.host);
  assert.equal(hostAgain.call('room.resume', { room: back.room.room }).code, 'ok');
  assert.equal(signIn(back.env, back.guest).call('invite.accept', { invite: back.id }).code, 'ok');

  const gone = held();
  gone.host.disconnect();
  const early = signIn(gone.env, gone.guest);
  assert.equal(early.call('invite.accept', { invite: gone.id }).code, 'offline');
  early.disconnect();
  sweep(gone.env, 31_000);
  const game = signIn(gone.env, gone.guest);
  assert.deepEqual(offered(game), []);
  assert.equal(game.call('invite.accept', { invite: gone.id }).code, 'not_found');
});

test('of simultaneous invitations only the held one survives, and holding another releases it', () => {
  const lobby = makeHub();
  const first = party(lobby);
  const second = lobby.player('Second', hello);
  befriend(second, first.guest);
  second.call('room.host', { capacity: 2 });
  const a = invite(first.host, first.guest), b = invite(second, first.guest);
  assert.equal(first.guest.call('invite.hold', { invite: a }).code, 'ok');
  first.host.inbox = [];
  second.inbox = [];
  first.guest.disconnect();
  assert.equal(first.host.events('friend.offline').length, 0);
  assert.equal(second.events('friend.offline').length, 1);
  const launcher = signIn(lobby, first.guest);
  assert.deepEqual(offered(launcher), [a]);

  lobby.advance(10_000);
  const c = invite(second, first.guest);
  assert.notEqual(c, b);
  assert.equal(launcher.call('invite.hold', { invite: c }).code, 'ok');
  assert.deepEqual(ended(first.host), ['declined']);
  assert.equal(launcher.call('invite.accept', { invite: a }).code, 'not_found');
  assert.equal(launcher.call('invite.accept', { invite: c }).code, 'ok');
});

test('a host that saw a held invitation expire can invite someone else', () => {
  const { env: lobby, host, id, guest } = held();
  const other = lobby.player('Other', hello);
  befriend(host, other);
  assert.equal(host.call('invite.send', { player: other.player }).code, 'invite_limit');
  lobby.advance(60_000);
  assert.equal(host.call('invite.send', { player: other.player }).code, 'ok');
  assert.equal(signIn(lobby, guest).call('invite.accept', { invite: id }).code, 'not_found');
});

test('a launcher of 0.2.0 holds nothing, so leaving still drops its invitation', () => {
  const { env: lobby, host, guest } = party(makeHub(), {}, { version: '0.2.0' });
  const id = invite(host, guest);
  host.inbox = [];
  guest.disconnect();
  assert.equal(host.events('friend.offline').length, 1);
  const game = signIn(lobby, guest, { version: '0.2.0' });
  assert.deepEqual(offered(game), []);
  assert.equal(game.call('invite.accept', { invite: id }).code, 'not_found');
});

test('a held invitation outlives a restart of the service, an unheld one does not', () => {
  const lobby = makeHub();
  const kept = held(party(lobby));
  const dropped = party(lobby);
  const loose = invite(dropped.host, dropped.guest);
  const restarted = makeHub({ sql: lobby.sql, now: lobby.clock.now });
  const rows = restarted.sql.all('SELECT id FROM invites').map((r) => r.id);
  assert.ok(rows.includes(kept.id));
  assert.ok(!rows.includes(loose));
});

test('an invitations table from 0.2.0 gains the hold column', () => {
  const old = makeHub();
  old.sql.run('ALTER TABLE invites DROP COLUMN held');
  const lobby = makeHub({ sql: old.sql });
  held(party(lobby));
});

test('launcher and in-game acceptance work for every platform and game version of both players', () => {
  let combos = 0;
  for (const hostPlatform of platforms) for (const guestPlatform of platforms) {
    for (const hostImage of [V100, V101]) for (const guestImage of [V100, V101]) {
      const hostFields = { platform: hostPlatform, image: hostImage };
      const guestFields = { platform: guestPlatform, image: guestImage };
      const label = `${hostPlatform} ${hostImage} hosts ${guestPlatform} ${guestImage}`;

      const launcher = held(party(makeHub(), hostFields, guestFields));
      const game = signIn(launcher.env, launcher.guest, guestFields);
      assert.deepEqual(offered(game), [launcher.id], label);
      assert.equal(game.call('invite.accept', { invite: launcher.id }).code, 'ok', label);

      const direct = party(makeHub(), hostFields, guestFields);
      const id = invite(direct.host, direct.guest);
      assert.equal(direct.guest.call('invite.accept', { invite: id }).code, 'ok', label);
      combos += 1;
    }
  }
  assert.equal(combos, 36);
});

test('another online protocol cannot hold the invitation', () => {
  const { env: lobby, host, guest } = party();
  const id = invite(host, guest);
  const newer = signIn(lobby, guest, { build: PROTOCOL + 1 });
  assert.equal(newer.call('invite.hold', { invite: id }).code, 'version_mismatch');
});
