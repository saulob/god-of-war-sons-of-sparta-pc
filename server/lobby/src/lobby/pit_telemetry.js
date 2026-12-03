// Pit runs and trophies that players published for the Leaderboards (docs/ONLINE.md, Leaderboards). An event belongs to
// the account that signed in on its socket; nothing in the payload names a player. Events are kept EVENT_RETENTION_MS for
// deduplication and period figures; all-time community totals are incremental and outlive them.
import { AGONY_IDS, AGONY_LEVEL_MAX, CHALLENGE_IDS, PIT_BUILDS, REACHABLE_CHALLENGES, ROOMS_MAX, SCORE_MAX, UPGRADE_MAX } from './pit_data.js';

export const MODES = ['unknown', 'solo', 'local_coop', 'online_coop'];
export const ROLES = ['none', 'host'];
// quit: the pause menu's exit; cash_out: the game's own Willful Retreat, which ends the run through its Defeat state.
export const RUN_OUTCOMES = ['clear', 'defeat', 'quit', 'interrupted', 'unknown', 'cash_out'];
export const CHALLENGE_RESULTS = ['completed', 'failed'];
export const GAME_KINDS = { run: 1, trophy: 3, trophy_set: 4 };
export const TROPHY_GRADES = ['unknown', 'platinum', 'gold', 'silver', 'bronze'];
const TROPHY_SET_ID = /^NPWR\d{5}_\d{2}$/;
const MAX_TROPHIES = 128;
export const INTEGRITY_UNKNOWN = 4;
export const INTEGRITY_NAMES = ['clean', 'cheat', 'editor', 'both', 'unknown'];
// Why a result can never rank. A reason a newer client sends that this lobby does not know becomes `other`.
export const REASONS = ['save_cheats', 'save_editor', 'integrity_unknown', 'cheat_active', 'cheat_used', 'timing_unknown',
  'timing_implausible', 'other', 'party'];
const REASON_BIT = Object.fromEntries(REASONS.map((name, i) => [name, 1 << i]));
// Facts about a run that keep only its time off the boards.
export const TIME_FLAGS = ['skip_dialogue', 'implausible'];

export const TELEMETRY_FORMAT = 1;
// Wall-clock time from the native run start to its outcome on the host. A future meaning gets a new version.
export const TIMING_VERSION = 1;
export const BATCH_MAX = 20;
export const EVENT_RETENTION_MS = 90 * 24 * 3600 * 1000;
export const EVENT_MAX_AGE_MS = 14 * 24 * 3600 * 1000;
export const LATE_MS = 15 * 60 * 1000;
// Rates of an Agony or a challenge are shown only from this many concluded results.
export const HARDEST_MIN_SAMPLE = 20;
export const RUN_MS_MAX = 6 * 3600 * 1000;
const COUNT_MAX = 1_000_000;
// One run's deaths of one character: far above anything a 21-room run allows.
export const DEATHS_MAX = 999;
const HEALTH_DAYS = 30;
const PRUNE_ROWS = 500;

