// Cloudflare Worker with one SQLite-backed Durable Object holding the online hub (README.md). WebSockets use the
// Hibernation API: "ping" is answered by the runtime without waking the object, and every socket's state is its
// attachment. Rooms are rows in the hub, not objects of their own. Text frames are signalling; binary frames are relay
// frames of the sender's room.
import { DurableObject } from 'cloudflare:workers';

import { COUNTRY_HEADER, internalMetricsRoute, limitedCount } from './admin.js';
import { Hub } from './hub.js';
import { LIMITS, healthReport } from './protocol.js';

class WorkerConn {
  constructor(ws) {
    this.ws = ws;
  }

  attachment() {
    return this.ws.deserializeAttachment() ?? null;
  }

  setAttachment(value) {
    try {
      this.ws.serializeAttachment(value);
    } catch {
      // A socket that already closed keeps no state.
    }
  }

  send(text) {
    this.ws.send(text);
  }

  sendBinary(bytes) {
    this.ws.send(bytes);
  }

  get bufferedAmount() {
    return this.ws.bufferedAmount;
  }

  close(code, reason) {
    this.ws.close(code, reason);
  }
}

export class SOSLobby extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('ping', 'pong'));
    const sql = ctx.storage.sql;
    // Every wake builds the hub again; knowing the stored alarm keeps it from being written again each time.
    ctx.blockConcurrencyWhile(async () => {
      this.hub = new Hub({
        sql: {
          all: (query, ...args) => sql.exec(query, ...args).toArray(),
          get: (query, ...args) => sql.exec(query, ...args).toArray()[0],
          run: (query, ...args) => {
            sql.exec(query, ...args);
          },
          transaction: (work) => ctx.storage.transactionSync(work),
        },
        sockets: () => ctx.getWebSockets().map((ws) => new WorkerConn(ws)),
        now: () => Date.now(),
        setAlarm: (ms) => ctx.storage.setAlarm(ms),
        log: (text) => console.log(text),
      }, { alarmAt: await ctx.storage.getAlarm() });
    });
  }

  async fetch(request) {
    if (request.method === 'GET' && new URL(request.url).pathname === '/health') return Response.json(healthReport());
    const metrics = internalMetricsRoute(request);
    if (metrics?.kind === 'summary') return Response.json(this.hub.metricsSummary());
    if (metrics?.kind === 'history') return Response.json(this.hub.metricsHistory(metrics.days, metrics.recent));
    if (metrics?.kind === 'leaderboards') return Response.json(this.hub.leaderboardsAdmin());
    if (metrics) return new Response('Bad request', { status: 400 });
    this.hub.edgeLimited(limitedCount(request.headers));
    const first = this.hub.admit(request.headers.get('CF-Connecting-IP') ?? '', request.headers.get(COUNTRY_HEADER));
    if (!first) return new Response('Too many connections from this address', { status: 429 });
    const [client, server] = Object.values(new WebSocketPair());
    this.ctx.acceptWebSocket(server);
    server.serializeAttachment(first);
    return new Response(null, { status: 101, webSocket: client });
  }

  webSocketMessage(ws, message) {
    if (message instanceof ArrayBuffer) {
      this.hub.relay(new WorkerConn(ws), new Uint8Array(message));
      return;
    }
    if (typeof message !== 'string' || message.length > LIMITS.reportBytes) {
      ws.close(1009, 'text frames up to the size limit only');
      return;
    }
    this.hub.message(new WorkerConn(ws), message);
  }

  webSocketClose(ws, code) {
    this.hub.closed(new WorkerConn(ws));
    try {
      ws.close(code === 1005 ? 1000 : code, 'closed');
    } catch {
      // Already closed.
    }
  }

  webSocketError(ws) {
    this.hub.closed(new WorkerConn(ws));
  }

  alarm() {
    this.hub.alarm();
  }
}
