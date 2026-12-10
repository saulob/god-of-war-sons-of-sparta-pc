import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { test } from 'node:test';

import { COUNTRY_HEADER, LIMITED_HEADER, limitedCount } from '../src/lobby/admin.js';
import { PROTECTION, RateLimiter } from '../src/lobby/abuse.js';
import { handleUpgrade, upgradeAllowed } from '../src/lobby/edge.js';
import { LIMITS, ipGroup } from '../src/lobby/protocol.js';
import { startLocalServer } from '../local/server.js';
import { registerWorkerModules } from './legacy_worker_loader.js';

registerWorkerModules();
const { default: worker } = await import('../src/worker.js');

const workerRoot = join(import.meta.dirname, '..');

function upgradeRequest(headers = {}) {
  return new Request('https://sons-of-sparta.example/lobby', {
    headers: { Upgrade: 'websocket', 'CF-Connecting-IP': '203.0.113.7', ...headers },
  });
}

function fakeLobby() {
  const seen = [];
  return { seen, fetch: async (request) => { seen.push(request); return new Response(null, { status: 200 }); } };
}

function fakeLimiter(allow = () => true) {
  const keys = [];
  return { keys, limit: async ({ key }) => { keys.push(key); return { success: allow(key) }; } };
}

test('the edge groups IPv6 clients by /64 whatever the spelling', () => {
  assert.equal(ipGroup('203.0.113.7'), '203.0.113.7');
  assert.equal(ipGroup('::ffff:203.0.113.7'), '203.0.113.7');
  assert.equal(ipGroup('2001:db8:1:2::5'), ipGroup('2001:0DB8:0001:0002:aaaa:bbbb:cccc:dddd'));
  assert.equal(ipGroup('2001:db8::1'), ipGroup('2001:db8:0:0:9::1'));
  assert.notEqual(ipGroup('2001:db8:1:2::5'), ipGroup('2001:db8:1:3::5'));
});

test('an upgrade over the edge limit is a 429 that never reaches the lobby', async () => {
  const lobby = fakeLobby();
  const limiter = fakeLimiter((key) => !key.includes('198.51.100.9'));
  const refused = await handleUpgrade(upgradeRequest({ 'CF-Connecting-IP': '198.51.100.9' }), { WS_UPGRADE_LIMITER: limiter }, lobby);
  assert.equal(refused.status, 429);
  assert.equal(refused.headers.get('Retry-After'), '60');
  assert.equal(lobby.seen.length, 0);
  const allowed = await handleUpgrade(upgradeRequest(), { WS_UPGRADE_LIMITER: limiter }, lobby);
  assert.equal(allowed.status, 200);
  assert.equal(lobby.seen.length, 1);
  assert.equal(limiter.keys[0], 'ws:198.51.100.9');
});

test('every address of one /64 shares an edge limit key', async () => {
  const limiter = fakeLimiter();
  await upgradeAllowed(limiter, '2001:db8:1:2::5');
  await upgradeAllowed(limiter, '2001:db8:1:2:ffff::1');
  await upgradeAllowed(limiter, '2001:db8:1:3::5');
  assert.equal(limiter.keys[0], limiter.keys[1]);
  assert.notEqual(limiter.keys[0], limiter.keys[2]);
});

test('refused upgrades are counted on the next one forwarded, and a client cannot forge the count', async () => {
  const lobby = fakeLobby();
  let allow = false;
  const env = { WS_UPGRADE_LIMITER: fakeLimiter(() => allow) };
  for (let i = 0; i < 3; i++) await handleUpgrade(upgradeRequest(), env, lobby);
  allow = true;
  await handleUpgrade(upgradeRequest(), env, lobby);
  assert.equal(limitedCount(lobby.seen[0].headers), 3);
  await handleUpgrade(upgradeRequest({ [LIMITED_HEADER]: '999999' }), env, lobby);
  assert.equal(lobby.seen[1].headers.get(LIMITED_HEADER), null);
  assert.equal(lobby.seen[1].headers.get(COUNTRY_HEADER), 'Unknown');
  for (const bad of ['-4', '1.5', 'x', '']) assert.equal(limitedCount(new Headers({ [LIMITED_HEADER]: bad })), 0);
});

