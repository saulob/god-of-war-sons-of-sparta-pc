// Public Leaderboards (docs/ONLINE.md, Leaderboards): built only from results their players published, that is results
// recorded with Online Play on after the Leaderboards notice was confirmed and with Leaderboard Participation on. A run
// ranks only when its own integrity reasons are empty; the client's `eligible` alone never decides.
import { AGONY_IDS, CHALLENGE_IDS, CLEAR_UPGRADES, REACHABLE_CHALLENGES, ROOMS_MAX } from './pit_data.js';
import { addColumns, GAME_KINDS, MODES, REASONS, RUN_OUTCOMES, TIMING_VERSION, TROPHY_GRADES } from './pit_telemetry.js';
import { idsMask, maskIds, readCollection, unionMask } from './trophy_collection.js';

// 1: Players, The Pit, Trophies, Community and My Records with Participation and the trophy collection.
export const LEADERBOARDS_FORMAT = 1;
export const NOT_PARTICIPATING = 'not_participating';
export const SEARCH_CHARS = 16;
export const TROPHY_SET = /^NPWR\d{5}_\d{2}$/;
export const PAGE_SIZE = 20;
export const MAX_PAGES = 1000;
export const RANKING_TTL_MS = 60_000;
export const RANKING_FRESH_MS = 5_000;
export const RANKING_CACHE_KEYS = 64;
export const SUMMARY_TTL_MS = 30_000;
export const COMMUNITY_TTL_MS = 60_000;
const WEEK_RETENTION = 12;
const MONTH_RETENTION = 13;
const PRUNE_ROWS = 500;
const DAY_MS = 24 * 3600 * 1000;

export const PERIOD_NAMES = ['week', 'month', 'all'];
export const RANKED_MODES = ['solo', 'local_coop', 'online_coop'];
export const SCOPES = ['global', 'friends'];
// Boards over lb_pit (one row per period, account and mode); `metric` is a column or an expression of it.
export const BOARDS = {
  runs_played: { table: 'lb_pit', mode: 'optional', sum: 'runs' },
  runs_cleared: { table: 'lb_pit', mode: 'optional', sum: 'clears' },
  rooms_cleared: { table: 'lb_pit', mode: 'optional', sum: 'rooms' },
  solo_runs: { table: 'lb_pit', mode: 'fixed', fixed: 'solo', sum: 'runs' },
  local_runs: { table: 'lb_pit', mode: 'fixed', fixed: 'local_coop', sum: 'runs' },
  online_runs: { table: 'lb_pit', mode: 'fixed', fixed: 'online_coop', sum: 'runs' },
  enemies_defeated: { table: 'lb_pit', mode: 'optional', sum: 'enemies' },
  time_played: { table: 'lb_pit', mode: 'optional', sum: 'play_ms' },
  highest_score: { table: 'lb_pit', mode: 'optional', best: 'best_score' },
  deepest_run: { table: 'lb_pit', mode: 'optional', best: 'best_depth' },
  most_clears: { table: 'lb_pit', mode: 'optional', sum: 'clears' },
  most_defeats: { table: 'lb_pit', mode: 'optional', sum: 'defeats' },
  // Only runs whose deaths were observed count: an account with none of them has no Deaths at all.
  most_deaths: { table: 'lb_pit', mode: 'optional', sum: 'deaths', known: 'death_runs' },
  fastest_clear: { table: 'lb_pit_fastest', mode: 'required', exact: true },
  most_agonies: { table: 'lb_pit', mode: 'optional', best: 'best_agonies' },
  agony_mastery: { table: 'lb_pit_agony', mode: 'none' },
  challenges_completed: { table: 'lb_pit_challenge', mode: 'none' },
  best_duo: { table: 'lb_pit_duo', mode: 'none' },
  trophy_hunters: { table: 'lb_trophy_hunters', mode: 'none' },
  trophy_collection: { table: 'lb_trophy_sync', mode: 'none' },
};
// What a player is told about a result that did not rank, or ranked without its time.
export const NOTES = ['cheats', 'editor', 'integrity_unknown', 'party', 'other', 'time_version', 'time_unverified'];

const BIT = Object.fromEntries(REASONS.map((name, i) => [name, 1 << i]));
const TIME_BITS = BIT.timing_unknown | BIT.timing_implausible;
const ONLINE_COOP = MODES.indexOf('online_coop');
const CLEAR = RUN_OUTCOMES.indexOf('clear');

