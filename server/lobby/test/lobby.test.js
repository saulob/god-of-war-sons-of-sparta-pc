import assert from 'node:assert/strict';
import { createHash, randomBytes } from 'node:crypto';
import { DatabaseSync } from 'node:sqlite';
import path from 'node:path';
import test from 'node:test';

import { startLocalServer } from '../local/server.js';
import { isolatedDatabaseDirectory } from './harness.js';

const token = () => randomBytes(32).toString('hex');
const codeOf = (value) => {
  const digest = createHash('sha256').update('sos-player-id:' + value).digest('hex');
  const alphabet = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';
  let code = '';
  for (let i = 0; i < 8; i++) {
    code += alphabet[parseInt(digest.slice(i * 2, i * 2 + 2), 16) % 32];
    if (i === 3) code += '-';
  }
  return code;
};

class Client {
  constructor(url) {
    this.ws = new WebSocket(url);
    this.seq = 1;
    this.events = [];
    this.replies = new Map();
    this.binary = [];
    this.ws.binaryType = 'arraybuffer';
  }
  async open() {
    await new Promise((resolve, reject) => {
      this.ws.addEventListener('open', resolve, { once: true });
      this.ws.addEventListener('error', reject, { once: true });
    });
    this.ws.addEventListener('message', (event) => {
      if (typeof event.data !== 'string') { this.binary.push(new Uint8Array(event.data)); return; }
      const message = JSON.parse(event.data);
      if (message.ev) this.events.push(message);
      else if (message.re) {
        const reply = this.replies.get(message.re);
        if (reply) {
          this.replies.delete(message.re);
          reply(message);
        }
      }
    });
  }
  call(op, body = {}) {
    const seq = this.seq++;
    return new Promise((resolve) => {
      this.replies.set(seq, resolve);
      this.ws.send(JSON.stringify({ op, seq, ...body }));
    });
  }
  async event(name, predicate = () => true, timeout = 3000) {
    const deadline = Date.now() + timeout;
    for (;;) {
      const index = this.events.findIndex((entry) => entry.ev === name && predicate(entry));
      if (index >= 0) return this.events.splice(index, 1)[0];
      if (Date.now() >= deadline) throw new Error(`event ${name} timeout`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
  }
  sendBinary(bytes) { this.ws.send(bytes); }
  async binaryMessage(timeout = 3000) {
    const deadline = Date.now() + timeout;
    for (;;) {
      if (this.binary.length) return this.binary.shift();
      if (Date.now() >= deadline) throw new Error('binary message timeout');
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
  }
  close() {
    if (this.ws.readyState === WebSocket.CLOSED) return Promise.resolve();
    return new Promise((resolve) => {
      this.ws.addEventListener('close', resolve, { once: true });
      this.ws.close();
    });
  }
}

async function hello(client, name, lobby = true) {
  const secret = token();
  const player = codeOf(secret);
  const reply = await client.call('hello', {
    proto: 1, game: 'sons-of-sparta-pc', image: 'CUSA57767-1.00', build: 1, player, token: secret,
    name, version: '0.1.2', platform: 'Windows', presence: true, relay: true, lobby,
  });
  assert.equal(reply.code, 'ok');
  return { player, reply };
}

async function serverAndClients(count = 2) {
  const server = await startLocalServer({ port: 0, dashboardToken: 'local-dev-dashboard-token-012345' });
  const url = server.baseUrl + '/lobby';
  const clients = [];
  for (let i = 0; i < count; i++) {
    const client = new Client(url);
    await client.open();
    clients.push(client);
  }
  return { server, clients };
}

async function closeAll(context) {
  for (const client of context.clients) await client.close();
  await new Promise((resolve) => setTimeout(resolve, 150));
  await context.server.close();
}

test('identity and friend code are stable', () => {
  const secret = token();
  assert.equal(codeOf(secret), codeOf(secret));
  assert.match(codeOf(secret), /^[A-Z2-9]{4}-[A-Z2-9]{4}$/);
});

test('two players become friends, invite, join and start one room', async () => {
  const context = await serverAndClients(2);
  try {
    const [a, b] = context.clients;
    const alpha = await hello(a, 'Alpha');
    const bravo = await hello(b, 'Bravo');
    assert.equal((await a.call('lobby.list')).players.length, 1);
    assert.equal((await a.call('friends.add', { code: bravo.player })).code, 'ok');
    assert.equal((await b.call('friends.requests')).incoming.length, 1);
    assert.equal((await b.call('friends.accept', { player: alpha.player })).code, 'ok');
    const room = await a.call('room.host', { capacity: 2, rules: { mode: 1 } });
    assert.equal(room.code, 'ok');
    assert.equal(room.seat, 0);
    const invite = await a.call('invite.send', { player: bravo.player });
    assert.equal(invite.code, 'ok');
    const received = await b.event('invite.received');
    const join = await b.call('invite.accept', { invite: received.invite.id });
    assert.equal(join.code, 'ok');
    assert.equal(join.seat, 1);
    assert.equal(join.room.players, 2);
    assert.equal(context.server.hub.metricsSummary().today.invites_accepted, 1);
    const updated = await a.event('room.updated', (entry) => entry.room.players === 2);
    assert.equal(updated.room.seats[1].name, 'Bravo');
    assert.equal((await a.call('invite.send', { player: bravo.player })).code, 'already_in_room');
    assert.equal((await a.call('room.start', { room: room.room.room })).code, 'ok');
    await a.call('match.ready', { room: room.room.room, ready: true });
    await b.call('match.ready', { room: room.room.room, ready: true });
    const racing = await a.event('room.updated', (entry) => entry.room.state === 'racing');
    assert.equal(racing.room.state, 'racing');
  } finally {
    await closeAll(context);
  }
});

test('the service refuses a third player and an invalid capacity', async () => {
  const context = await serverAndClients(2);
  try {
    const [a, b] = context.clients;
    await hello(a, 'Alpha');
    await hello(b, 'Bravo');
    assert.equal((await a.call('room.host', { capacity: 3 })).code, 'bad_request');
    assert.equal((await a.call('room.host', { capacity: 2 })).code, 'ok');
  } finally {
    await closeAll(context);
  }
});

test('build compatibility and malformed hello are refused', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    assert.equal((await a.call('hello', { proto: 1, game: 'sons-of-sparta-pc', image: 'CUSA57767-1.01',
      build: 1, player: 'AAAA-AAAA', token: token(), name: 'Wrong' })).code, 'unauthorized');
    const reply = await a.call('hello', { proto: 1, game: 'sons-of-sparta-pc', image: 'OTHER', build: 1,
      player: 'AAAA-AAAA', token: token(), name: 'Wrong' });
    assert.equal(reply.code, 'bad_image');
  } finally {
    await closeAll(context);
  }
});
test('a socket that has not signed in cannot use social operations', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    assert.equal((await a.call('room.host', { capacity: 2 })).code, 'no_session');
  } finally {
    await closeAll(context);
  }
});