export const PIT_TELEMETRY_SCHEMA = [
  `CREATE TABLE IF NOT EXISTS pit_events (id TEXT PRIMARY KEY, account TEXT NOT NULL, received INTEGER NOT NULL,
     kind INTEGER NOT NULL, run TEXT NOT NULL, outcome INTEGER NOT NULL, mode INTEGER NOT NULL, humans INTEGER NOT NULL,
     guest TEXT NOT NULL, score INTEGER, depth INTEGER, rooms INTEGER, enemies INTEGER, elapsed_ms INTEGER, timing INTEGER NOT NULL,
     integrity INTEGER NOT NULL, eligible INTEGER NOT NULL, reasons INTEGER NOT NULL, agonies TEXT NOT NULL,
     challenges TEXT NOT NULL, build TEXT NOT NULL, late INTEGER NOT NULL, version TEXT NOT NULL, publish INTEGER NOT NULL)`,
  `CREATE UNIQUE INDEX IF NOT EXISTS pit_events_run ON pit_events (run) WHERE kind = 1`,
  `CREATE INDEX IF NOT EXISTS pit_events_received ON pit_events (received)`,
  `CREATE INDEX IF NOT EXISTS pit_events_account ON pit_events (account, received)`,
  `CREATE TABLE IF NOT EXISTS pit_totals (mode INTEGER NOT NULL, outcome INTEGER NOT NULL, eligible INTEGER NOT NULL,
     n INTEGER NOT NULL, rooms INTEGER NOT NULL, enemies INTEGER NOT NULL, play_ms INTEGER NOT NULL,
     PRIMARY KEY (mode, outcome, eligible))`,
  `CREATE TABLE IF NOT EXISTS pit_depths (depth INTEGER NOT NULL, outcome INTEGER NOT NULL, n INTEGER NOT NULL,
     PRIMARY KEY (depth, outcome))`,
  `CREATE TABLE IF NOT EXISTS pit_agony_totals (agony INTEGER NOT NULL, level INTEGER NOT NULL, runs INTEGER NOT NULL,
     clears INTEGER NOT NULL, defeats INTEGER NOT NULL, PRIMARY KEY (agony, level))`,
  `CREATE TABLE IF NOT EXISTS pit_challenge_totals (challenge INTEGER PRIMARY KEY, completed INTEGER NOT NULL,
     failed INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS pit_players (account TEXT PRIMARY KEY, first INTEGER NOT NULL, last INTEGER NOT NULL,
     solo INTEGER NOT NULL DEFAULT 0, local INTEGER NOT NULL DEFAULT 0, online INTEGER NOT NULL DEFAULT 0)`,
  `CREATE TABLE IF NOT EXISTS pit_duos_seen (a TEXT NOT NULL, b TEXT NOT NULL, first INTEGER NOT NULL, PRIMARY KEY (a, b))`,
  `CREATE TABLE IF NOT EXISTS pit_reason_totals (reason INTEGER PRIMARY KEY, n INTEGER NOT NULL)`,
  `CREATE TABLE IF NOT EXISTS pit_telemetry_health (day TEXT NOT NULL, key TEXT NOT NULL, n INTEGER NOT NULL,
     PRIMARY KEY (day, key))`,
  `CREATE TABLE IF NOT EXISTS pit_death_rooms (room INTEGER PRIMARY KEY, n INTEGER NOT NULL)`,
];

// Added with death tracking: older rows keep NULL (unknown) or 0 runs with deaths, never a backfilled count.
const ADDED_COLUMNS = {
  pit_events: [['deaths_kratos', 'INTEGER'], ['deaths_deimos', 'INTEGER'], ['deaths_guest', 'INTEGER'],
    ['revives', 'INTEGER']],
  pit_totals: [['death_runs', 'INTEGER NOT NULL DEFAULT 0'], ['deaths_kratos', 'INTEGER NOT NULL DEFAULT 0'],
    ['deaths_deimos', 'INTEGER NOT NULL DEFAULT 0'], ['revives', 'INTEGER NOT NULL DEFAULT 0']],
};

export function addColumns(sql, table, columns) {
  const have = new Set(sql.all(`PRAGMA table_info(${table})`).map((c) => c.name));
  for (const [name, type] of columns) {
    if (!have.has(name)) sql.run(`ALTER TABLE ${table} ADD COLUMN ${name} ${type}`);
  }
}

const HEX32 = /^[0-9a-f]{32}$/;
const VERSION = /^[0-9A-Za-z][0-9A-Za-z.+-]{0,15}$/;
const isObject = (v) => v !== null && typeof v === 'object' && !Array.isArray(v);
const isInt = (v, lo, hi) => Number.isSafeInteger(v) && v >= lo && v <= hi;
const optional = (v, check) => v === null || v === undefined || check(v);

class Refused extends Error {}
const refuse = (reason) => {
  throw new Refused(reason);
};

function readAgonies(list) {
  if (list === null || list === undefined) return null;
  if (!Array.isArray(list) || list.length > AGONY_IDS.length) refuse('malformed');
  const seen = new Set();
  const out = list.map((entry) => {
    const agony = AGONY_IDS.indexOf(entry?.id);
    if (!isObject(entry) || agony < 0 || seen.has(agony) || !isInt(entry.level, 1, AGONY_LEVEL_MAX)) refuse('malformed');
    seen.add(agony);
    return [agony, entry.level];
  });
  return out.sort((a, b) => a[0] - b[0]);
}