export const LEADERBOARDS_SCHEMA = [
  `CREATE TABLE IF NOT EXISTS lb_pit (period TEXT NOT NULL, account TEXT NOT NULL, mode INTEGER NOT NULL,
     runs INTEGER NOT NULL, clears INTEGER NOT NULL, defeats INTEGER NOT NULL, rooms INTEGER NOT NULL, enemies INTEGER NOT NULL,
     play_ms INTEGER NOT NULL, best_score INTEGER, score_at INTEGER, score_config TEXT, best_depth INTEGER, depth_at INTEGER,
     best_agonies INTEGER, agonies_at INTEGER, agonies_config TEXT, last_at INTEGER NOT NULL, clear_at INTEGER,
     PRIMARY KEY (period, mode, account))`,
  `CREATE INDEX IF NOT EXISTS lb_pit_account ON lb_pit (account, period)`,
  `CREATE TABLE IF NOT EXISTS lb_pit_fastest (period TEXT NOT NULL, account TEXT NOT NULL, mode INTEGER NOT NULL,
     config TEXT NOT NULL, best_ms INTEGER NOT NULL, at INTEGER NOT NULL, score INTEGER,
     PRIMARY KEY (period, mode, config, account))`,
  `CREATE TABLE IF NOT EXISTS lb_pit_agony (period TEXT NOT NULL, account TEXT NOT NULL, agony INTEGER NOT NULL,
     best_level INTEGER NOT NULL, at INTEGER NOT NULL, PRIMARY KEY (period, account, agony))`,
  `CREATE TABLE IF NOT EXISTS lb_pit_challenge (period TEXT NOT NULL, account TEXT NOT NULL, challenge INTEGER NOT NULL,
     completed INTEGER NOT NULL, at INTEGER NOT NULL, PRIMARY KEY (period, account, challenge))`,
  `CREATE TABLE IF NOT EXISTS lb_pit_duo (period TEXT NOT NULL, a TEXT NOT NULL, b TEXT NOT NULL, runs INTEGER NOT NULL,
     clears INTEGER NOT NULL, best_score INTEGER, best_depth INTEGER, at INTEGER NOT NULL, PRIMARY KEY (period, a, b))`,
  `CREATE TABLE IF NOT EXISTS lb_notes (account TEXT NOT NULL, note INTEGER NOT NULL, n INTEGER NOT NULL,
     last_at INTEGER NOT NULL, PRIMARY KEY (account, note))`,
  `CREATE TABLE IF NOT EXISTS lb_events (id TEXT PRIMARY KEY, account TEXT NOT NULL, received INTEGER NOT NULL)`,
  `CREATE INDEX IF NOT EXISTS lb_events_received ON lb_events (received)`,
  `CREATE TABLE IF NOT EXISTS lb_trophy_sync (np TEXT NOT NULL, account TEXT NOT NULL, total INTEGER NOT NULL, mask TEXT NOT NULL,
     count INTEGER NOT NULL, platinum INTEGER NOT NULL, gold INTEGER NOT NULL, silver INTEGER NOT NULL, bronze INTEGER NOT NULL,
     times TEXT NOT NULL, integrity INTEGER, reached INTEGER NOT NULL, synced INTEGER NOT NULL, PRIMARY KEY (np, account))`,
  `CREATE TABLE IF NOT EXISTS lb_trophy_grades (np TEXT NOT NULL, trophy INTEGER NOT NULL, grade INTEGER NOT NULL,
     PRIMARY KEY (np, trophy))`,
  `CREATE TABLE IF NOT EXISTS lb_trophies (np TEXT NOT NULL, account TEXT NOT NULL, trophy INTEGER NOT NULL,
     grade INTEGER NOT NULL, at INTEGER NOT NULL, PRIMARY KEY (np, account, trophy))`,
  `CREATE TABLE IF NOT EXISTS lb_trophy_hunters (period TEXT NOT NULL, np TEXT NOT NULL, account TEXT NOT NULL,
     platinum INTEGER NOT NULL, gold INTEGER NOT NULL, silver INTEGER NOT NULL, bronze INTEGER NOT NULL,
     total INTEGER NOT NULL, last_at INTEGER NOT NULL, PRIMARY KEY (period, np, account))`,
  `CREATE INDEX IF NOT EXISTS lb_trophy_hunters_account ON lb_trophy_hunters (account, period)`,
  `CREATE TABLE IF NOT EXISTS lb_participation (account TEXT PRIMARY KEY, visible INTEGER NOT NULL, changed INTEGER NOT NULL)`,
];

// lb_pit.deaths sums the deaths of runs in lb_pit.death_runs; runs from before death tracking add to neither.
const LB_PIT_DEATH_COLUMNS = [['deaths', 'INTEGER NOT NULL DEFAULT 0'], ['death_runs', 'INTEGER NOT NULL DEFAULT 0']];

// The deaths a run gives `account`: the whole run's for its only owner (solo, local co-op), Kratos's for an online host, and
// for the online guest the Deimos deaths while it controlled Deimos. Null when the run did not observe them.
export function deathsOf(row, guest) {
  const d = row.deaths;
  if (!d) return null;
  if (row.mode === MODES.indexOf('online_coop')) return guest ? d.guest : d.kratos;
  return d.kratos + d.deimos;
}

export const LEADERBOARDS_TABLES = ['lb_pit', 'lb_pit_fastest', 'lb_pit_agony', 'lb_pit_challenge', 'lb_pit_duo', 'lb_notes',
  'lb_events', 'lb_trophy_sync', 'lb_trophy_grades', 'lb_trophies', 'lb_trophy_hunters', 'lb_participation'];
const HIDDEN = 'SELECT account FROM lb_participation WHERE visible = 0';
// One query per table: the Durable Object's SQLite refuses a compound SELECT of more than 5 terms.
const RANKED_ACCOUNTS = [
  `SELECT DISTINCT account FROM lb_pit WHERE period = 'all'`,
  `SELECT DISTINCT account FROM lb_trophy_hunters WHERE period = 'all'`,
  'SELECT DISTINCT account FROM lb_trophy_sync WHERE count > 0',
];
const PERIOD_TABLES = ['lb_pit', 'lb_pit_fastest', 'lb_pit_agony', 'lb_pit_challenge', 'lb_pit_duo', 'lb_trophy_hunters'];

const isoDay = (ms) => new Date(ms).toISOString().slice(0, 10);

// Weeks start on Monday 00:00 UTC and months on the 1st at 00:00 UTC, by the lobby's clock when the result arrived.
export function periodOf(name, ms) {
  const d = new Date(ms);
  if (name === 'week') {
    const start = Date.UTC(d.getUTCFullYear(), d.getUTCMonth(), d.getUTCDate() - ((d.getUTCDay() + 6) % 7));
    return { key: `w${isoDay(start)}`, start, end: start + 7 * DAY_MS };
  }
  if (name === 'month') {
    const start = Date.UTC(d.getUTCFullYear(), d.getUTCMonth(), 1);
    return { key: `m${isoDay(start).slice(0, 7)}`, start, end: Date.UTC(d.getUTCFullYear(), d.getUTCMonth() + 1, 1) };
  }
  return { key: 'all', start: null, end: null };
}

const periodKeys = (ms) => PERIOD_NAMES.map((name) => periodOf(name, ms).key);

class Refused extends Error {
  constructor(detail) {
    super(detail);
    this.code = 'bad_request';
  }
}

const challengeIndex = (value) => {
  const index = pick(value, REACHABLE_CHALLENGES);
  return index < 0 ? -1 : CHALLENGE_IDS.indexOf(REACHABLE_CHALLENGES[index]);
};
const pick = (value, list) => {
  const v = value ?? 'all';
  if (v === 'all') return -1;
  const index = list.indexOf(v);
  if (index < 0) throw new Refused('filters');
  return index;
};

// The Agony configuration a time is compared within: every Agony at its final level, in the game's order. "" is none.
export const configKey = (agonies) => (agonies ?? []).map(([agony, level]) => `${AGONY_IDS[agony]}:${level}`).join(',');
// What a time is compared within also holds the permanent upgrades that change how fast a run can be cleared: "base" when
// none of them is owned, else "upgraded". A time without the levels read is never ranked.
export const UPGRADE_TIERS = ['base', 'upgraded'];
export const upgradeTier = (row) => {
  if (!row.upgrades) return null;
  const bought = CLEAR_UPGRADES.some((i) => row.upgrades[i] > 0 || (row.initial_upgrades?.[i] ?? 0) > 0);
  return bought ? 'upgraded' : 'base';
};
export const timeConfigKey = (row) => {
  const tier = upgradeTier(row);
  return tier === null ? null : `${tier};${configKey(row.agonies)}`;
};
const CONFIG = new RegExp(`^(?:(?:${UPGRADE_TIERS.join('|')});)?(?:(?:${AGONY_IDS.join('|')}):[1-9](?:,(?=.)|$))*$`);
const withTier = (config) => (config.includes(';') ? config : `base;${config}`);

