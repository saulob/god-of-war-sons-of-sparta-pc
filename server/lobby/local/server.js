import http from 'node:http';
import { pathToFileURL } from 'node:url';

import { handleAdmin, isAdminPath } from '../src/admin.js';
import { Hub } from '../src/lobby/hub.js';
import { healthReport as lobbyHealth } from '../src/lobby/protocol.js';
import { INCIDENT } from '../src/incidents.js';
import { IncidentService } from '../src/service.js';
import { sqliteStore } from './sqlite.js';
import { upgrade } from './ws.js';

class LocalConn {
  constructor(transport) {
    this.transport = transport;
    this.stored = null;
  }

  attachment() {
    return this.stored ? structuredClone(this.stored) : null;
  }

  setAttachment(value) {
    this.stored = structuredClone(value);
  }

  send(text) {
    this.transport.send(text);
  }

  sendBinary(bytes) {
    this.transport.sendBinary(bytes);
  }

  get bufferedAmount() {
    return this.transport.bufferedAmount ?? 0;
  }

  close(code, reason) {
    this.transport.close(code, reason);
  }
}

export function createBugReportStore(service, now = () => Date.now()) {
  return {
    incidents: async () => service.list(now()),
    incident: async (ticket) => service.forAdmin(ticket, now()),
    incidentDump: async (ticket) => {
      const bytes = service.dumpContent(ticket, now());
      return bytes ? { bytes } : null;
    },
    setIncidentStatus: async (ticket, change) => service.setStatus(ticket, change, now()),
    deleteIncident: async (ticket) => service.remove(ticket),
  };
}

async function readRequest(req) {
  const chunks = [];
  let total = 0;
  for await (const chunk of req) {
    total += chunk.length;
    if (total > 256 * 1024) return null;
    chunks.push(chunk);
  }
  return chunks.length ? Buffer.concat(chunks) : undefined;
}

