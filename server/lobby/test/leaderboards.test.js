import assert from 'node:assert/strict';
import { test } from 'node:test';

import { CAPABILITIES, LIMITS } from '../src/lobby/protocol.js';
import { LEADERBOARDS_FORMAT, PAGE_SIZE, RANKING_TTL_MS, configKey, periodOf, readQuery } from '../src/lobby/leaderboards.js';
import { AGONY_IDS, CHALLENGE_IDS, ROOMS_MAX } from '../src/lobby/pit_data.js';
import { EVENT_MAX_AGE_MS, readRun } from '../src/lobby/pit_telemetry.js';
import { makeHub } from './hub_harness.js';

let serial = 0;
const hex = () => (++serial).toString(16).padStart(32, '0');
const later = (env) => env.advance(RANKING_TTL_MS + 1);
const PUBLISH = { leaderboard_publish: true, leaderboard_participation: true };

const run = (fields = {}) => ({
  id: hex(), kind: 'run', format: 1, run: hex(), outcome: 'defeat', mode: 'solo', humans: 1, role: 'none',
  build: 'CUSA57767-1.01', score: 1200, best_score: 1200, depth: 6, rooms_entered: 6, rooms_cleared: 5, enemies: null,
  elapsed_ms: 900_000, timing: 1, time_flags: [], agonies: [{ id: 'health', level: 1 }], initial_agonies: [{ id: 'health', level: 1 }],
  challenges: [], upgrades: new Array(14).fill(0), initial_upgrades: new Array(14).fill(0), integrity: 0, attempt_flags: 0, eligible: true, ineligible: [], age_ms: 20, version: '0.1.3', share: false,
  publish: true, ...fields,
});
const clear = (fields = {}) => run({ outcome: 'clear', depth: ROOMS_MAX, rooms_entered: ROOMS_MAX, rooms_cleared: ROOMS_MAX,
  score: 9000, best_score: 9000, ...fields });

function report(client, events) {
  const reply = client.call('pit.report', { events });
  assert.equal(reply.code, 'ok', JSON.stringify(reply));
  return reply.results;
}

const board = (client, query) => {
  const reply = client.call('leaderboards.rankings', { period: 'all', ...query });
  assert.equal(reply.code, 'ok', JSON.stringify(reply));
  return reply;
};
const names = (reply) => reply.rows.map((r) => r.name);

function befriend(a, b) {
  assert.equal(a.call('friends.add', { code: b.player }).code, 'ok');
  assert.equal(b.call('friends.accept', { player: a.player }).code, 'ok');
}

// Host and guest seated in one room, as the game's Pit Online session has them.
function seated(env, hostName = 'Host', guestName = 'Guest', guestFields = PUBLISH) {
  const host = env.player(hostName, PUBLISH);
  const guest = env.player(guestName, guestFields);
  befriend(host, guest);
  const hosted = host.call('room.host', { capacity: 2 });
  assert.equal(hosted.code, 'ok', JSON.stringify(hosted));
  const invite = host.call('invite.send', { player: guest.player });
  assert.equal(invite.code, 'ok', JSON.stringify(invite));
  assert.equal(guest.call('invite.accept', { invite: invite.invite }).code, 'ok');
  return { host, guest, room: hosted.room.room };
}

test('hello advertises the leaderboards capability; reads need a sign-in', () => {
  const env = makeHub();
  const bare = env.connect();
  assert.equal(bare.call('leaderboards.summary').code, 'no_session');
  assert.equal(bare.call('pit.report', { events: [run()] }).code, 'no_session');
  const client = env.connect();
  const hello = client.hello('Reader');
  assert.equal(hello.capabilities.leaderboards, LEADERBOARDS_FORMAT);
  assert.equal(CAPABILITIES.leaderboards, LEADERBOARDS_FORMAT);
  assert.equal(hello.capabilities.pit_telemetry, 1);
});

test('a summary value the lobby cannot read is left out, never sent as zero', () => {
  const env = makeHub();
  const client = env.player('Summary', PUBLISH);
  const before = client.call('leaderboards.summary');
  assert.equal(before.code, 'ok');
  assert.equal(before.online_players, 1);
  assert.equal(before.pit_runs, 0);
  env.hub.leaderboards.totals = () => {
    throw new Error('broken');
  };
  env.hub.leaderboards.memo.clear();
  const after = client.call('leaderboards.summary');
  assert.equal(after.code, 'ok');
  assert.equal('ranked_players' in after, false);
  assert.ok(env.logs.some((l) => l.includes('leaderboards.summary.totals')));
});