function readUpgrades(list) {
  if (list === null || list === undefined) return null;
  if (!Array.isArray(list) || list.length !== UPGRADE_MAX.length) refuse('malformed');
  return list.map((level, i) => {
    if (!isInt(level, 0, UPGRADE_MAX[i])) refuse('malformed');
    return level;
  });
}

function readChallenges(list) {
  if (list === null || list === undefined) return null;
  if (!Array.isArray(list) || list.length > ROOMS_MAX) refuse('malformed');
  return list.map((entry) => {
    const challenge = CHALLENGE_IDS.indexOf(entry?.id);
    const result = CHALLENGE_RESULTS.indexOf(entry?.result);
    if (!isObject(entry) || challenge < 0 || result < 0 || !REACHABLE_CHALLENGES.includes(entry.id)) refuse('malformed');
    return [challenge, result];
  });
}

// The integrity reasons every event carries, from its own flags: the client's `eligible` alone never makes one eligible.
function readIntegrity(raw) {
  if (!optional(raw.integrity, (v) => isInt(v, 0, 3))) refuse('malformed');
  if (!isInt(raw.attempt_flags ?? 0, 0, 0xff)) refuse('malformed');
  if (typeof raw.eligible !== 'boolean' || !Array.isArray(raw.ineligible) || raw.ineligible.length > REASONS.length * 2
    || !raw.ineligible.every((r) => typeof r === 'string' && r.length <= 32)) refuse('malformed');
  let reasons = 0;
  for (const name of raw.ineligible) reasons |= REASON_BIT[name] ?? REASON_BIT.other;
  const integrity = raw.integrity ?? INTEGRITY_UNKNOWN;
  if (integrity === INTEGRITY_UNKNOWN) reasons |= REASON_BIT.integrity_unknown;
  if (integrity & 1) reasons |= REASON_BIT.save_cheats;
  if (integrity & 2) reasons |= REASON_BIT.save_editor;
  if ((raw.attempt_flags ?? 0) & 1) reasons |= REASON_BIT.cheat_active;
  if ((raw.attempt_flags ?? 0) & 2) reasons |= REASON_BIT.cheat_used;
  if ((raw.attempt_flags ?? 0) & ~3) reasons |= REASON_BIT.other;
  if (!raw.eligible && reasons === 0) reasons |= REASON_BIT.other;
  return { integrity, reasons };
}

function readCommon(raw) {
  if (!isObject(raw)) refuse('malformed');
  if (typeof raw.id !== 'string' || !HEX32.test(raw.id)) refuse('bad_id');
  if (raw.format !== TELEMETRY_FORMAT) refuse('format');
  if (!isInt(raw.age_ms, 0, Number.MAX_SAFE_INTEGER)) refuse('malformed');
  if (raw.age_ms > EVENT_MAX_AGE_MS) refuse('expired');
  if (typeof raw.version !== 'string' || !VERSION.test(raw.version)) refuse('malformed');
  if (!optional(raw.share, (v) => typeof v === 'boolean') || !optional(raw.publish, (v) => typeof v === 'boolean')) refuse('malformed');
  if (raw.publish !== true) refuse('no_consent');
  return { id: raw.id, age: raw.age_ms, ...readIntegrity(raw) };
}

