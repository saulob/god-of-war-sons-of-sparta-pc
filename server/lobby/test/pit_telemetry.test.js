import assert from 'node:assert/strict';
import { test } from 'node:test';

import { sqliteStore } from '../local/sqlite.js';
import { Leaderboards } from '../src/lobby/leaderboards.js';
import { AGONY_IDS, AGONY_LEVEL_MAX, CHALLENGE_IDS, ROOMS_MAX, SCORE_MAX } from '../src/lobby/pit_data.js';
import { PitSessions } from '../src/lobby/pit_sessions.js';
import { EVENT_RETENTION_MS, PitTelemetry, reasonBit, readRun } from '../src/lobby/pit_telemetry.js';

let serial = 0;
const hex = () => (++serial).toString(16).padStart(32, '0');
const run = (fields = {}) => ({
  id: hex(), kind: 'run', format: 1, run: hex(), outcome: 'defeat', mode: 'solo', humans: 1, role: 'none', build: 'CUSA57767-1.00',
  score: 100, best_score: 100, depth: 3, rooms_cleared: 3, rooms_entered: null, enemies: null, elapsed_ms: 1000, timing: 1,
  agonies: [], challenges: [], upgrades: new Array(14).fill(0), initial_upgrades: new Array(14).fill(0), integrity: 0, attempt_flags: 0, eligible: true, ineligible: [], age_ms: 0, version: '0.1.3',
  publish: true, ...fields,
});

function env() {
  const sql = sqliteStore();
  const clock = { now: 1_780_000_000_000 };
  const now = () => clock.now;
  const leaderboards = new Leaderboards(sql, now, { nameOf: (a) => a, friendsOf: () => [], search: () => [] });
  const sessions = new PitSessions(sql, now);
  return { sql, clock, sessions, leaderboards, telemetry: new PitTelemetry(sql, now, sessions, leaderboards) };
}

test('the native identifiers are the game\'s own enums', () => {
  assert.deepEqual(AGONY_IDS, ['health', 'magic', 'spirit', 'regeneration', 'explosion', 'health_drain', 'momentum', 'status_effect',
    'meter_gate']);
  assert.equal(CHALLENGE_IDS.length, 11);
  assert.equal(ROOMS_MAX, 21);
  assert.ok(AGONY_LEVEL_MAX >= 1 && SCORE_MAX > 11_400);
});

test('the client\'s eligible flag alone never makes a run eligible', () => {
  assert.equal(readRun(run({ integrity: 1, eligible: true, ineligible: [] })).row.eligible, 0);
  assert.equal(readRun(run({ integrity: null, eligible: true, ineligible: [] })).row.eligible, 0);
  assert.equal(readRun(run({ attempt_flags: 2, eligible: true, ineligible: [] })).row.eligible, 0);
  assert.equal(readRun(run({ eligible: false, ineligible: [] })).row.reasons, reasonBit('other'));
  assert.equal(readRun(run({ ineligible: ['from_a_newer_client'], eligible: false })).row.reasons & reasonBit('other'), reasonBit('other'));
  assert.equal(readRun(run({ outcome: 'clear', depth: 21, timing: null, elapsed_ms: null })).row.reasons, reasonBit('timing_unknown'));
  assert.equal(readRun(run()).row.eligible, 1);
});

test('integer and type validation refuses overflow and non-integers', () => {
  for (const bad of [{ score: SCORE_MAX + 1 }, { score: 2 ** 60 }, { score: '100' }, { elapsed_ms: 1.5 }, { depth: -1 },
    { humans: 3 }, { mode: 'split' }, { outcome: 'won' }, { attempt_flags: 256 }, { agonies: 'x' },
    { agonies: [{ id: 'health', level: AGONY_LEVEL_MAX + 1 }] }, { challenges: [{ id: 'nocrates', result: 'maybe' }] }]) {
    assert.throws(() => readRun(run(bad)), JSON.stringify(bad));
  }
});