test('without the binding, or if it fails, upgrades pass', async () => {
  assert.equal(await upgradeAllowed(undefined, '203.0.113.7'), true);
  assert.equal(await upgradeAllowed({ limit: async () => { throw new Error('down'); } }, '203.0.113.7'), true);
  assert.equal(await upgradeAllowed(fakeLimiter(), ''), true);
  const lobby = fakeLobby();
  assert.equal((await handleUpgrade(upgradeRequest(), {}, lobby)).status, 200);
});

test('the deployed Worker gates lobby upgrades at the edge and keeps the legacy report socket', async () => {
  const lobby = fakeLobby();
  const reports = fakeLobby();
  let allow = false;
  const limiter = fakeLimiter(() => allow);
  const env = {
    LOBBY: { idFromName: (name) => name, get: () => lobby },
    REPORTS: { idFromName: (name) => name, get: () => reports },
    WS_UPGRADE_LIMITER: limiter,
  };
  assert.equal((await worker.fetch(upgradeRequest(), env)).status, 429);
  assert.equal(lobby.seen.length, 0);
  assert.equal(reports.seen.length, 0);
  const report = new Request('https://sons-of-sparta.example/ws', { headers: upgradeRequest().headers });
  assert.equal((await worker.fetch(report, env)).status, 200);
  assert.equal(reports.seen.length, 1);
  assert.equal(limiter.keys.length, 1);
  allow = true;
  assert.equal((await worker.fetch(upgradeRequest(), env)).status, 200);
  assert.equal(limitedCount(lobby.seen[0].headers), 1);

  const toml = readFileSync(join(workerRoot, 'wrangler.toml'), 'utf8');
  assert.match(toml, /name = "WS_UPGRADE_LIMITER"/);
  assert.match(toml, /simple = \{ limit = 30, period = 60 \}/);
  assert.match(toml, /name = "LOBBY"/);
  assert.match(toml, /class_name = "SOSLobby"/);
});

test('the limiter refills, refuses without spending, and stays bounded', () => {
  const limiter = new RateLimiter({ burst: 2, perSecond: 1 }, 8);
  assert.ok(limiter.take('a', 0) && limiter.take('a', 0));
  assert.equal(limiter.take('a', 0), false);
  assert.equal(limiter.allows('a', 1000), true);
  assert.equal(limiter.take('a', 1000), true);
  for (let i = 0; i < 100; i++) limiter.take(`k${i}`, 5000);
  assert.ok(limiter.buckets.size <= 8);
});

test('the per-address socket cap is enforced by the hub', async () => {
  const server = await startLocalServer({
    port: 0,
    dbFile: ':memory:',
    lobbyDbFile: ':memory:',
    dashboardToken: 'local-dev-dashboard-token-012345',
  });
  try {
    server.hub.local = false;
    const fakeSockets = [];
    for (let i = 0; i < LIMITS.socketsPerIp; i++) {
      const socket = { attachment: () => ({ ip: '203.0.113.7' }) };
      fakeSockets.push(socket);
      server.hub.host.conns.add(socket);
    }
    assert.equal(server.hub.admit('203.0.113.7'), null);
    assert.ok(server.hub.admit('203.0.113.8'));
  } finally {
    await server.close();
  }
});

test('the lobby protection constants keep the direct abuse limits', () => {
  assert.equal(PROTECTION.hello.burst, 12);
  assert.ok(PROTECTION.hostAccount.burst > 0 && PROTECTION.inviteAddress.burst >= PROTECTION.inviteAccount.burst);
  assert.ok(PROTECTION.trackedKeys > 0);
});