test('a clean solo run ranks; a duplicate event or run id counts once', () => {
  const env = makeHub();
  const a = env.player('Alpha', PUBLISH);
  const event = clear();
  assert.deepEqual(report(a, [event]).map((r) => r.status), ['accepted']);
  assert.deepEqual(report(a, [event]).map((r) => r.status), ['duplicate']);
  const again = { ...event, id: hex() };
  assert.equal(report(a, [again])[0].status, 'rejected');
  later(env);
  const top = board(a, { board: 'highest_score' });
  assert.deepEqual(names(top), ['Alpha']);
  assert.equal(top.rows[0].value, 9000);
  assert.equal(board(a, { board: 'runs_cleared' }).rows[0].value, 1);
  assert.equal(board(a, { board: 'deepest_run' }).rows[0].value, ROOMS_MAX);
  assert.equal(board(a, { board: 'solo_runs' }).rows[0].value, 1);
  assert.equal(board(a, { board: 'local_runs' }).total, 0);
  const community = a.call('leaderboards.community');
  assert.equal(community.pit.runs, 1);
  assert.equal(community.pit.clears, 1);
});

test('cheats, unknown integrity and a cheat turned off before the end never rank; My Records says why', () => {
  const env = makeHub();
  const a = env.player('Cheater', PUBLISH);
  const results = report(a, [
    clear({ attempt_flags: 2, eligible: false, ineligible: ['cheat_used'] }),
    clear({ integrity: null, eligible: false, ineligible: ['integrity_unknown'] }),
    clear({ integrity: 1, eligible: true, ineligible: [] }),
    clear({ attempt_flags: 1, eligible: true, ineligible: [] }),
  ]);
  assert.deepEqual(results.map((r) => r.status), ['accepted', 'accepted', 'accepted', 'accepted']);
  later(env);
  assert.equal(board(a, { board: 'highest_score' }).total, 0);
  assert.equal(board(a, { board: 'runs_played' }).total, 0);
  const mine = a.call('leaderboards.me');
  assert.equal(mine.notes.cheats, 3);
  assert.equal(mine.notes.integrity_unknown, 1);
  assert.equal(mine.pit.runs, 0);
  assert.equal(a.call('leaderboards.community').pit.runs, 4);
});

test('malformed and inconsistent runs are refused field by field', () => {
  const env = makeHub();
  const a = env.player('Strict', PUBLISH);
  const bad = [
    run({ build: 'CUSA00000-1.00' }),
    run({ score: -1 }),
    run({ score: 1.5 }),
    run({ depth: ROOMS_MAX + 1 }),
    run({ rooms_cleared: 7, rooms_entered: 6 }),
    run({ agonies: [{ id: 'dread', level: 1 }] }),
    run({ agonies: [{ id: 'health', level: 0 }] }),
    run({ agonies: [{ id: 'health', level: 1 }, { id: 'health', level: 2 }] }),
    run({ challenges: [{ id: 'unknown', result: 'completed' }] }),
    run({ mode: 'solo', humans: 2 }),
    run({ mode: 'online_coop', role: 'none', humans: 2 }),
    run({ outcome: 'clear', depth: 3 }),
    run({ score: 100, best_score: 50 }),
    run({ publish: false }),
    run({ age_ms: EVENT_MAX_AGE_MS + 1 }),
    run({ format: 2 }),
    run({ id: 'xyz' }),
  ];
  const results = report(a, bad.slice(0, 17).slice(0, 20));
  assert.ok(results.every((r) => r.status === 'rejected'), JSON.stringify(results));
  assert.equal(results.find((r) => r.reason === 'no_consent') !== undefined, true);
  assert.equal(results.find((r) => r.reason === 'expired') !== undefined, true);
  assert.equal(a.call('pit.report', { events: [] }).code, 'bad_request');
  assert.equal(a.call('pit.report', { events: Array.from({ length: 21 }, () => run()) }).code, 'bad_request');
});

test('an unknown value stays null: a run without a score never enters Highest Score', () => {
  const env = makeHub();
  const a = env.player('Unknown', PUBLISH);
  report(a, [run({ score: null, best_score: null, depth: null, rooms_cleared: null, rooms_entered: null })]);
  later(env);
  assert.equal(board(a, { board: 'highest_score' }).total, 0);
  assert.equal(board(a, { board: 'runs_played' }).rows[0].value, 1);
  assert.equal(board(a, { board: 'rooms_cleared' }).total, 0);
  assert.equal(readRun(run({ enemies: null })).row.enemies, null);
});