// One run result, checked field by field. A value the game could not read is null and stays unknown, never 0.
export function readRun(raw) {
  const common = readCommon(raw);
  if (typeof raw.run !== 'string' || !HEX32.test(raw.run)) refuse('malformed');
  const outcome = RUN_OUTCOMES.indexOf(raw.outcome);
  const mode = MODES.indexOf(raw.mode ?? 'unknown');
  const role = ROLES.indexOf(raw.role ?? 'none');
  if (outcome < 0 || mode < 0 || role < 0) refuse('malformed');
  if (!PIT_BUILDS.includes(raw.build)) refuse('build');
  if (!optional(raw.humans, (v) => isInt(v, 1, 2))) refuse('malformed');
  if ((mode === MODES.indexOf('solo') && raw.humans === 2) || (mode >= MODES.indexOf('local_coop') && raw.humans === 1)) {
    refuse('malformed');
  }
  if ((mode === MODES.indexOf('online_coop')) !== (role === ROLES.indexOf('host'))) refuse('malformed');
  if (!optional(raw.score, (v) => isInt(v, 0, SCORE_MAX)) || !optional(raw.best_score, (v) => isInt(v, 0, SCORE_MAX))) {
    refuse('malformed');
  }
  if (raw.score !== null && raw.score !== undefined && raw.best_score !== null && raw.best_score !== undefined
    && raw.best_score < raw.score) refuse('malformed');
  for (const field of ['depth', 'rooms_entered', 'rooms_cleared']) {
    if (!optional(raw[field], (v) => isInt(v, 0, ROOMS_MAX))) refuse('malformed');
  }
  if (Number.isInteger(raw.rooms_cleared) && Number.isInteger(raw.rooms_entered) && raw.rooms_cleared > raw.rooms_entered) {
    refuse('malformed');
  }
  if (outcome === 0 && raw.depth !== null && raw.depth !== undefined && raw.depth !== ROOMS_MAX) refuse('malformed');
  for (const field of ['enemies', 'special_enemies', 'deaths', 'agony_changes']) {
    if (!optional(raw[field], (v) => isInt(v, 0, COUNT_MAX))) refuse('malformed');
  }
  if (!optional(raw.elapsed_ms, (v) => isInt(v, 0, RUN_MS_MAX))) refuse('malformed');
  if (raw.timing !== undefined && raw.timing !== null && !isInt(raw.timing, 1, 0xffff)) refuse('malformed');
  if (!optional(raw.time_flags, (v) => Array.isArray(v) && v.length <= 8 && v.every((f) => typeof f === 'string' && f.length <= 32))) {
    refuse('malformed');
  }
  const agonies = readAgonies(raw.agonies);
  const initial = readAgonies(raw.initial_agonies);
  const challenges = readChallenges(raw.challenges);
  const upgrades = readUpgrades(raw.upgrades);
  const initialUpgrades = readUpgrades(raw.initial_upgrades);
  if (upgrades && initialUpgrades && upgrades.some((level, i) => level < initialUpgrades[i])) refuse('malformed');
  const deaths = readDeaths(raw, mode, outcome);
  let { reasons } = common;
  const clear = outcome === 0;
  if (clear && (raw.elapsed_ms === null || raw.elapsed_ms === undefined || raw.timing !== TIMING_VERSION)) {
    reasons |= REASON_BIT.timing_unknown;
  }
  return {
    id: common.id, age: common.age,
    row: {
      kind: GAME_KINDS.run, run: raw.run, outcome, mode, role, humans: raw.humans ?? 0, build: raw.build,
      score: raw.score ?? null, best_score: raw.best_score ?? null, depth: raw.depth ?? null, rooms: raw.rooms_cleared ?? null,
      entered: raw.rooms_entered ?? null, enemies: raw.enemies ?? null, elapsed_ms: raw.elapsed_ms ?? null,
      timing: raw.timing ?? 0, time_flags: [...new Set(raw.time_flags ?? [])],
      integrity: common.integrity, reasons, eligible: reasons === 0 ? 1 : 0, agonies, initial, challenges, upgrades, initial_upgrades: initialUpgrades,
      late: common.age > LATE_MS ? 1 : 0, version: raw.version, publish: 1, share: raw.share === true ? 1 : 0,
      deaths: deaths && !deaths.partial ? deaths : null,
    },
  };
}