// A rankings request, checked field by field. Filters a board cannot compare fairly are refused rather than guessed.
export function readQuery(msg) {
  const board = BOARDS[msg.board];
  if (typeof msg.board !== 'string' || !board) throw new Refused('board');
  if (!PERIOD_NAMES.includes(msg.period ?? 'all')) throw new Refused('filters');
  const scope = msg.scope ?? 'global';
  if (!SCOPES.includes(scope)) throw new Refused('filters');
  const page = msg.page ?? 0;
  if (!Number.isInteger(page) || page < 0 || page >= MAX_PAGES) throw new Refused('page');
  if (msg.find_me !== undefined && typeof msg.find_me !== 'boolean') throw new Refused('find_me');
  if (msg.search !== undefined && (typeof msg.search !== 'string' || Array.from(msg.search).length > SEARCH_CHARS)) {
    throw new Refused('search');
  }
  const trophies = board.table === 'lb_trophy_hunters' || board.table === 'lb_trophy_sync';
  if (trophies && (typeof msg.np !== 'string' || !TROPHY_SET.test(msg.np))) throw new Refused('np');
  const mode = (() => {
    if (board.mode === 'fixed') return MODES.indexOf(board.fixed);
    if (board.mode === 'none') return -1;
    const index = pick(msg.mode, RANKED_MODES);
    return index < 0 ? -1 : MODES.indexOf(RANKED_MODES[index]);
  })();
  const q = { board: msg.board, period: msg.period ?? 'all', scope, page, findMe: msg.find_me === true, mode,
    agony: board.table === 'lb_pit_agony' ? pick(msg.agony, AGONY_IDS) : -1,
    challenge: board.table === 'lb_pit_challenge' ? challengeIndex(msg.challenge) : -1, config: null };
  if (board.mode === 'required' && q.mode < 0) throw new Refused('filters');
  if (board.exact) {
    if (typeof msg.config !== 'string' || msg.config.length > 160 || !CONFIG.test(msg.config)) throw new Refused('filters');
    q.config = withTier(msg.config);
  }
  if (trophies) q.np = msg.np;
  q.search = (msg.search ?? '').replace(/[\u0000-\u001f\u007f]/g, '').trim();
  return q;
}

const queryKey = (q, period) => [q.board, period, q.mode, q.agony, q.challenge, q.config ?? '', q.np ?? ''].join('|');

// Ties: the earlier result ranks first, then the account, so the order never changes between two reads.
const byAccount = (a, b) => (a.account < b.account ? -1 : a.account > b.account ? 1 : 0);
const RANKINGS = {
  count: (a, b) => b.value - a.value || a.reached - b.reached || byAccount(a, b),
  fastest: (a, b) => a.value - b.value || a.reached - b.reached || byAccount(a, b),
  trophies: (a, b) => b.total - a.total || b.platinum - a.platinum || b.gold - a.gold || b.silver - a.silver
    || a.reached - b.reached || byAccount(a, b),
  duo: (a, b) => (b.score ?? -1) - (a.score ?? -1) || (b.depth ?? -1) - (a.depth ?? -1) || b.clears - a.clears
    || a.reached - b.reached || byAccount(a, b),
};
const orderOf = (board) => (board === 'fastest_clear' ? RANKINGS.fastest : board.startsWith('trophy') ? RANKINGS.trophies
  : board === 'best_duo' ? RANKINGS.duo : RANKINGS.count);

// A result's reasons that keep it off every board; the timing reasons only keep its time off.
export const resultBits = (reasons) => reasons & ~TIME_BITS;

function noteOf(bits) {
  if (bits & (BIT.save_cheats | BIT.cheat_active | BIT.cheat_used)) return 'cheats';
  if (bits & BIT.save_editor) return 'editor';
  if (bits & BIT.integrity_unknown) return 'integrity_unknown';
  if (bits & BIT.party) return 'party';
  return 'other';
}

export function timeNote(row) {
  if (row.reasons & BIT.timing_unknown || row.timing !== TIMING_VERSION) return 'time_version';
  if (!row.upgrades) return 'time_unverified';
  if (row.reasons & BIT.timing_implausible || row.time_flags?.length) return 'time_unverified';
  return null;
}

export class Leaderboards {
  // people: { nameOf(account), friendsOf(account): string[], search(text): string[] (accounts whose name holds it) }
  constructor(sql, now, people) {
    this.sql = sql;
    this.now = now;
    this.people = people;
    this.version = 0;
    this.cache = new Map();
    this.memo = new Map();
    for (const statement of LEADERBOARDS_SCHEMA) sql.run(statement);
    addColumns(sql, 'lb_pit', LB_PIT_DEATH_COLUMNS);
  }

  // Every stored run passes here inside its store transaction. `party` is the lobby's witness of an online co-op run.
  noteRun(account, row, party, now) {
    if (!row.publish) return;
    const host = this.participating(account);
    const bits = resultBits(row.reasons);
    if (bits) {
      if (host) this.addNote(account, noteOf(bits), now);
      if (party && party.guestPublish && this.participating(party.guest)) this.addNote(party.guest, noteOf(bits), now);
      return;
    }
    if (host) this.rankRun(account, row, now, true, null, deathsOf(row, false));
    if (row.mode !== ONLINE_COOP || !party) return;
    // The guest's own consent, stamped when the run was bound; never the host's.
    if (!party.guestPublish || !this.participating(party.guest)) return;
    this.rankRun(party.guest, row, now, party.guestStayed, party.guestMs, party.guestStayed ? deathsOf(row, true) : null);
    if (!party.guestStayed) this.addNote(party.guest, 'party', now);
    if (host && party.guestStayed) this.rankDuo(account, party.guest, row, now);
  }