test('Fastest Clear compares one mode and one Agony configuration; an unverified time ranks the clear only', () => {
  const env = makeHub();
  const a = env.player('Quick', PUBLISH);
  const b = env.player('Slow', PUBLISH);
  const config = [{ id: 'magic', level: 2 }, { id: 'health', level: 1 }];
  report(a, [clear({ elapsed_ms: 600_000, agonies: config })]);
  report(b, [clear({ elapsed_ms: 500_000, agonies: [{ id: 'magic', level: 2 }] })]);
  report(b, [clear({ elapsed_ms: 100_000, agonies: config, time_flags: ['skip_dialogue'] })]);
  later(env);
  const key = configKey([[AGONY_IDS.indexOf('health'), 1], [AGONY_IDS.indexOf('magic'), 2]]);
  assert.equal(key, 'health:1,magic:2');
  assert.equal(a.call('leaderboards.rankings', { board: 'fastest_clear' }).code, 'bad_request');
  assert.equal(a.call('leaderboards.rankings', { board: 'fastest_clear', mode: 'solo' }).code, 'bad_request');
  const fastest = board(a, { board: 'fastest_clear', mode: 'solo', config: key });
  assert.deepEqual(names(fastest), ['Quick']);
  assert.equal(fastest.rows[0].value, 600_000);
  assert.equal(board(a, { board: 'runs_cleared' }).total, 2);
  assert.equal(b.call('leaderboards.me').notes.time_unverified, 1);
  assert.equal(a.call('leaderboards.rankings', { board: 'fastest_clear', mode: 'solo', config: 'dread:1' }).code, 'bad_request');
});

test('Fastest Clear separates base from upgraded runs and never ranks a time without the levels read', () => {
  const env = makeHub();
  const a = env.player('Base', PUBLISH);
  const b = env.player('Upgraded', PUBLISH);
  const c = env.player('OldClient', PUBLISH);
  const upgraded = new Array(14).fill(0);
  upgraded[5] = 2;
  report(a, [clear({ elapsed_ms: 700_000 })]);
  report(b, [clear({ elapsed_ms: 500_000, upgrades: upgraded, initial_upgrades: new Array(14).fill(0) })]);
  report(c, [clear({ elapsed_ms: 300_000, upgrades: null, initial_upgrades: null })]);
  later(env);
  const key = 'health:1';
  assert.deepEqual(names(board(a, { board: 'fastest_clear', mode: 'solo', config: `base;${key}` })), ['Base']);
  assert.deepEqual(names(board(a, { board: 'fastest_clear', mode: 'solo', config: `upgraded;${key}` })), ['Upgraded']);
  assert.deepEqual(names(board(a, { board: 'fastest_clear', mode: 'solo', config: key })), ['Base']);
  assert.equal(c.call('leaderboards.me').notes.time_unverified, 1);
  assert.equal(board(a, { board: 'runs_cleared' }).total, 3, 'the clear itself still counts');
  for (const bad of [{ upgrades: new Array(13).fill(0) }, { upgrades: [0, 0, 1, ...new Array(11).fill(0)] },
    { upgrades: [...new Array(5).fill(0), 4, ...new Array(8).fill(0)] }, { upgrades: upgraded, initial_upgrades: [...upgraded].fill(3) }]) {
    assert.equal(report(a, [clear(bad)])[0].status, 'rejected', JSON.stringify(bad));
  }
});

test('online co-op: one run, credited to host and guest, one duo, never counted twice', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  assert.equal(guest.call('pit.bind', { room, run: id }).code, 'not_host');
  assert.equal(host.call('pit.bind', { room, run: id }).bound, true);
  assert.equal(host.call('pit.bind', { room, run: id }).bound, false);
  assert.equal(host.call('pit.close', { room, run: id, outcome: 'clear' }).state, 'closed');
  const event = clear({ run: id, mode: 'online_coop', role: 'host', humans: 2, enemies: 40 });
  assert.equal(report(host, [event])[0].status, 'accepted');
  assert.equal(report(guest, [{ ...event, id: hex() }])[0].status, 'rejected');
  later(env);
  assert.deepEqual(names(board(host, { board: 'online_runs' })).sort(), ['Guest', 'Host']);
  const duo = board(host, { board: 'best_duo' });
  assert.equal(duo.total, 1);
  assert.deepEqual([duo.rows[0].name, duo.rows[0].partner].sort(), ['Guest', 'Host']);
  assert.equal(duo.rows[0].me, true);
  const community = host.call('leaderboards.community').pit;
  assert.equal(community.runs, 1);
  assert.equal(community.online_runs, 1);
  assert.equal(community.enemies_defeated, 40);
  assert.equal(community.participants, 2);
  assert.equal(community.duos, 1);
});