// player_deaths (a newer client; older lobbies ignore the key): the game's own death events per character, the online guest's
// share of Deimos's, revives, and deaths by rooms cleared. Absent or null: not observed, which is never zero.
function readDeaths(raw, mode, outcome) {
  const d = raw.player_deaths;
  if (d === null || d === undefined) return null;
  if (!isObject(d)) refuse('malformed');
  const count = (v) => isInt(v, 0, DEATHS_MAX);
  if (!count(d.kratos) || !count(d.deimos)) refuse('malformed');
  if (mode === MODES.indexOf('solo') && d.deimos !== 0) refuse('malformed');
  const online = mode === MODES.indexOf('online_coop');
  if (online ? !optional(d.guest, (v) => count(v) && v <= d.deimos) : !optional(d.guest, (v) => v === null)) refuse('malformed');
  const revives = d.revives ?? { kratos: 0, deimos: 0 };
  if (!isObject(revives) || !count(revives.kratos) || !count(revives.deimos) || revives.kratos > d.kratos
    || revives.deimos > d.deimos) refuse('malformed');
  const rooms = d.rooms ?? [];
  if (!Array.isArray(rooms) || rooms.length > ROOMS_MAX + 1) refuse('malformed');
  const seen = new Set();
  let total = 0;
  const byRoom = rooms.map((entry) => {
    if (!Array.isArray(entry) || entry.length !== 2 || !isInt(entry[0], 0, ROOMS_MAX) || !isInt(entry[1], 1, 2 * DEATHS_MAX)
      || seen.has(entry[0])) refuse('malformed');
    seen.add(entry[0]);
    total += entry[1];
    return [entry[0], entry[1]];
  });
  if (total !== d.kratos + d.deimos) refuse('malformed');
  if (!optional(d.partial, (v) => typeof v === 'boolean')) refuse('malformed');
  if (d.partial === true && outcome !== RUN_OUTCOMES.indexOf('interrupted')) refuse('malformed');
  return { kratos: d.kratos, deimos: d.deimos, guest: online ? d.guest ?? null : null, revives: revives.kratos + revives.deimos,
    rooms: byRoom, partial: d.partial === true };
}

export function readGameEvent(raw) {
  const kind = GAME_KINDS[raw?.kind];
  if (kind === undefined) refuse('malformed');
  if (kind === GAME_KINDS.run) return readRun(raw);
  const { id, age, reasons, integrity } = readCommon(raw);
  const row = { kind, reasons, integrity, late: age > LATE_MS ? 1 : 0, version: raw.version };
  if (typeof raw.np !== 'string' || !TROPHY_SET_ID.test(raw.np)) refuse('malformed');
  if (kind === GAME_KINDS.trophy_set) {
    if (!isInt(raw.trophies, 1, MAX_TROPHIES)) refuse('malformed');
    return { id, age, row: { ...row, np: raw.np } };
  }
  const grade = TROPHY_GRADES.indexOf(raw.grade ?? 'unknown');
  if (grade < 0 || !isInt(raw.trophy, 0, MAX_TROPHIES - 1)) refuse('malformed');
  return { id, age, row: { ...row, np: raw.np, trophy: raw.trophy, grade } };
}

export const reasonNames = (bits) => REASONS.filter((_, i) => bits & (1 << i));
export const reasonBit = (name) => REASON_BIT[name];
const day = (ms) => new Date(ms).toISOString().slice(0, 10);
const ordered = (a, b) => (a < b ? [a, b] : [b, a]);

export class PitTelemetry {
  // sessions (pit_sessions.js) witnesses online co-op runs; leaderboards (leaderboards.js) ranks what may be published.
  constructor(sql, now, sessions, leaderboards) {
    this.sql = sql;
    this.now = now;
    this.sessions = sessions;
    this.leaderboards = leaderboards;
    for (const statement of PIT_TELEMETRY_SCHEMA) sql.run(statement);
    for (const [table, columns] of Object.entries(ADDED_COLUMNS)) addColumns(sql, table, columns);
  }

  // Each event on its own: accepted, a duplicate of one already stored (acknowledged, so the client forgets it), or
  // refused with a reason (the client drops it: it would be refused again).
  report(account, events) {
    const results = [];
    const health = new Map([['received', events.length]]);
    const count = (key) => health.set(key, (health.get(key) ?? 0) + 1);
    for (const raw of events) {
      let event;
      try {
        event = readGameEvent(raw);
      } catch (error) {
        if (!(error instanceof Refused)) throw error;
        const id = isObject(raw) && typeof raw.id === 'string' && HEX32.test(raw.id) ? raw.id : null;
        results.push({ id, status: 'rejected', reason: error.message });
        count('rejected');
        count(`reject:${error.message}`);
        continue;
      }
      const stored = this.sql.transaction(() => this.store(account, event));
      results.push({ id: event.id, status: stored === 'accepted' ? 'accepted' : stored === 'duplicate' ? 'duplicate' : 'rejected',
        ...(stored !== 'accepted' && stored !== 'duplicate' ? { reason: stored } : {}) });
      count(stored === 'accepted' || stored === 'duplicate' ? stored : 'rejected');
      if (stored === 'accepted') {
        count(`version:${event.row.version}`);
        if (event.row.late) count('late');
        if (event.row.kind === GAME_KINDS.run) count(event.row.eligible ? 'run:eligible' : 'run:ineligible');
      } else if (stored !== 'duplicate') count(`reject:${stored}`);
    }
    const today = day(this.now());
    for (const [key, n] of health) {
      this.sql.run(`INSERT INTO pit_telemetry_health (day, key, n) VALUES (?, ?, ?)
        ON CONFLICT(day, key) DO UPDATE SET n = n + excluded.n`, today, key, n);
    }
    return results;
  }