test('a socket that never signs in is closed after the pre-auth frame budget', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    const closed = new Promise((resolve) => a.ws.addEventListener('close', resolve, { once: true }));
    for (let i = 0; i < 5; i++) a.ws.send(JSON.stringify({ op: 'lobby.list', seq: i + 1 }));
    const event = await closed;
    assert.equal(event.code, 1008);
  } finally {
    await closeAll(context);
  }
});

test('a socket that keeps sending unknown operations is closed', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    await hello(a, 'Alpha');
    const closed = new Promise((resolve) => a.ws.addEventListener('close', resolve, { once: true }));
    for (let i = 0; i < 31; i++) a.ws.send(JSON.stringify({ op: 'not-an-operation', seq: 100 + i }));
    const event = await closed;
    assert.equal(event.code, 1008);
  } finally {
    await closeAll(context);
  }
});

test('social operations are rate limited per socket', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    await hello(a, 'Alpha');
    let limited = false;
    for (let i = 0; i < 20; i++) {
      const reply = await a.call('friends.add', { code: 'AAAA-AAAA' });
      if (reply.code === 'limit') {
        limited = true;
        break;
      }
    }
    assert.ok(limited);
  } finally {
    await closeAll(context);
  }
});

test('a wrong token cannot lock the real account', async () => {
  const context = await serverAndClients(1);
  try {
    const [a] = context.clients;
    const secret = token();
    const player = codeOf(secret);
    const base = { proto: 1, game: 'sons-of-sparta-pc', image: 'CUSA57767-1.00', build: 1, player, name: 'Alpha' };
    assert.equal((await a.call('hello', { ...base, token: token() })).code, 'unauthorized');
    assert.equal((await a.call('hello', { ...base, token: secret })).code, 'ok');
  } finally {
    await closeAll(context);
  }
});