export async function startLocalServer({
  host = '127.0.0.1',
  port = 0,
  dbFile = ':memory:',
  dashboardToken = process.env.SOS_DASHBOARD_TOKEN || '',
  now = () => Date.now(),
  limits = {},
  dropAtOffset = null,
  lobbyDbFile = ':memory:',
  log = () => {},
} = {}) {
  const sql = sqliteStore(dbFile);
  const lobbySql = sqliteStore(lobbyDbFile);
  const service = new IncidentService(sql, { now, limits });
  const lobbyConns = new Set();
  const lobbyHost = {
    sql: lobbySql,
    conns: lobbyConns,
    now,
    log,
    alarmAt: null,
    timer: null,
    onAlarm: null,
    sockets() { return [...lobbyConns]; },
    setAlarm(ms) {
      this.alarmAt = ms;
      if (this.timer) clearTimeout(this.timer);
      if (!this.onAlarm) return;
      this.timer = setTimeout(() => { this.timer = null; this.alarmAt = null; this.onAlarm(); }, Math.max(0, ms - now()));
      this.timer.unref?.();
    },
  };
  const hub = new Hub(lobbyHost, { local: true });
  lobbyHost.onAlarm = () => hub.alarm();
  class LobbyConn {
    constructor(transport) { this.transport = transport; this.stored = null; }
    attachment() { return this.stored ? structuredClone(this.stored) : null; }
    setAttachment(value) { this.stored = structuredClone(value); }
    send(text) { this.transport.send(text); }
    sendBinary(bytes) { this.transport.sendBinary(bytes); }
    get bufferedAmount() { return this.transport.bufferedAmount ?? 0; }
    close(code, reason) { this.transport.close(code, reason); }
  }
  const store = {
    ...createBugReportStore(service, now),
    summary: () => hub.metricsSummary(),
    history: (days, recent) => hub.metricsHistory(days, recent),
    leaderboards: () => hub.leaderboardsAdmin(),
  };
  let dropped = false;

  const server = http.createServer(async (req, res) => {
    try {
      const url = new URL(req.url || '/', `http://${req.headers.host || `${host}:${port}`}`);
      if (url.pathname === '/health/lobby') {
        res.writeHead(200, { 'Content-Type': 'application/json', 'X-Content-Type-Options': 'nosniff' });
        res.end(JSON.stringify(lobbyHealth()));
        return;
      }
      if (!isAdminPath(url.pathname)) {
        res.writeHead(200, { 'Content-Type': 'application/json', 'X-Content-Type-Options': 'nosniff' });
        res.end(JSON.stringify({ service: 'sons-of-sparta-bug-report (local)' }));
        return;
      }
      const body = req.method === 'GET' || req.method === 'HEAD' ? undefined : await readRequest(req);
      if (body === null) {
        res.writeHead(413, { 'Content-Type': 'application/json' });
        res.end(JSON.stringify({ error: 'too_large' }));
        return;
      }
      const headers = new Headers();
      for (const [key, value] of Object.entries(req.headers)) {
        if (value !== undefined) headers.set(key, Array.isArray(value) ? value.join(', ') : value);
      }
      const request = new Request(url.toString(), { method: req.method, headers, ...(body ? { body } : {}) });
      const response = await handleAdmin(request, { SOS_DASHBOARD_TOKEN: dashboardToken }, store, log);
      res.writeHead(response.status, Object.fromEntries(response.headers));
      res.end(Buffer.from(await response.arrayBuffer()));
    } catch (error) {
      res.writeHead(500, { 'Content-Type': 'application/json' });
      res.end(JSON.stringify({ error: 'internal' }));
    }
  });

  server.on('upgrade', (req, socket) => {
    const remote = req.socket.remoteAddress?.replace(/^::ffff:/, '') ?? '';
    const url = new URL(req.url || '/', 'ws://local');
    if (url.pathname === '/lobby' || url.pathname === '/lobby/' || url.pathname.startsWith('/lobby/')) {
      const first = hub.admit(remote);
      if (!first) return socket.end('HTTP/1.1 429 Too Many Requests\r\nConnection: close\r\n\r\n');
      let lobbyConn = null;
      const lobbyTransport = upgrade(req, socket, {
        maxMessage: 8192,
        onText(text) {
          if (text === 'ping') return lobbyTransport.send('pong');
          if (lobbyConn) hub.message(lobbyConn, text);
        },
        onBinary(bytes) {
          if (lobbyConn) hub.relay(lobbyConn, new Uint8Array(bytes));
        },
        onClose() {
          if (lobbyConn) hub.closed(lobbyConn);
        },
      });
      if (!lobbyTransport) return socket.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      lobbyConn = new LobbyConn(lobbyTransport);
      lobbyConn.setAttachment(first);
      lobbyConns.add(lobbyConn);
      return;
    }
    let conn = null;
    const transport = upgrade(req, socket, {
      maxMessage: INCIDENT.frameChars,
      onText(text) {
        if (text === 'ping') {
          transport.send('pong');
          return;
        }
        service.message(conn, text);
      },
      onBinary(bytes) {
        service.binary(conn, new Uint8Array(bytes));
        if (dropAtOffset !== null && !dropped) {
          const up = conn.attachment()?.up;
          if (up && up.at >= dropAtOffset) {
            dropped = true;
            transport.destroy();
          }
        }
      },
      onClose() {
        log(`socket closed`);
      },
    });
    if (!transport) {
      socket.end('HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n');
      return;
    }
    conn = new LocalConn(transport);
    conn.setAttachment(service.admit(remote, url.searchParams.get('client') || ''));
  });

  await new Promise((resolve, reject) => {
    server.once('error', reject);
    server.listen(port, host, resolve);
  });
  const address = server.address();
  const baseUrl = `ws://${host}:${address.port}`;

  return {
    baseUrl,
    port: address.port,
    service,
    store,
    hub,
    sql,
    lobbySql,
    async close() {
      // An alarm still scheduled would fire after the databases are closed and surface as an uncaught exception.
      if (lobbyHost.timer) {
        clearTimeout(lobbyHost.timer);
        lobbyHost.timer = null;
      }
      await new Promise((resolve) => server.close(resolve));
      sql.close();
      lobbySql.close();
    },
  };
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const port = Number(process.env.PORT || 8795);
  const drop = process.env.SOS_DROP_CHUNK_OFFSET !== undefined ? Number(process.env.SOS_DROP_CHUNK_OFFSET) : null;
  const started = await startLocalServer({
    port,
    dbFile: process.env.SOS_BUG_REPORT_DB || ':memory:',
    lobbyDbFile: process.env.SOS_LOBBY_DB || ':memory:',
    dashboardToken: process.env.SOS_DASHBOARD_TOKEN || 'local-dev-dashboard-token-012345',
    dropAtOffset: Number.isInteger(drop) ? drop : null,
    log: (text) => console.log(text),
  });
  console.log(`LISTENING ${started.baseUrl}`);
  console.log(`LOBBY ${started.baseUrl.replace(/^ws/, 'ws')}/lobby`);
}