test('the same two players are one duo whichever of them hosts', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env, 'Ana', 'Bea');
  const first = hex();
  host.call('pit.bind', { room, run: first });
  report(host, [clear({ run: first, mode: 'online_coop', role: 'host', humans: 2, score: 100, best_score: 100 })]);
  host.call('room.leave', { room });
  const again = guest.call('room.host', { capacity: 2 });
  assert.equal(again.code, 'ok', JSON.stringify(again));
  const invite = guest.call('invite.send', { player: host.player });
  assert.equal(invite.code, 'ok', JSON.stringify(invite));
  assert.equal(host.call('invite.accept', { invite: invite.invite }).code, 'ok');
  const second = hex();
  assert.equal(guest.call('pit.bind', { room: again.room.room, run: second }).bound, true);
  report(guest, [clear({ run: second, mode: 'online_coop', role: 'host', humans: 2, score: 300, best_score: 300 })]);
  later(env);
  const duo = board(host, { board: 'best_duo' });
  assert.equal(duo.total, 1);
  assert.equal(duo.rows[0].runs, 2);
  assert.equal(duo.rows[0].score, 300);
});

test('a guest who left before the end is not credited with the clear, and the duo does not rank', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  assert.equal(guest.call('room.leave', { room }).code, 'ok');
  env.advance(60_000);
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.deepEqual(names(board(host, { board: 'runs_cleared' })), ['Host']);
  assert.deepEqual(names(board(host, { board: 'online_runs' })).sort(), ['Guest', 'Host']);
  assert.equal(board(host, { board: 'best_duo' }).total, 0);
  assert.equal(guest.call('leaderboards.me').notes.party, 1);
  assert.equal(guest.call('leaderboards.me').pit.play_ms, 0, 'the guest left at once: no play time is invented');
});

function resumed(env, old, name) {
  const client = env.connect();
  client.token = old.token;
  client.player = old.player;
  assert.equal(client.hello(name, PUBLISH).code, 'ok');
  return client;
}

test('a guest whose connection dropped and came back within the grace is still credited', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  guest.disconnect();
  env.advance(5_000);
  const back = resumed(env, guest, 'Guest');
  assert.equal(back.call('room.resume', { room }).code, 'ok');
  assert.equal(host.call('pit.close', { room, run: id, outcome: 'clear' }).state, 'closed');
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.deepEqual(names(board(host, { board: 'runs_cleared' })).sort(), ['Guest', 'Host']);
  assert.equal(board(host, { board: 'best_duo' }).total, 1);
});

test('a host that closes its room over a lost guest keeps its own result and records when the guest was lost', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  env.advance(90_000);
  guest.disconnect();
  env.advance(8_000);
  assert.equal(host.call('room.leave', { room }).code, 'ok');
  env.advance(120_000);
  const event = clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 });
  assert.equal(report(host, [event])[0].status, 'accepted');
  assert.equal(report(host, [event])[0].status, 'duplicate');
  later(env);
  assert.deepEqual(names(board(host, { board: 'runs_cleared' })), ['Host']);
  assert.equal(board(host, { board: 'best_duo' }).total, 0);
  const back = resumed(env, guest, 'Guest');
  assert.equal(back.call('leaderboards.me').notes.party, 1);
  assert.equal(back.call('leaderboards.me').pit.play_ms, 98_000, 'only the time the lobby saw the guest seated');
});

test('a different guest who takes the seat after the first one left inherits nothing', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  guest.call('room.leave', { room });
  env.advance(30_000);
  const other = env.player('Other', PUBLISH);
  host.call('friends.add', { code: other.player });
  other.call('friends.accept', { player: host.player });
  const invite = host.call('invite.send', { player: other.player });
  assert.equal(other.call('invite.accept', { invite: invite.invite }).code, 'ok');
  assert.equal(host.call('pit.close', { room, run: id, outcome: 'clear' }).state, 'closed');
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.deepEqual(names(board(host, { board: 'runs_cleared' })), ['Host']);
  assert.equal(names(board(host, { board: 'runs_played' })).includes('Other'), false);
  assert.equal(board(host, { board: 'best_duo' }).total, 0);
});