test('an invitation can be declined, cancelled and expires without reserving a seat', async () => {
  let clock = Date.now();
  const { directory: dir, close } = await isolatedDatabaseDirectory();
  const server = await startLocalServer({
    port: 0,
    dbFile: path.join(dir, 'reports.db'),
    lobbyDbFile: path.join(dir, 'lobby.db'),
    dashboardToken: 'local-dev-dashboard-token-012345',
    now: () => clock,
  });
  const clients = [new Client(server.baseUrl + '/lobby'), new Client(server.baseUrl + '/lobby')];
  for (const client of clients) await client.open();
  const [a, b] = clients;
  try {
    const alpha = await hello(a, 'Alpha');
    const bravo = await hello(b, 'Bravo');
    await a.call('friends.add', { code: bravo.player });
    await b.call('friends.accept', { player: alpha.player });
    const room = await a.call('room.host', { capacity: 2 });
    const invite = await a.call('invite.send', { player: bravo.player });
    const received = await b.event('invite.received');
    assert.equal((await b.call('invite.decline', { invite: received.invite.id })).code, 'ok');
    const ended = await a.event('invite.ended', (entry) => entry.reason === 'declined');
    assert.equal(ended.reason, 'declined');
    const second = await a.call('invite.send', { player: bravo.player });
    assert.equal(second.code, 'ok');
    await b.event('invite.received');
    clock += 61000;
    server.hub.alarm();
    assert.equal((await b.call('invite.accept', { invite: second.invite })).code, 'not_found');
    await b.call('invite.decline', { invite: second.invite });
    const { invites_accepted, invites_declined, invites_expired } = server.hub.metricsSummary().today;
    assert.deepEqual([invites_accepted, invites_declined, invites_expired], [0, 1, 1]);
    assert.equal((await a.call('room.leave', { room: room.room.room })).code, 'ok');
  } finally {
    for (const client of clients) await client.close();
    await new Promise((resolve) => setTimeout(resolve, 150));
    await server.close();
    await close();
  }
});

test('a third player cannot join a two-player session', async () => {
  const context = await serverAndClients(3);
  try {
    const [a, b, c] = context.clients;
    const alpha = await hello(a, 'Alpha');
    const bravo = await hello(b, 'Bravo');
    const charlie = await hello(c, 'Charlie');
    await a.call('friends.add', { code: bravo.player });
    await b.call('friends.accept', { player: alpha.player });
    await a.call('friends.add', { code: charlie.player });
    await c.call('friends.accept', { player: alpha.player });
    const room = await a.call('room.host', { capacity: 2 });
    const invite = await a.call('invite.send', { player: bravo.player });
    await b.event('invite.received');
    assert.equal((await b.call('invite.accept', { invite: invite.invite })).code, 'ok');
    assert.equal((await a.call('invite.send', { player: charlie.player })).code, 'room_full');
  } finally {
    await closeAll(context);
  }
});

test('the lobby schema is upgraded additively and keeps existing players', async () => {
  const { directory: dir, close } = await isolatedDatabaseDirectory();
  const file = path.join(dir, 'lobby.db');
  const db = new DatabaseSync(file);
  db.exec(`CREATE TABLE players (player TEXT PRIMARY KEY, token_hash TEXT NOT NULL, name TEXT NOT NULL,
    created INTEGER NOT NULL, seen INTEGER NOT NULL, session INTEGER NOT NULL DEFAULT 0)`);
  db.exec(`INSERT INTO players (player, token_hash, name, created, seen, session)
    VALUES ('AAAA-AAAA', '${'a'.repeat(64)}', 'Existing', 1, 1, 0)`);
  db.close();
  const server = await startLocalServer({
    port: 0,
    dbFile: path.join(dir, 'reports.db'),
    lobbyDbFile: file,
    dashboardToken: 'local-dev-dashboard-token-012345',
  });
  try {
    const columns = server.hub.host.sql.all('PRAGMA table_info(players)').map((column) => column.name);
    assert.ok(columns.includes('listed'));
    const row = server.hub.host.sql.get('SELECT name, listed FROM players WHERE player = ?', 'AAAA-AAAA');
    assert.equal(row.name, 'Existing');
    assert.equal(row.listed, 0);
  } finally {
    await server.close();
    await close();
  }
});

test('the service relays a binary gameplay frame between the two seats only', async () => {
  const context = await serverAndClients(3);
  try {
    const [a, b, c] = context.clients;
    const alpha = await hello(a, 'Alpha');
    const bravo = await hello(b, 'Bravo');
    await hello(c, 'Charlie');
    await a.call('friends.add', { code: bravo.player });
    await b.call('friends.accept', { player: alpha.player });
    const host = await a.call('room.host', { capacity: 2 });
    const invite = await a.call('invite.send', { player: bravo.player });
    await b.event('invite.received');
    const join = await b.call('invite.accept', { invite: invite.invite });
    assert.ok(host.relay_token > 0);
    assert.ok(join.relay_token > 0);
    await a.call('match.endpoint', { room: host.room.room, port: 7201, relay: true });
    await b.call('match.endpoint', { room: host.room.room, port: 7202, relay: true });
    const header = new Uint8Array(16);
    header.set([0x53, 0x53, 1, 1]);
    new DataView(header.buffer).setUint32(4, host.relay_token, false);
    new DataView(header.buffer).setUint32(8, 1, false);
    header[12] = 1;
    header[13] = 0;
    new DataView(header.buffer).setUint16(14, 4, false);
    const frame = new Uint8Array(20);
    frame.set(header);
    frame.set([1, 2, 3, 4], 16);
    a.sendBinary(frame);
    const received = await b.binaryMessage();
    assert.equal(received.length, 20);
    assert.deepEqual([...received.slice(16)], [1, 2, 3, 4]);
    const history = context.server.hub.metricsHistory(30, 20);
    const relay = history.dimensions.relay || [];
    assert.ok(relay.find((entry) => entry.value === 'frames').count >= 1);
    assert.ok(relay.find((entry) => entry.value === 'bytes').count >= 20);

    const wrongToken = frame.slice();
    new DataView(wrongToken.buffer).setUint32(4, 0, false);
    a.sendBinary(wrongToken);
    c.sendBinary(frame);
    a.sendBinary(new Uint8Array(4));
    await new Promise((resolve) => setTimeout(resolve, 100));
    assert.equal(b.binary.length, 0);
  } finally {
    await closeAll(context);
  }
});