test('a duplicate delivery after a crash is acknowledged, never counted twice', () => {
  const e = env();
  const event = run();
  assert.equal(e.telemetry.report('A', [event])[0].status, 'accepted');
  assert.equal(e.telemetry.report('A', [event])[0].status, 'duplicate');
  assert.equal(e.telemetry.report('B', [event])[0].status, 'duplicate');
  assert.equal(e.telemetry.community().runs, 1);
  assert.equal(e.telemetry.health().duplicates, 2);
});

test('old events go, all-time totals stay', () => {
  const e = env();
  e.telemetry.report('A', [run()]);
  e.clock.now += EVENT_RETENTION_MS + 1;
  e.telemetry.prune();
  assert.equal(e.sql.get('SELECT COUNT(*) AS n FROM pit_events').n, 0);
  assert.equal(e.telemetry.community().runs, 1);
});

test('community rates need their minimum sample and say what they divide', () => {
  const e = env();
  const reports = [];
  for (let i = 0; i < 19; i++) reports.push(run({ outcome: i % 2 ? 'clear' : 'defeat', depth: i % 2 ? 21 : 4, agonies: [{ id: 'magic', level: 1 }] }));
  e.telemetry.report('A', reports.slice(0, 19).slice(0, 20));
  let magic = e.telemetry.community().agonies.find((a) => a.agony === 'magic');
  assert.equal(magic.clear_rate, null);
  e.telemetry.report('A', [run({ outcome: 'clear', depth: 21, agonies: [{ id: 'magic', level: 2 }] })]);
  magic = e.telemetry.community().agonies.find((a) => a.agony === 'magic');
  assert.equal(magic.runs, 20);
  assert.equal(magic.clear_rate, 10 / 20);
  const community = e.telemetry.community();
  assert.equal(community.win_rate, community.clears / (community.clears + community.defeats));
  assert.equal(community.most_common_defeat_room, 4);
});

test('a guest cannot submit a copy of the host\'s run and a host cannot name a guest', () => {
  const e = env();
  const id = hex();
  e.sessions.bind({ run: id, room: 'r', host: 'HOST', guest: 'GUEST', guestPublish: true });
  const guestCopy = e.telemetry.report('GUEST', [run({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  assert.deepEqual([guestCopy[0].status, guestCopy[0].reason], ['rejected', 'not_host']);
  const host = e.telemetry.report('HOST', [run({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  assert.equal(host[0].status, 'accepted');
  assert.equal(e.telemetry.community().runs, 1);
  assert.deepEqual(e.leaderboards.rankings('X', { board: 'online_runs' }).rows.map((r) => r.name).sort(), ['GUEST', 'HOST']);
  assert.equal(e.telemetry.report('HOST', [run({ run: id, mode: 'online_coop', role: 'host', humans: 2 })])[0].reason, 'duplicate_run');
});

test('the bind records the lobby\'s own view: a run binds once and a seat that left is remembered', () => {
  const e = env();
  const id = hex();
  assert.equal(e.sessions.bind({ run: id, room: 'r', host: 'H', guest: 'G', guestPublish: false }), 'bound');
  assert.equal(e.sessions.bind({ run: id, room: 'r', host: 'H', guest: 'X', guestPublish: true }), 'duplicate');
  assert.equal(e.sessions.bind({ run: 'nope', room: 'r', host: 'H', guest: 'G', guestPublish: false }), 'bad_run');
  e.clock.now += 1000;
  e.sessions.seatGone('r', 'G');
  e.clock.now += 1000;
  const party = e.sessions.participants(id, 'H', e.clock.now, 2000);
  assert.equal(party.guest, 'G');
  assert.equal(party.guestStayed, false);
  assert.equal(party.guestPublish, false);
  assert.equal(e.sessions.participants(id, 'G', e.clock.now, 2000), null);
  assert.equal(e.sessions.close({ run: id, host: 'G', outcome: 'clear', guestSeated: true }), 'unknown_run');
});