  // `complete`: the account took part to the end, so the run's outcome and progress are its own; otherwise only the time
  // the lobby saw it seated counts.
  rankRun(account, row, now, complete, seatedMs = null, deaths = null) {
    const died = complete && Number.isInteger(deaths) ? deaths : null;
    const clear = complete && row.outcome === CLEAR ? 1 : 0;
    const defeat = complete && row.outcome === RUN_OUTCOMES.indexOf('defeat') ? 1 : 0;
    const score = complete ? row.score : null;
    const depth = complete ? row.depth : null;
    const agonies = complete && clear && row.agonies ? row.agonies.length : null;
    const config = configKey(row.agonies);
    for (const period of periodKeys(now)) {
      this.sql.run(`INSERT INTO lb_pit (period, account, mode, runs, clears, defeats, rooms, enemies, play_ms, best_score, score_at,
        score_config, best_depth, depth_at, best_agonies, agonies_at, agonies_config, last_at, clear_at, deaths, death_runs)
        VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(period, mode, account) DO UPDATE SET runs = runs + 1, clears = clears + excluded.clears,
        deaths = deaths + excluded.deaths, death_runs = death_runs + excluded.death_runs,
        defeats = defeats + excluded.defeats, rooms = rooms + excluded.rooms, enemies = enemies + excluded.enemies,
        play_ms = play_ms + excluded.play_ms, last_at = excluded.last_at, clear_at = COALESCE(excluded.clear_at, clear_at),
        score_at = CASE WHEN excluded.best_score IS NOT NULL AND (best_score IS NULL OR excluded.best_score > best_score) THEN excluded.score_at ELSE score_at END,
        score_config = CASE WHEN excluded.best_score IS NOT NULL AND (best_score IS NULL OR excluded.best_score > best_score) THEN excluded.score_config ELSE score_config END,
        best_score = CASE WHEN excluded.best_score IS NOT NULL AND (best_score IS NULL OR excluded.best_score > best_score) THEN excluded.best_score ELSE best_score END,
        depth_at = CASE WHEN excluded.best_depth IS NOT NULL AND (best_depth IS NULL OR excluded.best_depth > best_depth) THEN excluded.depth_at ELSE depth_at END,
        best_depth = CASE WHEN excluded.best_depth IS NOT NULL AND (best_depth IS NULL OR excluded.best_depth > best_depth) THEN excluded.best_depth ELSE best_depth END,
        agonies_at = CASE WHEN excluded.best_agonies IS NOT NULL AND (best_agonies IS NULL OR excluded.best_agonies > best_agonies) THEN excluded.agonies_at ELSE agonies_at END,
        agonies_config = CASE WHEN excluded.best_agonies IS NOT NULL AND (best_agonies IS NULL OR excluded.best_agonies > best_agonies) THEN excluded.agonies_config ELSE agonies_config END,
        best_agonies = CASE WHEN excluded.best_agonies IS NOT NULL AND (best_agonies IS NULL OR excluded.best_agonies > best_agonies) THEN excluded.best_agonies ELSE best_agonies END`,
      period, account, row.mode, clear, defeat, complete ? row.rooms ?? 0 : 0, complete ? row.enemies ?? 0 : 0,
      complete ? row.elapsed_ms ?? 0 : Math.min(seatedMs ?? 0, row.elapsed_ms ?? 0),
      score, score === null ? null : now, score === null ? null : config, depth, depth === null ? null : now, agonies,
      agonies === null ? null : now, agonies === null ? null : config, now, clear ? now : null, died ?? 0, died === null ? 0 : 1);
    }
    if (!complete) {
      this.version += 1;
      return;
    }
    if (clear) {
      const note = timeNote(row);
      if (note) this.addNote(account, note, now);
      else if (row.elapsed_ms !== null) this.rankTime(account, row, timeConfigKey(row), now);
      for (const [agony, level] of row.agonies ?? []) {
        for (const period of periodKeys(now)) {
          this.sql.run(`INSERT INTO lb_pit_agony (period, account, agony, best_level, at) VALUES (?, ?, ?, ?, ?)
            ON CONFLICT(period, account, agony) DO UPDATE SET at = CASE WHEN excluded.best_level > best_level THEN excluded.at ELSE at END,
            best_level = MAX(best_level, excluded.best_level)`, period, account, agony, level, now);
        }
      }
    }
    for (const [challenge, result] of row.challenges ?? []) {
      if (result !== 0) continue;
      for (const period of periodKeys(now)) {
        this.sql.run(`INSERT INTO lb_pit_challenge (period, account, challenge, completed, at) VALUES (?, ?, ?, 1, ?)
          ON CONFLICT(period, account, challenge) DO UPDATE SET completed = completed + 1, at = excluded.at`, period, account,
        challenge, now);
      }
    }
    this.version += 1;
  }

  rankTime(account, row, config, now) {
    for (const period of periodKeys(now)) {
      this.sql.run(`INSERT INTO lb_pit_fastest (period, account, mode, config, best_ms, at, score) VALUES (?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(period, mode, config, account) DO UPDATE SET
        at = CASE WHEN excluded.best_ms < best_ms THEN excluded.at ELSE at END,
        score = CASE WHEN excluded.best_ms < best_ms THEN excluded.score ELSE score END,
        best_ms = MIN(best_ms, excluded.best_ms)`, period, account, row.mode, config, row.elapsed_ms, now, row.score);
    }
  }

  // The same two accounts are the same duo whoever hosted: the pair is kept in a fixed order.
  rankDuo(host, guest, row, now) {
    const [a, b] = host < guest ? [host, guest] : [guest, host];
    const clear = row.outcome === CLEAR ? 1 : 0;
    for (const period of periodKeys(now)) {
      this.sql.run(`INSERT INTO lb_pit_duo (period, a, b, runs, clears, best_score, best_depth, at) VALUES (?, ?, ?, 1, ?, ?, ?, ?)
        ON CONFLICT(period, a, b) DO UPDATE SET runs = runs + 1, clears = clears + excluded.clears,
        at = CASE WHEN COALESCE(excluded.best_score, -1) > COALESCE(best_score, -1) THEN excluded.at ELSE at END,
        best_score = MAX(COALESCE(best_score, excluded.best_score), COALESCE(excluded.best_score, best_score)),
        best_depth = MAX(COALESCE(best_depth, excluded.best_depth), COALESCE(excluded.best_depth, best_depth))`,
      period, a, b, clear, row.score, row.depth, now);
    }
  }