test('a seat publishes a peer key that only the other seat of its room receives, with the sender identity', async () => {
  const context = await serverAndClients(3);
  try {
    const [a, b, c] = context.clients;
    const alpha = await hello(a, 'Alpha');
    const bravo = await hello(b, 'Bravo');
    await hello(c, 'Charlie');
    await a.call('friends.add', { code: bravo.player });
    await b.call('friends.accept', { player: alpha.player });
    const host = await a.call('room.host', { capacity: 2 });
    const invite = await a.call('invite.send', { player: bravo.player });
    await b.event('invite.received');
    await b.call('invite.accept', { invite: invite.invite });
    const hostKey = 'a'.repeat(64);
    const guestKey = '0123456789abcdef'.repeat(4);
    for (const bad of ['', 'A'.repeat(64), 'a'.repeat(63), 'a'.repeat(65), 'g'.repeat(64), 7, null]) {
      const reply = await a.call('match.endpoint', { room: host.room.room, port: 7201, key: bad });
      assert.equal(reply.code, 'bad_request', `key ${String(bad).slice(0, 8)} is refused`);
    }
    await a.call('match.endpoint', { room: host.room.room, port: 7201, key: hostKey });
    await b.call('match.endpoint', { room: host.room.room, port: 7202, key: guestKey });
    const toGuest = await b.event('match.peer', (e) => e.seat === 0 && e.key === hostKey);
    assert.equal(toGuest.player, alpha.player);
    const toHost = await a.event('match.peer', (e) => e.seat === 1 && e.key === guestKey);
    assert.equal(toHost.player, bravo.player);
    await new Promise((resolve) => setTimeout(resolve, 100));
    assert.equal(c.events.filter((e) => e.ev === 'match.peer').length, 0, 'a client outside the room learns no key');

    await b.call('match.endpoint', { room: host.room.room, port: 7202 });
    const keyless = await a.event('match.peer', (e) => e.seat === 1 && e.key === undefined);
    assert.equal(keyless.key, undefined, 'an endpoint without a key introduces none');
  } finally {
    await closeAll(context);
  }
});

test('the dashboard aliases serve the same Sons page and authenticate the same aggregate counters', async () => {
  const context = await serverAndClients(1);
  try {
    const base = context.server.baseUrl.replace('ws', 'http');
    const page = await fetch(`${base}/admin/multiplayer`);
    assert.equal(page.status, 200);
    const html = await page.text();
    assert.match(html, /Sons of Sparta Online Admin/);
    assert.equal(await (await fetch(`${base}/admin`)).text(), html);
    assert.equal((await fetch(`${base}/admin/multiplayer.css`)).status, 200);
    const dashboardScript = await fetch(`${base}/admin/multiplayer.js`);
    assert.equal(dashboardScript.status, 200);
    assert.match(await dashboardScript.text(), /Frames forwarded/);
    const unauthorized = await fetch(`${base}/admin/multiplayer/api/summary`);
    assert.equal(unauthorized.status, 401);
    const summary = await fetch(`${base}/admin/multiplayer/api/summary`, {
      headers: { Authorization: 'Bearer local-dev-dashboard-token-012345' },
    });
    assert.equal(summary.status, 200);
    const body = await summary.json();
    const shared = await fetch(`${base}/admin/api/summary`, {
      headers: { Authorization: 'Bearer local-dev-dashboard-token-012345' },
    });
    assert.equal(shared.status, 200);
    assert.deepEqual((await shared.json()).today, body.today);
    assert.equal(body.game, undefined);
    assert.ok(Object.hasOwn(body.today, 'invites_sent'));
    assert.ok(Object.hasOwn(body.today, 'sessions_established'));
    assert.equal(body.live.online, 0);
  } finally {
    await closeAll(context);
  }
});

test('a closed local server schedules no further alarm', async () => {
  const server = await startLocalServer({ port: 0 });
  await server.close();
  server.hub.host.setAlarm(Date.now() + 60000);
  assert.equal(server.hub.host.timer, null);
});