  noteRefused(reason) {
    this.noteHealth(`reject:${reason}`);
  }

  noteHealth(key) {
    this.sql.run(`INSERT INTO pit_telemetry_health (day, key, n) VALUES (?, ?, 1)
      ON CONFLICT(day, key) DO UPDATE SET n = n + 1`, day(this.now()), key);
  }

  store(account, { id, age, row }) {
    const now = this.now();
    if (this.sql.get('SELECT 1 AS x FROM pit_events WHERE id = ?', id)) return 'duplicate';
    if (row.kind !== GAME_KINDS.run) return this.leaderboards.storeGame(account, { id, row }, now) ? 'accepted' : 'duplicate';
    // A bound run is the bound host's alone: nobody else can report it first.
    const bound = this.sessions.hostOf(row.run);
    if (bound !== null && bound !== account) return 'not_host';
    if (this.sql.get('SELECT 1 AS x FROM pit_events WHERE run = ? AND kind = 1', row.run)) return 'duplicate_run';
    let guest = '';
    let party = null;
    if (row.mode === MODES.indexOf('online_coop')) {
      party = this.sessions.participants(row.run, account, now - age, row.elapsed_ms);
      if (party) guest = party.guest;
      else row.reasons |= REASON_BIT.party;
      row.eligible = row.reasons === 0 ? 1 : 0;
    }
    const d = row.deaths;
    this.sql.run(`INSERT INTO pit_events (id, account, received, kind, run, outcome, mode, humans, guest, score, depth, rooms,
      enemies, elapsed_ms, timing, integrity, eligible, reasons, agonies, challenges, build, late, version, publish,
      deaths_kratos, deaths_deimos, deaths_guest, revives)
      VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)`, id, account, now, row.run, row.outcome,
    row.mode, row.humans, guest, row.score, row.depth, row.rooms, row.enemies, row.elapsed_ms, row.timing, row.integrity,
    row.eligible, row.reasons, JSON.stringify(row.agonies), JSON.stringify(row.challenges), row.build, row.late, row.version,
    row.publish, d?.kratos ?? null, d?.deimos ?? null, d?.guest ?? null, d?.revives ?? null);
    this.storeStatistics(account, row, party, now);
    this.leaderboards.noteRun(account, { ...row, id }, party, now);
    return 'accepted';
  }