  addNote(account, note, now) {
    this.sql.run(`INSERT INTO lb_notes (account, note, n, last_at) VALUES (?, ?, 1, ?)
      ON CONFLICT(account, note) DO UPDATE SET n = n + 1, last_at = excluded.last_at`, account, NOTES.indexOf(note), now);
  }

  // Old period rows and events, a few hundred at a time. All Time rows are never removed.
  prune() {
    const now = this.now();
    const oldestWeek = periodOf('week', now - WEEK_RETENTION * 7 * DAY_MS).key;
    const month = new Date(now);
    const oldestMonth = `m${isoDay(Date.UTC(month.getUTCFullYear(), month.getUTCMonth() - MONTH_RETENTION, 1)).slice(0, 7)}`;
    for (const table of PERIOD_TABLES) {
      this.sql.run(`DELETE FROM ${table} WHERE rowid IN (SELECT rowid FROM ${table} WHERE (period LIKE 'w%' AND period < ?)
        OR (period LIKE 'm%' AND period < ?) LIMIT ${PRUNE_ROWS})`, oldestWeek, oldestMonth);
    }
    this.sql.run(`DELETE FROM lb_events WHERE rowid IN (SELECT rowid FROM lb_events WHERE received < ? LIMIT ${PRUNE_ROWS})`,
      now - 90 * DAY_MS);
  }

  // ---- reads ----

  // The whole board for one set of filters, best first, kept a short while: pages and Show Me read it again for free.
  ranking(q, period) {
    const key = queryKey(q, period);
    const now = this.now();
    const kept = this.cache.get(key);
    if (kept && (now - kept.at < RANKING_FRESH_MS || (now - kept.at < RANKING_TTL_MS && kept.version === this.version))) return kept;
    const board = BOARDS[q.board];
    const list = [];
    const mode = q.mode >= 0 ? 'AND mode = ?' : 'AND ? < 0';
    if (board.table === 'lb_pit' && board.sum) {
      // Runs, Clears, Defeats and Deaths under the same filters as the ranked figure; Deaths only from observed runs.
      const having = board.known ? `SUM(${board.known}) > 0` : `SUM(${board.sum}) > 0`;
      for (const r of this.sql.all(`SELECT account, SUM(${board.sum}) AS value, MAX(last_at) AS reached, COUNT(DISTINCT mode) AS modes,
        MIN(mode) AS mode, SUM(runs) AS runs, SUM(clears) AS clears, SUM(defeats) AS defeats, SUM(deaths) AS deaths,
        SUM(death_runs) AS death_runs FROM lb_pit WHERE period = ? ${mode} GROUP BY account HAVING ${having}`, period, q.mode)) {
        list.push({ account: r.account, value: r.value, reached: r.reached, mode: r.modes === 1 ? r.mode : -1, runs: r.runs,
          clears: r.clears, defeats: r.defeats, deaths: r.death_runs > 0 ? r.deaths : null });
      }
    } else if (board.table === 'lb_pit') {
      const at = { best_score: 'score_at', best_depth: 'depth_at', best_agonies: 'agonies_at' }[board.best];
      const config = { best_score: 'score_config', best_agonies: 'agonies_config' }[board.best];
      const best = new Map();
      for (const r of this.sql.all(`SELECT account, mode, ${board.best} AS value, ${at} AS reached${config ? `, ${config} AS config` : ''}
        FROM lb_pit WHERE period = ? ${mode} AND ${board.best} IS NOT NULL`, period, q.mode)) {
        const old = best.get(r.account);
        const entry = { account: r.account, value: r.value, reached: r.reached, mode: r.mode, config: r.config ?? null };
        if (!old || RANKINGS.count(entry, old) < 0) best.set(r.account, entry);
      }
      list.push(...best.values());
    } else if (board.table === 'lb_pit_fastest') {
      for (const r of this.sql.all(`SELECT account, best_ms, at, score FROM lb_pit_fastest WHERE period = ? AND mode = ? AND config = ?`,
        period, q.mode, q.config)) {
        list.push({ account: r.account, value: r.best_ms, reached: r.at, score: r.score, mode: q.mode, config: q.config });
      }
    } else if (board.table === 'lb_pit_agony') {
      const agony = q.agony >= 0 ? 'AND agony = ?' : 'AND ? < 0';
      for (const r of this.sql.all(`SELECT account, SUM(best_level) AS value, COUNT(*) AS agonies, MAX(at) AS reached FROM lb_pit_agony
        WHERE period = ? ${agony} GROUP BY account`, period, q.agony)) {
        list.push({ account: r.account, value: r.value, agonies: r.agonies, reached: r.reached });
      }
    } else if (board.table === 'lb_pit_challenge') {
      const challenge = q.challenge >= 0 ? 'AND challenge = ?' : 'AND ? < 0';
      for (const r of this.sql.all(`SELECT account, SUM(completed) AS value, MAX(at) AS reached FROM lb_pit_challenge
        WHERE period = ? ${challenge} GROUP BY account`, period, q.challenge)) {
        list.push({ account: r.account, value: r.value, reached: r.reached });
      }
    } else if (board.table === 'lb_pit_duo') {
      for (const r of this.sql.all('SELECT a, b, runs, clears, best_score, best_depth, at FROM lb_pit_duo WHERE period = ?', period)) {
        list.push({ account: r.a, partner: r.b, runs: r.runs, clears: r.clears, score: r.best_score, depth: r.best_depth,
          reached: r.at });
      }
    } else if (board.table === 'lb_trophy_sync') {
      for (const r of this.sql.all(`SELECT account, platinum, gold, silver, bronze, count, total, reached FROM lb_trophy_sync
        WHERE np = ? AND count > 0`, q.np)) {
        list.push({ account: r.account, platinum: r.platinum, gold: r.gold, silver: r.silver, bronze: r.bronze, total: r.count,
          of: r.total, reached: r.reached });
      }
    } else {
      for (const r of this.sql.all(`SELECT account, platinum, gold, silver, bronze, total, last_at FROM lb_trophy_hunters
        WHERE period = ? AND np = ? AND total > 0`, period, q.np)) {
        list.push({ account: r.account, platinum: r.platinum, gold: r.gold, silver: r.silver, bronze: r.bronze, total: r.total,
          reached: r.last_at });
      }
    }
    list.sort(orderOf(q.board));
    const entry = { at: now, version: this.version, list };
    this.cache.delete(key);
    this.cache.set(key, entry);
    while (this.cache.size > RANKING_CACHE_KEYS) this.cache.delete(this.cache.keys().next().value);
    return entry;
  }

