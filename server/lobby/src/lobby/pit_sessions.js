// Online co-op runs of The Pit (docs/ONLINE.md, Leaderboards): the host's game binds its native run to the room while the
// guest is seated, so the lobby, not the result, says who played. The guest never reports a run of its own.
export const BIND_MAX_AGE_MS = 14 * 24 * 3600 * 1000;
// A run cannot be older than this when its result arrives; the binding is kept as long as a result may still come.
export const RUN_MAX_MS = 6 * 3600 * 1000;
const CLOCK_SLACK_MS = 60 * 1000;
const PRUNE_ROWS = 500;

export const PIT_SESSION_SCHEMA = [
  `CREATE TABLE IF NOT EXISTS pit_sessions (run TEXT PRIMARY KEY, room TEXT NOT NULL, host TEXT NOT NULL, guest TEXT NOT NULL,
     guest_publish INTEGER NOT NULL, bound_at INTEGER NOT NULL, guest_left_at INTEGER, closed_at INTEGER,
     guest_at_close INTEGER, outcome TEXT)`,
  `CREATE INDEX IF NOT EXISTS pit_sessions_room ON pit_sessions (room, closed_at)`,
  `CREATE INDEX IF NOT EXISTS pit_sessions_bound ON pit_sessions (bound_at)`,
];

const HEX32 = /^[0-9a-f]{32}$/;
export const CLOSE_OUTCOMES = ['clear', 'defeat', 'quit', 'unknown'];

export class PitSessions {
  constructor(sql, now) {
    this.sql = sql;
    this.now = now;
    for (const statement of PIT_SESSION_SCHEMA) sql.run(statement);
  }

  // `guest` is the room's connected seat 1 as the lobby sees it now; a run id binds once.
  bind({ run, room, host, guest, guestPublish }) {
    if (typeof run !== 'string' || !HEX32.test(run)) return 'bad_run';
    if (this.sql.get('SELECT 1 AS x FROM pit_sessions WHERE run = ?', run)) return 'duplicate';
    this.sql.run(`INSERT INTO pit_sessions (run, room, host, guest, guest_publish, bound_at) VALUES (?, ?, ?, ?, ?, ?)`, run, room,
      host, guest, guestPublish ? 1 : 0, this.now());
    return 'bound';
  }

  // The host's own end of a bound run, while the room exists: the guest still seated then is the lobby's evidence.
  close({ run, host, outcome, guestSeated }) {
    const row = this.sql.get('SELECT host, closed_at FROM pit_sessions WHERE run = ?', run);
    if (!row || row.host !== host) return 'unknown_run';
    if (row.closed_at !== null) return 'closed';
    this.sql.run('UPDATE pit_sessions SET closed_at = ?, guest_at_close = ?, outcome = ? WHERE run = ?', this.now(),
      guestSeated ? 1 : 0, CLOSE_OUTCOMES.includes(outcome) ? outcome : 'unknown', run);
    return 'closed';
  }

  // A seat left the room for good (left, expired after its grace, or the room closed): open runs lose that guest.
  seatGone(room, player) {
    this.sql.run(`UPDATE pit_sessions SET guest_left_at = ? WHERE room = ? AND guest = ? AND closed_at IS NULL
      AND guest_left_at IS NULL`, this.now(), room, player);
  }

  // The room ended: a run still open has no witness for its end any more.
  roomGone(room) {
    this.sql.run(`UPDATE pit_sessions SET guest_left_at = COALESCE(guest_left_at, ?) WHERE room = ? AND closed_at IS NULL`,
      this.now(), room);
  }

  hostOf(run) {
    return this.sql.get('SELECT host FROM pit_sessions WHERE run = ?', run)?.host ?? null;
  }

  // Who took part in `run` as the lobby witnessed it, for the account that reports it at `endedAt`. null: not a bound run
  // of this host, or a result that cannot belong to the binding.
  participants(run, host, endedAt, elapsedMs) {
    const row = this.sql.get('SELECT * FROM pit_sessions WHERE run = ?', run);
    if (!row || row.host !== host) return null;
    if (endedAt + CLOCK_SLACK_MS < row.bound_at || endedAt - row.bound_at > RUN_MAX_MS + CLOCK_SLACK_MS) return null;
    if (Number.isInteger(elapsedMs) && elapsedMs > RUN_MAX_MS) return null;
    const ended = row.closed_at ?? endedAt;
    const stayed = row.closed_at !== null ? row.guest_at_close === 1 && (row.guest_left_at === null || row.guest_left_at >= ended)
      : row.guest_left_at === null || row.guest_left_at >= ended;
    const guestMs = stayed || row.guest_left_at === null ? null : Math.max(0, row.guest_left_at - row.bound_at);
    return { host: row.host, guest: row.guest, guestPublish: row.guest_publish === 1, guestStayed: stayed, guestMs, room: row.room };
  }

  prune() {
    this.sql.run(`DELETE FROM pit_sessions WHERE rowid IN (SELECT rowid FROM pit_sessions WHERE bound_at < ? LIMIT ${PRUNE_ROWS})`,
      this.now() - BIND_MAX_AGE_MS - RUN_MAX_MS);
  }

  admin() {
    return this.sql.get(`SELECT COUNT(*) AS bound, COALESCE(SUM(CASE WHEN closed_at IS NOT NULL THEN 1 ELSE 0 END), 0) AS closed,
      COALESCE(SUM(CASE WHEN guest_left_at IS NOT NULL AND (closed_at IS NULL OR guest_left_at < closed_at) THEN 1 ELSE 0 END), 0)
      AS guest_left FROM pit_sessions`);
  }
}