  // Community totals count each run once, whoever took part; players are counted per account.
  storeStatistics(account, row, party, now) {
    const rooms = row.rooms ?? 0;
    const enemies = row.enemies ?? 0;
    const playMs = row.elapsed_ms ?? 0;
    const d = row.deaths;
    this.sql.run(`INSERT INTO pit_totals (mode, outcome, eligible, n, rooms, enemies, play_ms, death_runs, deaths_kratos,
      deaths_deimos, revives) VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?)
      ON CONFLICT(mode, outcome, eligible) DO UPDATE SET n = n + 1, rooms = rooms + excluded.rooms,
      enemies = enemies + excluded.enemies, play_ms = play_ms + excluded.play_ms, death_runs = death_runs + excluded.death_runs,
      deaths_kratos = deaths_kratos + excluded.deaths_kratos, deaths_deimos = deaths_deimos + excluded.deaths_deimos,
      revives = revives + excluded.revives`, row.mode, row.outcome, row.eligible, rooms, enemies, playMs, d ? 1 : 0, d?.kratos ?? 0,
    d?.deimos ?? 0, d?.revives ?? 0);
    for (const [room, n] of d?.rooms ?? []) {
      this.sql.run(`INSERT INTO pit_death_rooms (room, n) VALUES (?, ?) ON CONFLICT(room) DO UPDATE SET n = n + excluded.n`, room, n);
    }
    if (row.depth !== null) {
      this.sql.run(`INSERT INTO pit_depths (depth, outcome, n) VALUES (?, ?, 1)
        ON CONFLICT(depth, outcome) DO UPDATE SET n = n + 1`, row.depth, row.outcome);
    }
    const concluded = row.outcome === 0 || row.outcome === 1;
    for (const [agony, level] of row.agonies ?? []) {
      this.sql.run(`INSERT INTO pit_agony_totals (agony, level, runs, clears, defeats) VALUES (?, ?, 1, ?, ?)
        ON CONFLICT(agony, level) DO UPDATE SET runs = runs + 1, clears = clears + excluded.clears,
        defeats = defeats + excluded.defeats`, agony, level, row.outcome === 0 ? 1 : 0, concluded && row.outcome === 1 ? 1 : 0);
    }
    for (const [challenge, result] of row.challenges ?? []) {
      this.sql.run(`INSERT INTO pit_challenge_totals (challenge, completed, failed) VALUES (?, ?, ?)
        ON CONFLICT(challenge) DO UPDATE SET completed = completed + excluded.completed, failed = failed + excluded.failed`,
      challenge, result === 0 ? 1 : 0, result === 1 ? 1 : 0);
    }
    for (let bit = 0; bit < REASONS.length; bit++) {
      if (row.reasons & (1 << bit)) {
        this.sql.run('INSERT INTO pit_reason_totals (reason, n) VALUES (?, 1) ON CONFLICT(reason) DO UPDATE SET n = n + 1', bit);
      }
    }
    const kinds = { solo: row.mode === 1 ? 1 : 0, local: row.mode === 2 ? 1 : 0, online: row.mode === 3 ? 1 : 0 };
    const seen = (who) => this.sql.run(`INSERT INTO pit_players (account, first, last, solo, local, online) VALUES (?, ?, ?, ?, ?, ?)
      ON CONFLICT(account) DO UPDATE SET last = excluded.last, solo = MAX(solo, excluded.solo), local = MAX(local, excluded.local),
      online = MAX(online, excluded.online)`, who, now, now, kinds.solo, kinds.local, kinds.online);
    seen(account);
    if (party?.guest) {
      seen(party.guest);
      const [a, b] = ordered(account, party.guest);
      this.sql.run('INSERT OR IGNORE INTO pit_duos_seen (a, b, first) VALUES (?, ?, ?)', a, b, now);
    }
  }

  prune() {
    const before = this.now() - EVENT_RETENTION_MS;
    this.sql.run(`DELETE FROM pit_events WHERE rowid IN (SELECT rowid FROM pit_events WHERE received < ? LIMIT ${PRUNE_ROWS})`,
      before);
    this.sql.run('DELETE FROM pit_telemetry_health WHERE day < ?', day(this.now() - HEALTH_DAYS * 24 * 3600 * 1000));
  }

  health() {
    const rows = this.sql.all('SELECT key, SUM(n) AS n FROM pit_telemetry_health GROUP BY key');
    const by = Object.fromEntries(rows.map((r) => [r.key, r.n]));
    const pick = (prefix) => Object.fromEntries(rows.filter((r) => r.key.startsWith(prefix))
      .map((r) => [r.key.slice(prefix.length), r.n]).sort((a, b) => b[1] - a[1]));
    return { days: HEALTH_DAYS, received: by.received ?? 0, accepted: by.accepted ?? 0, duplicates: by.duplicate ?? 0,
      rejected: by.rejected ?? 0, late: by.late ?? 0, eligible: by['run:eligible'] ?? 0, ineligible: by['run:ineligible'] ?? 0,
      reasons: pick('reject:'), versions: pick('version:'), errors: pick('error:'),
      last_event: this.sql.get('SELECT MAX(received) AS t FROM pit_events').t ?? null };
  }