  // One page of a board for `viewer`. Rows carry a rank, display names and the result: never an account or address. A duo
  // is listed only while both of its players take part.
  rankings(viewer, msg) {
    const q = readQuery(msg);
    const period = periodOf(q.period, this.now());
    const { at, list } = this.ranking(q, period.key);
    const friends = new Set(this.people.friendsOf(viewer));
    const hidden = this.hidden();
    const mine = (e) => e.account === viewer || e.partner === viewer;
    const shown = list.filter((e) => !hidden.has(e.account) && !(e.partner && hidden.has(e.partner))
      && (q.scope !== 'friends' || mine(e) || friends.has(e.account) || (e.partner && friends.has(e.partner))));
    const me = shown.findIndex(mine);
    const base = { board: q.board, scope: q.scope, period: { name: q.period, start: period.start, end: period.end }, page_size: PAGE_SIZE,
      me: me >= 0 ? { rank: me + 1, page: Math.floor(me / PAGE_SIZE) } : null, updated: at };
    if (q.search) {
      const wanted = new Set(this.people.search(q.search));
      const found = [];
      shown.forEach((e, i) => {
        if (wanted.has(e.account) || (e.partner && wanted.has(e.partner))) found.push(this.publicRow(q.board, e, i + 1, viewer, friends));
      });
      return { ...base, total: found.length, page: 0, pages: 1, rows: found.slice(0, PAGE_SIZE), search: q.search };
    }
    const pages = Math.max(1, Math.ceil(shown.length / PAGE_SIZE));
    const page = Math.min(q.findMe && me >= 0 ? Math.floor(me / PAGE_SIZE) : q.page, pages - 1);
    const rows = shown.slice(page * PAGE_SIZE, (page + 1) * PAGE_SIZE).map((e, i) => this.publicRow(q.board, e,
      page * PAGE_SIZE + i + 1, viewer, friends));
    return { ...base, total: shown.length, page, pages, rows };
  }

  publicRow(board, e, rank, viewer, friends) {
    const row = { rank, name: this.people.nameOf(e.account), me: e.account === viewer || e.partner === viewer,
      friend: friends.has(e.account) || (e.partner !== undefined && friends.has(e.partner)) };
    if (e.mode !== undefined) row.mode = e.mode >= 0 ? MODES[e.mode] ?? null : null;
    if (board === 'best_duo') {
      Object.assign(row, { partner: this.people.nameOf(e.partner), runs: e.runs, clears: e.clears, score: e.score, depth: e.depth });
    } else if (board.startsWith('trophy')) {
      Object.assign(row, { platinum: e.platinum, gold: e.gold, silver: e.silver, bronze: e.bronze, total: e.total });
      if (e.of) row.completion = e.total / e.of;
    } else {
      row.value = e.value;
      if (e.deaths !== undefined) Object.assign(row, { runs: e.runs, clears: e.clears, defeats: e.defeats, deaths: e.deaths });
      if (board === 'fastest_clear') Object.assign(row, { at: e.reached, score: e.score ?? null });
      if (board === 'agony_mastery') row.agonies = e.agonies;
      if (e.config !== undefined && e.config !== null) row.agony_config = e.config;
    }
    return row;
  }

  remember(name, ttl, read) {
    const now = this.now();
    const kept = this.memo.get(name);
    if (kept && now - kept.at < ttl) return kept.value;
    const value = read();
    this.memo.set(name, { at: now, value });
    return value;
  }

  totals() {
    return this.remember('totals', SUMMARY_TTL_MS, () => ({
      ranked_players: this.rankedPlayers(),
      ranked_runs: this.sql.get(`SELECT COALESCE(SUM(runs), 0) AS n FROM lb_pit WHERE period = 'all' AND account NOT IN (${HIDDEN})`).n,
      trophies_shared: this.sql.get(`SELECT COALESCE(SUM(count), 0) AS n FROM lb_trophy_sync WHERE account NOT IN (${HIDDEN})`).n,
      clean_trophy_unlocks: this.sql.get('SELECT COUNT(*) AS n FROM lb_trophies').n,
    }));
  }

  rankedPlayers() {
    const hidden = this.hidden();
    const accounts = new Set();
    for (const query of RANKED_ACCOUNTS) {
      for (const { account } of this.sql.all(query)) if (!hidden.has(account)) accounts.add(account);
    }
    return accounts.size;
  }

  // ---- Leaderboard Participation ----

  // No row is the default: taking part. Off hides every published record of the account and keeps it for when it is on.
  participating(account) {
    return this.hidden().has(account) === false;
  }

  hidden() {
    return this.remember('hidden', RANKING_TTL_MS, () => new Set(this.sql.all(HIDDEN).map((r) => r.account)));
  }

  setParticipation(account, visible, now) {
    if (this.participating(account) === visible) return false;
    this.sql.run(`INSERT INTO lb_participation (account, visible, changed) VALUES (?, ?, ?)
      ON CONFLICT(account) DO UPDATE SET visible = excluded.visible, changed = excluded.changed`, account, visible ? 1 : 0, now);
    this.memo.clear();
    this.version += 1;
    return true;
  }

  // ---- trophies ----

  // The player's whole collection as the launcher reads it: merged into what the account already shared, so an older
  // local file never takes a trophy away. An identical collection writes nothing.
  syncCollection(account, np, msg, now) {
    const c = readCollection(msg);
    const old = this.sql.get('SELECT total, mask, times, count, reached FROM lb_trophy_sync WHERE np = ? AND account = ?', np, account);
    const known = () => this.sql.get('SELECT COUNT(*) AS n FROM lb_trophy_grades WHERE np = ?', np).n;
    const gradesBefore = known();
    for (const [trophy, grade] of c.grades) {
      this.sql.run('INSERT OR IGNORE INTO lb_trophy_grades (np, trophy, grade) VALUES (?, ?, ?)', np, trophy, grade);
    }
    const newGrades = known() !== gradesBefore;
    const mask = old && old.total === c.total ? unionMask(old.mask, c.mask) : c.mask;
    const times = new Map(old && old.total === c.total ? JSON.parse(old.times) : []);
    for (const [id, at] of c.times) if (!times.has(id)) times.set(id, at);
    const timesText = JSON.stringify([...times].sort((a, b) => a[0] - b[0]));
    if (old && old.total === c.total && old.mask === mask && old.times === timesText && !newGrades) {
      return { changed: false, count: old.count };
    }
    const count = this.writeCollection(account, np, c.total, mask, timesText, c.integrity, old, now);
    return { changed: true, count };
  }