test('a result queued across a room teardown or a long delay still credits the guest who stayed to the end', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  assert.equal(host.call('pit.close', { room, run: id, outcome: 'clear' }).state, 'closed');
  host.call('room.leave', { room });
  env.advance(2 * 3600 * 1000);
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2, age_ms: 2 * 3600 * 1000 })]);
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.deepEqual(names(board(host, { board: 'runs_cleared' })).sort(), ['Guest', 'Host']);
  assert.equal(board(host, { board: 'best_duo' }).total, 1);
  assert.equal(guest.call('leaderboards.me').code, 'ok');
});

test('a host whose progression cheated ranks nobody: neither participant is credited', () => {
  const env = makeHub();
  const { host, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  host.call('pit.close', { room, run: id, outcome: 'clear' });
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2, integrity: 1, eligible: true })]);
  later(env);
  assert.equal(board(host, { board: 'runs_cleared' }).total, 0);
  assert.equal(board(host, { board: 'best_duo' }).total, 0);
});

test('an online co-op run the lobby never witnessed ranks for nobody', () => {
  const env = makeHub();
  const a = env.player('Liar', PUBLISH);
  report(a, [clear({ mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.equal(board(a, { board: 'runs_played' }).total, 0);
  assert.equal(a.call('leaderboards.me').notes.party, 1);
});

test('a run cannot be bound without a connected guest, and old membership cannot be replayed', () => {
  const env = makeHub();
  const host = env.player('Alone', PUBLISH);
  const hosted = host.call('room.host', { capacity: 2 });
  assert.equal(host.call('pit.bind', { room: hosted.room.room, run: hex() }).code, 'no_guest');
  const { host: h2, guest, room } = seated(env, 'Old', 'Gone');
  const id = hex();
  h2.call('pit.bind', { room, run: id });
  guest.call('room.leave', { room });
  // A result long after the binding cannot belong to it.
  env.advance(7 * 3600 * 1000);
  report(h2, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.equal(board(h2, { board: 'runs_played' }).total, 0);
});

test('the guest consent is its own: a guest that did not publish is never listed or paired', () => {
  const env = makeHub();
  const { host, room } = seated(env, 'Public', 'Private', { leaderboard_publish: false });
  const id = hex();
  host.call('pit.bind', { room, run: id });
  report(host, [clear({ run: id, mode: 'online_coop', role: 'host', humans: 2 })]);
  later(env);
  assert.deepEqual(names(board(host, { board: 'online_runs' })), ['Public']);
  assert.equal(board(host, { board: 'best_duo' }).total, 0);
  assert.deepEqual(host.call('leaderboards.rankings', { board: 'runs_played', search: 'Private' }).rows, []);
});

test('Participation off hides every record, refuses the boards and comes back without what was played while off', () => {
  const env = makeHub();
  const a = env.player('Hider', PUBLISH);
  const b = env.player('Viewer', PUBLISH);
  report(a, [clear()]);
  later(env);
  assert.deepEqual(names(board(b, { board: 'runs_cleared' })), ['Hider']);
  assert.equal(a.call('leaderboards.participation', { visible: false }).visible, false);
  report(a, [clear()]);
  later(env);
  assert.equal(board(b, { board: 'runs_cleared' }).total, 0);
  assert.equal(a.call('leaderboards.rankings', { board: 'runs_cleared' }).code, 'not_participating');
  assert.equal(a.call('leaderboards.me').participating, false);
  assert.equal(a.call('leaderboards.participation', { visible: true }).visible, true);
  later(env);
  assert.equal(board(b, { board: 'runs_cleared' }).rows[0].value, 1);
  assert.equal(b.call('leaderboards.summary').ranked_players, 2 - 1);
});

test('Friends scope, search and Show Me', () => {
  const env = makeHub();
  const me = env.player('Me', PUBLISH);
  const pal = env.player('Pal', PUBLISH);
  befriend(me, pal);
  const others = [];
  for (let i = 0; i < PAGE_SIZE + 5; i++) {
    const other = env.player(`Other${i}`, PUBLISH);
    report(other, [clear({ score: 10_000 + i, best_score: 10_000 + i })]);
    others.push(other);
  }
  report(me, [clear({ score: 50, best_score: 50 })]);
  report(pal, [clear({ score: 60, best_score: 60 })]);
  later(env);
  const friends = board(me, { board: 'highest_score', scope: 'friends' });
  assert.deepEqual(names(friends), ['Pal', 'Me']);
  const all = board(me, { board: 'highest_score', find_me: true });
  assert.equal(all.page, 1);
  assert.equal(all.me.rank, PAGE_SIZE + 7);
  assert.ok(all.rows.some((r) => r.me));
  const found = board(me, { board: 'highest_score', search: 'other1' });
  assert.ok(found.rows.length > 0 && found.rows.every((r) => r.name.toLowerCase().includes('other1')));
  assert.equal(me.call('leaderboards.rankings', { board: 'highest_score', search: 'x'.repeat(17) }).code, 'bad_request');
  assert.equal(me.call('leaderboards.rankings', { board: 'highest_score', page: -1 }).code, 'bad_request');
  assert.equal(me.call('leaderboards.rankings', { board: 'nope' }).code, 'bad_request');
});

test('Agony Mastery and Challenges Completed come from clean runs', () => {
  const env = makeHub();
  const a = env.player('Master', PUBLISH);
  report(a, [clear({ agonies: [{ id: 'spirit', level: 3 }, { id: 'magic', level: 1 }],
    challenges: [{ id: 'nocrates', result: 'completed' }, { id: 'goalie', result: 'failed' }] })]);
  report(a, [run({ challenges: [{ id: 'nocrates', result: 'completed' }] })]);
  later(env);
  const mastery = board(a, { board: 'agony_mastery' });
  assert.equal(mastery.rows[0].value, 4);
  assert.equal(mastery.rows[0].agonies, 2);
  assert.equal(board(a, { board: 'challenges_completed' }).rows[0].value, 2);
  assert.equal(board(a, { board: 'challenges_completed', challenge: 'goalie' }).total, 0);
  assert.equal(board(a, { board: 'most_agonies' }).rows[0].value, 2);
  const community = a.call('leaderboards.community').pit;
  const nocrates = community.challenges.find((c) => c.challenge === 'nocrates');
  assert.equal(nocrates.completed, 2);
  assert.equal(nocrates.success_rate, null);
  assert.equal(CHALLENGE_IDS.includes('nocrates'), true);
});

test('trophy collection union, clean unlocks once, previews never sent', () => {
  const env = makeHub();
  const a = env.player('Hunter', PUBLISH);
  const np = 'NPWR58134_00';
  const sync = (mask, extra = {}) => a.call('leaderboards.collection', { np, format: 1, total: 36, mask, grades: [[0, 1], [1, 4]],
    times: [[1, 100]], ...extra });
  assert.equal(sync('00000000000000000000000000000002').changed, true);
  assert.equal(sync('00000000000000000000000000000002').changed, false);
  assert.equal(sync('00000000000000000000000000000001').count, 2);
  const trophy = (fields) => ({ id: hex(), kind: 'trophy', format: 1, np, trophy: 5, grade: 'bronze', integrity: 0, attempt_flags: 0,
    eligible: true, ineligible: [], age_ms: 5, version: '0.1.3', publish: true, ...fields });
  const event = trophy({});
  assert.equal(report(a, [event])[0].status, 'accepted');
  assert.equal(report(a, [event])[0].status, 'duplicate');
  report(a, [trophy({ attempt_flags: 1 })]);
  later(env);
  const hunters = board(a, { board: 'trophy_hunters', np });
  assert.equal(hunters.rows[0].total, 1);
  const collection = board(a, { board: 'trophy_collection', np });
  assert.equal(collection.rows[0].total, 3);
  const stats = a.call('leaderboards.trophies', { np });
  assert.equal(stats.participants, 1);
  assert.equal(a.call('leaderboards.collection', { np, format: 1, total: 36, mask: 'zz' }).code, 'bad_request');
  assert.equal(a.call('leaderboards.trophies', { np: 'bad' }).code, 'bad_request');
});

test('rate limits answer limit and count a refusal without a write per request', () => {
  const env = makeHub();
  const a = env.player('Spammer', PUBLISH);
  let limited = 0;
  for (let i = 0; i < 40; i++) if (a.call('pit.report', { events: [run()] }).code === 'limit') limited += 1;
  assert.ok(limited > 0);
  const health = env.hub.pitTelemetry.health();
  assert.ok((health.reasons.rate_limited ?? 0) <= 2);
});

test('only report requests may exceed the normal frame size', () => {
  const env = makeHub();
  const a = env.player('Big', PUBLISH);
  const padding = 'x'.repeat(LIMITS.frameBytes);
  assert.equal(a.call('friends.list', { padding }).code, 'too_large');
  const events = Array.from({ length: 6 }, () => run());
  const reply = a.call('pit.report', { events, padding: 'y'.repeat(LIMITS.frameBytes) });
  assert.equal(reply.code, 'ok');
  assert.equal(a.raw(JSON.stringify({ op: 'pit.report', seq: 99, padding: 'z'.repeat(LIMITS.reportBytes) })).code, 'too_large');
});

test('periods are UTC weeks from Monday and months; queries normalize per board', () => {
  const monday = periodOf('week', Date.UTC(2026, 11, 2, 15));
  assert.equal(monday.key, 'w2026-11-30');
  assert.equal(periodOf('month', Date.UTC(2026, 11, 2)).key, 'm2026-12');
  assert.equal(readQuery({ board: 'solo_runs', mode: 'online_coop' }).mode, 1);
  assert.equal(readQuery({ board: 'agony_mastery', mode: 'solo' }).mode, -1);
  assert.throws(() => readQuery({ board: 'runs_played', mode: 'two' }));
  assert.throws(() => readQuery({ board: 'trophy_hunters' }));
});

test('the admin summary separates clean, ineligible, rejected and duplicate results', () => {
  const env = makeHub();
  const a = env.player('Admin', PUBLISH);
  const event = clear();
  report(a, [event, clear({ attempt_flags: 2, eligible: false, ineligible: ['cheat_used'] }), run({ build: 'x' })]);
  report(a, [event]);
  const admin = env.hub.leaderboardsAdmin();
  assert.equal(admin.health.eligible, 1);
  assert.equal(admin.health.ineligible, 1);
  assert.equal(admin.health.rejected, 1);
  assert.equal(admin.health.duplicates, 1);
  assert.equal(admin.community.runs, 2);
  assert.equal(admin.community.eligible_runs, 1);
  assert.equal(admin.ranked.ranked_runs, 1);
});

test('an old client without leaderboard fields keeps signing in, hosting and inviting', () => {
  const env = makeHub();
  const host = env.player('Old');
  const guest = env.player('Older');
  befriend(host, guest);
  const hosted = host.call('room.host', { capacity: 2 });
  assert.equal(hosted.code, 'ok');
  const invite = host.call('invite.send', { player: guest.player });
  assert.equal(guest.call('invite.accept', { invite: invite.invite }).code, 'ok');
  assert.equal(env.hub.leaderboards.participating(host.player), true);
});

const died = (kratos, deimos, extra = {}) => ({ kratos, deimos, guest: null, revives: { kratos: 0, deimos: 0 },
  rooms: kratos + deimos ? [[3, kratos + deimos]] : [], ...extra });

test('deaths: a run without them stays unknown, never zero; observed deaths add up per account and in Community', () => {
  const env = makeHub();
  const a = env.player('Alpha', PUBLISH);
  const b = env.player('Beta', PUBLISH);
  report(a, [run(), run()]);
  report(b, [run({ player_deaths: died(2, 0) }), clear({ player_deaths: died(0, 0) }),
    run({ mode: 'local_coop', humans: 2, player_deaths: died(1, 2, { rooms: [[0, 1], [4, 2]], revives: { kratos: 1, deimos: 0 } }) })]);
  later(env);
  const played = board(a, { board: 'runs_played' });
  const alpha = played.rows.find((r) => r.name === 'Alpha');
  const beta = played.rows.find((r) => r.name === 'Beta');
  assert.equal(alpha.runs, 2);
  assert.equal(alpha.deaths, null, 'runs from before death tracking show no deaths');
  assert.equal(beta.runs, 3);
  assert.equal(beta.clears, 1);
  assert.equal(beta.defeats, 2);
  assert.equal(beta.deaths, 5, 'solo Kratos 2, local co-op Kratos 1 and Deimos 2, a clear with known zero');
  assert.deepEqual(names(board(a, { board: 'most_deaths' })), ['Beta'], 'only accounts with observed runs rank on Deaths');
  assert.deepEqual(names(board(a, { board: 'most_defeats' })).sort(), ['Alpha', 'Beta']);
  const solo = board(a, { board: 'runs_played', mode: 'solo' }).rows.find((r) => r.name === 'Beta');
  assert.equal(solo.runs, 2);
  assert.equal(solo.deaths, 2, 'the supplementary columns follow the mode filter');
  assert.equal(a.call('leaderboards.me').pit.deaths, null);
  assert.equal(b.call('leaderboards.me').pit.deaths, 5);
  const community = a.call('leaderboards.community').pit;
  assert.equal(community.deaths, 5);
  assert.equal(community.kratos_deaths, 3);
  assert.equal(community.deimos_deaths, 2);
  assert.equal(community.revives, 1);
  assert.equal(community.death_runs, 3);
  assert.equal(community.runs, 5);
  assert.equal(community.defeats, 4, 'defeats keep their own meaning: runs, not deaths');
  assert.deepEqual(community.death_rooms, [{ rooms_cleared: 0, deaths: 1 }, { rooms_cleared: 3, deaths: 2 }, { rooms_cleared: 4, deaths: 2 }]);
});

test('deaths: inconsistent counts are refused; an interrupted run with partial deaths keeps them unknown', () => {
  const env = makeHub();
  const a = env.player('Alpha', PUBLISH);
  const status = (fields) => report(a, [run(fields)])[0];
  assert.equal(status({ player_deaths: died(1, 1) }).reason, 'malformed', 'solo has no Deimos deaths');
  assert.equal(status({ player_deaths: { ...died(2, 0), rooms: [[3, 1]] } }).reason, 'malformed', 'rooms must add up');
  assert.equal(status({ player_deaths: { ...died(1, 0), revives: { kratos: 2, deimos: 0 } } }).reason, 'malformed');
  assert.equal(status({ player_deaths: { ...died(1, 0), guest: 1 } }).reason, 'malformed', 'a guest exists only online');
  assert.equal(status({ player_deaths: died(1000, 0) }).reason, 'malformed');
  assert.equal(status({ player_deaths: { ...died(1, 0), partial: true } }).reason, 'malformed', 'partial only when interrupted');
  assert.equal(status({ player_deaths: 3 }).reason, 'malformed');
  assert.equal(status({ outcome: 'interrupted', player_deaths: { ...died(1, 0), partial: true } }).status, 'accepted');
  later(env);
  assert.equal(a.call('leaderboards.me').pit.deaths, null, 'an interrupted run never presents a partial count as complete');
  assert.equal(a.call('leaderboards.community').pit.deaths, null);
});

test('online co-op deaths: Kratos to the host, the guest only its own Deimos deaths, nobody twice', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  assert.equal(host.call('pit.bind', { room, run: id }).bound, true);
  assert.equal(host.call('pit.close', { room, run: id, outcome: 'defeat' }).state, 'closed');
  const event = run({ run: id, mode: 'online_coop', role: 'host', humans: 2, player_deaths: died(1, 2, { guest: 2 }) });
  report(host, [event]);
  assert.equal(report(host, [event])[0].status, 'duplicate');
  later(env);
  const rows = board(host, { board: 'most_deaths' }).rows;
  assert.equal(rows.find((r) => r.name === 'Host').deaths, 1);
  assert.equal(rows.find((r) => r.name === 'Guest').deaths, 2);
  const community = host.call('leaderboards.community').pit;
  assert.equal(community.deaths, 3);
  assert.equal(community.runs, 1);
});

test('online co-op deaths: a guest who left is credited with none of the later Deimos deaths', () => {
  const env = makeHub();
  const { host, guest, room } = seated(env);
  const id = hex();
  host.call('pit.bind', { room, run: id });
  assert.equal(guest.call('room.leave', { room }).code, 'ok');
  env.advance(60_000);
  report(host, [run({ run: id, mode: 'online_coop', role: 'host', humans: 2, player_deaths: died(0, 3, { guest: 1 }) })]);
  later(env);
  assert.equal(guest.call('leaderboards.me').pit.deaths, null, 'no personal attribution for a guest who did not stay');
  assert.equal(host.call('leaderboards.me').pit.deaths, 0);
  assert.equal(host.call('leaderboards.community').pit.deimos_deaths, 3, 'the character-level observation is kept');
});

test('a player on Android is counted as Android, not as an unknown platform', () => {
  const env = makeHub();
  env.player('Phone', { platform: 'Android' });
  env.player('Desktop', { platform: 'Windows' });
  env.player('Unknown', { platform: 'Android 14' });
  const count = (rows) => Object.fromEntries(rows.map((row) => [row.value, row.count]));
  assert.deepEqual(count(env.hub.metricsSummary().live.platform), { Android: 1, Other: 1, Windows: 1 });
  assert.deepEqual(count(env.sql.all("SELECT value, count FROM metrics_daily_dimensions WHERE dimension = 'platform'")), { Android: 1, Other: 1, Windows: 1 });
});