  // Community figures from the incremental totals: every run once, whoever played it.
  community() {
    const totals = this.sql.all(`SELECT mode, outcome, eligible, n, rooms, enemies, play_ms, death_runs, deaths_kratos, deaths_deimos,
      revives FROM pit_totals`);
    const sum = (filter, field = 'n') => totals.filter(filter).reduce((n, r) => n + r[field], 0);
    const runs = sum(() => true);
    const outcome = (name) => sum((r) => r.outcome === RUN_OUTCOMES.indexOf(name));
    const players = this.sql.get(`SELECT COUNT(*) AS n, COALESCE(SUM(solo), 0) AS solo, COALESCE(SUM(local) + SUM(online), 0) AS coop
      FROM pit_players`);
    const coopPlayers = this.sql.get('SELECT COUNT(*) AS n FROM pit_players WHERE local = 1 OR online = 1').n;
    const depths = this.sql.all('SELECT depth, outcome, n FROM pit_depths ORDER BY depth');
    const defeatRoom = depths.filter((d) => d.outcome === 1).sort((a, b) => b.n - a.n || a.depth - b.depth)[0] ?? null;
    const distribution = [];
    for (const d of depths) {
      const at = distribution.find((x) => x.depth === d.depth) ?? distribution[distribution.push({ depth: d.depth, runs: 0 }) - 1];
      at.runs += d.n;
    }
    const agonies = this.sql.all('SELECT agony, level, runs, clears, defeats FROM pit_agony_totals');
    const perAgony = AGONY_IDS.map((id, agony) => {
      const rows = agonies.filter((r) => r.agony === agony);
      const run = rows.reduce((n, r) => n + r.runs, 0);
      const clears = rows.reduce((n, r) => n + r.clears, 0);
      const defeats = rows.reduce((n, r) => n + r.defeats, 0);
      return { agony: id, runs: run, clears, defeats, clear_rate: clears + defeats >= HARDEST_MIN_SAMPLE ? clears / (clears + defeats) : null };
    });
    const challenges = this.sql.all('SELECT challenge, completed, failed FROM pit_challenge_totals').map((r) => ({
      challenge: CHALLENGE_IDS[r.challenge], attempts: r.completed + r.failed, completed: r.completed, failed: r.failed,
      success_rate: r.completed + r.failed >= HARDEST_MIN_SAMPLE ? r.completed / (r.completed + r.failed) : null,
    })).filter((c) => c.challenge);
    const clears = outcome('clear');
    const defeats = outcome('defeat');
    const deathRuns = sum(() => true, 'death_runs');
    const known = (field) => (deathRuns > 0 ? sum(() => true, field) : null);
    return {
      // Deaths only from runs that observed them (newer clients); null until one did, never zero for older runs.
      death_runs: deathRuns, deaths: deathRuns > 0 ? known('deaths_kratos') + known('deaths_deimos') : null,
      kratos_deaths: known('deaths_kratos'), deimos_deaths: known('deaths_deimos'), revives: known('revives'),
      death_rooms: this.sql.all('SELECT room, n FROM pit_death_rooms ORDER BY room').map((r) => ({ rooms_cleared: r.room, deaths: r.n })),
      runs, solo_runs: sum((r) => r.mode === 1), local_runs: sum((r) => r.mode === 2), online_runs: sum((r) => r.mode === 3),
      clears, defeats, quits: outcome('quit'), cash_outs: outcome('cash_out'), interrupted: outcome('interrupted'),
      unknown: outcome('unknown'),
      // Concluded runs only: clears / (clears + defeats). Quit, interrupted and unknown runs are counted apart.
      win_rate: clears + defeats > 0 ? clears / (clears + defeats) : null,
      rooms_cleared: sum(() => true, 'rooms'), enemies_defeated: sum(() => true, 'enemies'), play_ms: sum(() => true, 'play_ms'),
      eligible_runs: sum((r) => r.eligible === 1),
      participants: players.n, solo_players: players.solo, coop_players: coopPlayers,
      duos: this.sql.get('SELECT COUNT(*) AS n FROM pit_duos_seen').n,
      depths: distribution, most_common_defeat_room: defeatRoom?.depth ?? null,
      agonies: perAgony, challenges, min_sample: HARDEST_MIN_SAMPLE,
      reasons: Object.fromEntries(REASONS.map((name, bit) => [name, this.sql.get('SELECT n FROM pit_reason_totals WHERE reason = ?', bit)?.n ?? 0])),
    };
  }
}