  writeCollection(account, np, total, mask, times, integrity, old, now) {
    const ids = maskIds(mask);
    const grades = new Map(this.sql.all('SELECT trophy, grade FROM lb_trophy_grades WHERE np = ?', np).map((r) => [r.trophy, r.grade]));
    const by = (grade) => ids.filter((id) => grades.get(id) === TROPHY_GRADES.indexOf(grade)).length;
    const reached = !old || ids.length > old.count ? now : old.reached ?? now;
    this.sql.run(`INSERT INTO lb_trophy_sync (np, account, total, mask, count, platinum, gold, silver, bronze, times, integrity,
      reached, synced) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) ON CONFLICT(np, account) DO UPDATE SET total = excluded.total,
      mask = excluded.mask, count = excluded.count, platinum = excluded.platinum, gold = excluded.gold, silver = excluded.silver,
      bronze = excluded.bronze, times = excluded.times, integrity = excluded.integrity, reached = excluded.reached,
      synced = excluded.synced`, np, account, total, mask, ids.length, by('platinum'), by('gold'), by('silver'), by('bronze'),
    times, integrity, reached, now);
    this.memo.clear();
    this.version += 1;
    return ids.length;
  }

  // A trophy the game just earned joins a collection the launcher already synced; without one it ranks as an unlock only.
  mergeUnlock(account, np, trophy, grade, now) {
    if (grade > 0) this.sql.run('INSERT OR IGNORE INTO lb_trophy_grades (np, trophy, grade) VALUES (?, ?, ?)', np, trophy, grade);
    const old = this.sql.get('SELECT total, mask, times, count, reached FROM lb_trophy_sync WHERE np = ? AND account = ?', np, account);
    if (!old || trophy >= old.total || maskIds(old.mask).includes(trophy)) return;
    const times = JSON.stringify([...JSON.parse(old.times), [trophy, Math.floor(now / 1000)]].sort((a, b) => a[0] - b[0]));
    this.writeCollection(account, np, old.total, unionMask(old.mask, idsMask([trophy])), times, null, old, now);
  }

  // Dedup and ranking of one trophy or trophy-set event, inside the report's transaction.
  storeGame(account, { id, row }, now) {
    if (this.sql.get('SELECT 1 AS x FROM lb_events WHERE id = ?', id)) return false;
    this.sql.run('INSERT INTO lb_events (id, account, received) VALUES (?, ?, ?)', id, account, now);
    if (!this.participating(account) || row.kind === GAME_KINDS.trophy_set) return true;
    const bits = resultBits(row.reasons);
    if (bits) {
      this.addNote(account, noteOf(bits), now);
      return true;
    }
    this.rankTrophy(account, row, now);
    return true;
  }

  // A clean unlock counts once per account and trophy set, however many times it is reported.
  rankTrophy(account, row, now) {
    this.mergeUnlock(account, row.np, row.trophy, row.grade, now);
    if (this.sql.get('SELECT 1 AS x FROM lb_trophies WHERE np = ? AND account = ? AND trophy = ?', row.np, account, row.trophy)) return;
    this.sql.run('INSERT INTO lb_trophies (np, account, trophy, grade, at) VALUES (?, ?, ?, ?, ?)', row.np, account, row.trophy,
      row.grade, now);
    const grade = TROPHY_GRADES[row.grade];
    const add = (name) => (grade === name ? 1 : 0);
    for (const period of periodKeys(now)) {
      this.sql.run(`INSERT INTO lb_trophy_hunters (period, np, account, platinum, gold, silver, bronze, total, last_at)
        VALUES (?, ?, ?, ?, ?, ?, ?, 1, ?) ON CONFLICT(period, np, account) DO UPDATE SET platinum = platinum + excluded.platinum,
        gold = gold + excluded.gold, silver = silver + excluded.silver, bronze = bronze + excluded.bronze, total = total + 1,
        last_at = excluded.last_at`, period, row.np, account, add('platinum'), add('gold'), add('silver'), add('bronze'), now);
    }
    this.memo.clear();
    this.version += 1;
  }

  // Popularity over the public collections of one set: holders of a trophy / collections synced (empty ones included), all
  // of the set's most common size, so a set read with another trophy count never mixes in.
  trophies(np) {
    if (typeof np !== 'string' || !TROPHY_SET.test(np)) throw new Refused('np');
    return this.remember(`trophies|${np}`, SUMMARY_TTL_MS, () => {
      const size = this.sql.get(`SELECT total FROM lb_trophy_sync WHERE np = ? AND account NOT IN (${HIDDEN}) GROUP BY total
        ORDER BY COUNT(*) DESC, total DESC LIMIT 1`, np)?.total ?? null;
      const rows = size === null ? [] : this.sql.all(`SELECT mask, count, platinum FROM lb_trophy_sync WHERE np = ? AND total = ?
        AND account NOT IN (${HIDDEN})`, np, size);
      const holders = new Map();
      for (const r of rows) for (const id of maskIds(r.mask)) holders.set(id, (holders.get(id) ?? 0) + 1);
      const grades = new Map(this.sql.all('SELECT trophy, grade FROM lb_trophy_grades WHERE np = ?', np).map((r) => [r.trophy, r.grade]));
      const ranked = new Map(this.sql.all(`SELECT trophy, COUNT(*) AS n FROM lb_trophies WHERE np = ? AND account NOT IN (${HIDDEN})
        GROUP BY trophy`, np).map((r) => [r.trophy, r.n]));
      const participants = rows.length;
      return {
        np, participants, trophy_count: size,
        hunters: rows.filter((r) => r.count > 0).length,
        platinum_players: rows.filter((r) => r.platinum > 0).length,
        average_completion: participants && size ? rows.reduce((n, r) => n + r.count, 0) / (participants * size) : null,
        trophies: [...holders].sort((a, b) => b[1] - a[1] || a[0] - b[0]).map(([trophy, players]) => ({ trophy,
          grade: TROPHY_GRADES[grades.get(trophy) ?? 0], players, ranked_unlocks: ranked.get(trophy) ?? 0,
          rate: participants > 0 ? Math.min(1, players / participants) : null })),
      };
    });
  }

