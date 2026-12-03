// The lobby hub in process: an in-memory SQLite, sockets as plain objects and a clock the test moves. Nothing listens and
// nothing is written to disk.
import { createHash, randomBytes } from 'node:crypto';

import { sqliteStore } from '../local/sqlite.js';
import { Hub } from '../src/lobby/hub.js';

const ALPHABET = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789';

export function codeOf(token) {
  const digest = createHash('sha256').update(`sos-player-id:${token}`).digest('hex');
  let code = '';
  for (let i = 0; i < 8; i++) {
    code += ALPHABET[parseInt(digest.slice(i * 2, i * 2 + 2), 16) % 32];
    if (i === 3) code += '-';
  }
  return code;
}

export function makeHub({ now = 1_780_000_000_000, sql = sqliteStore() } = {}) {
  const clock = { now };
  const conns = new Set();
  const logs = [];
  const host = { sql, sockets: () => [...conns], now: () => clock.now, setAlarm: () => {}, log: (text) => logs.push(text) };
  const hub = new Hub(host, { local: true });
  let ips = 0;
  const env = {
    hub, sql, clock, logs,
    advance(ms) {
      clock.now += ms;
    },
    connect(ip = `198.51.100.${(ips += 1) % 250}`) {
      const client = new HubClient(hub, conns, ip);
      return client;
    },
    // A signed-in player; `fields` adds to or replaces the hello.
    player(name, fields = {}) {
      const client = env.connect();
      const reply = client.hello(name, fields);
      if (reply.code !== 'ok') throw new Error(`hello failed: ${JSON.stringify(reply)}`);
      return client;
    },
  };
  return env;
}

export class HubClient {
  constructor(hub, conns, ip) {
    this.hub = hub;
    this.inbox = [];
    this.seq = 0;
    this.token = randomBytes(32).toString('hex');
    this.player = codeOf(this.token);
    this.attachmentValue = hub.admit(ip, 'BR');
    this.conn = {
      attachment: () => (this.attachmentValue ? structuredClone(this.attachmentValue) : null),
      setAttachment: (value) => {
        this.attachmentValue = structuredClone(value);
      },
      send: (text) => this.inbox.push(JSON.parse(text)),
      sendBinary: () => {},
      close: (code, reason) => {
        this.closedWith = { code, reason };
      },
    };
    this.conns = conns;
    conns.add(this.conn);
  }

  call(op, body = {}) {
    this.seq += 1;
    const before = this.inbox.length;
    this.hub.message(this.conn, JSON.stringify({ op, seq: this.seq, ...body }));
    return this.inbox.slice(before).find((m) => m.re === this.seq) ?? null;
  }

  raw(text) {
    const before = this.inbox.length;
    this.hub.message(this.conn, text);
    return this.inbox[before] ?? null;
  }

  hello(name, fields = {}) {
    return this.call('hello', { proto: 1, game: 'sons-of-sparta-pc', image: 'CUSA57767-1.01', build: 1, player: this.player,
      token: this.token, name, version: '0.1.3', platform: 'Windows', presence: true, relay: true, lobby: false, ...fields });
  }

  disconnect() {
    this.conns.delete(this.conn);
    this.hub.closed(this.conn);
  }

  events(name) {
    return this.inbox.filter((m) => m.ev === name);
  }
}