  trophyAdmin() {
    const sets = this.sql.all('SELECT np, COUNT(*) AS n FROM lb_trophy_sync GROUP BY np ORDER BY n DESC');
    const main = sets[0]?.np ?? null;
    const stats = main ? this.trophies(main) : null;
    return {
      collections_stored: this.sql.get('SELECT COUNT(*) AS n FROM lb_trophy_sync').n,
      collections_public: this.sql.get(`SELECT COUNT(*) AS n FROM lb_trophy_sync WHERE account NOT IN (${HIDDEN})`).n,
      shared_trophies: this.sql.get(`SELECT COALESCE(SUM(count), 0) AS n FROM lb_trophy_sync WHERE account NOT IN (${HIDDEN})`).n,
      clean_unlocks: this.sql.get('SELECT COUNT(*) AS n FROM lb_trophies').n,
      last_sync: this.sql.get('SELECT MAX(synced) AS t FROM lb_trophy_sync').t ?? null,
      sets: sets.map((r) => ({ np: r.np, collections: r.n })),
      main: stats && { np: main, participants: stats.participants, platinum_players: stats.platinum_players,
        average_completion: stats.average_completion, top: stats.trophies.slice(0, 10) },
    };
  }

  participationAdmin() {
    return this.sql.get(`SELECT COUNT(*) AS changed, COALESCE(SUM(CASE WHEN visible = 0 THEN 1 ELSE 0 END), 0) AS hidden
      FROM lb_participation`);
  }

  // The player's own ranked records, notes and trophy standing. Each figure ranks on its own board.
  mine(viewer, np = null) {
    const visible = this.participating(viewer);
    const rankIn = (board, extra = {}) => (visible ? this.rankings(viewer, { board, period: 'all', ...extra }).me?.rank ?? null : null);
    const modes = {};
    for (const name of RANKED_MODES) modes[name] = { runs: 0, clears: 0, defeats: 0, best_score: null, best_depth: null };
    const all = { runs: 0, clears: 0, defeats: 0, rooms: 0, enemies: 0, play_ms: 0, best_score: null, score_config: null,
      best_depth: null, best_agonies: null, agonies_config: null, deaths: null, death_runs: 0 };
    for (const r of this.sql.all(`SELECT * FROM lb_pit WHERE account = ? AND period = 'all'`, viewer)) {
      const m = modes[MODES[r.mode]];
      for (const target of [m, all].filter(Boolean)) {
        target.runs += r.runs;
        target.clears += r.clears;
        target.defeats += r.defeats;
        if (r.best_score !== null && (target.best_score === null || r.best_score > target.best_score)) {
          target.best_score = r.best_score;
          if (target === all) all.score_config = r.score_config;
        }
        if (r.best_depth !== null && (target.best_depth === null || r.best_depth > target.best_depth)) target.best_depth = r.best_depth;
      }
      all.rooms += r.rooms;
      if (r.death_runs > 0) {
        all.deaths = (all.deaths ?? 0) + r.deaths;
        all.death_runs += r.death_runs;
      }
      all.enemies += r.enemies;
      all.play_ms += r.play_ms;
      if (r.best_agonies !== null && (all.best_agonies === null || r.best_agonies > all.best_agonies)) {
        all.best_agonies = r.best_agonies;
        all.agonies_config = r.agonies_config;
      }
    }
    const agonies = this.sql.all(`SELECT agony, best_level FROM lb_pit_agony WHERE account = ? AND period = 'all'`, viewer)
      .map((r) => ({ agony: AGONY_IDS[r.agony], level: r.best_level })).filter((r) => r.agony);
    const challenges = this.sql.all(`SELECT challenge, completed FROM lb_pit_challenge WHERE account = ? AND period = 'all'`, viewer)
      .map((r) => ({ challenge: CHALLENGE_IDS[r.challenge], completed: r.completed })).filter((r) => r.challenge);
    const duos = this.sql.all(`SELECT a, b, runs, clears, best_score, best_depth FROM lb_pit_duo WHERE period = 'all' AND (a = ? OR b = ?)
      ORDER BY best_score DESC LIMIT 5`, viewer, viewer).filter((r) => this.participating(r.a === viewer ? r.b : r.a))
      .map((r) => ({ partner: this.people.nameOf(r.a === viewer ? r.b : r.a), runs: r.runs, clears: r.clears, best_score: r.best_score,
        best_depth: r.best_depth }));
    const notes = Object.fromEntries(NOTES.map((n) => [n, 0]));
    for (const r of this.sql.all('SELECT note, n FROM lb_notes WHERE account = ?', viewer)) if (NOTES[r.note]) notes[NOTES[r.note]] = r.n;
    let trophies = null;
    if (typeof np === 'string' && TROPHY_SET.test(np)) {
      const h = this.sql.get(`SELECT platinum, gold, silver, bronze, total FROM lb_trophy_hunters WHERE period = 'all' AND np = ?
        AND account = ?`, np, viewer);
      const c = this.sql.get('SELECT count, total, platinum, gold, silver, bronze, synced FROM lb_trophy_sync WHERE np = ? AND account = ?',
        np, viewer);
      trophies = { ...(h ?? { platinum: 0, gold: 0, silver: 0, bronze: 0, total: 0 }), rank: rankIn('trophy_hunters', { np }),
        collection: c ? { ...c, rank: rankIn('trophy_collection', { np }) } : null };
    }
    return {
      name: this.people.nameOf(viewer), participating: visible, pit: all, modes, agonies, challenges, duos, notes, trophies,
      rooms_total: ROOMS_MAX,
      ranks: { highest_score: rankIn('highest_score'), deepest_run: rankIn('deepest_run'), runs_cleared: rankIn('runs_cleared'),
        runs_played: rankIn('runs_played'), friends_score: visible ? this.rankings(viewer, { board: 'highest_score', period: 'all',
          scope: 'friends' }).me?.rank ?? null : null },
    };
  }

  pitAdmin() {
    return {
      ranked_accounts: this.sql.get(`SELECT COUNT(DISTINCT account) AS n FROM lb_pit WHERE period = 'all'`).n,
      ranked_runs: this.sql.get(`SELECT COALESCE(SUM(runs), 0) AS n FROM lb_pit WHERE period = 'all'`).n,
      duos: this.sql.get(`SELECT COUNT(*) AS n FROM lb_pit_duo WHERE period = 'all'`).n,
      notes: Object.fromEntries(NOTES.map((n, i) => [n, this.sql.get('SELECT COALESCE(SUM(n), 0) AS n FROM lb_notes WHERE note = ?', i).n])),
      participation: this.participationAdmin(),
    };
  }
}

