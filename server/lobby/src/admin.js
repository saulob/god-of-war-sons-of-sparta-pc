// The Worker's edge: the private dashboard under /admin (SOS_DASHBOARD_TOKEN as a Bearer header). No Cloudflare import,
// so Node runs it in the tests.
import { ADMIN_CSS, ADMIN_HTML, ADMIN_JS } from './admin_page.js';
import { dumpDownloadName, isTicket, logDownloadName, readStatusChange } from './incidents.js';
import { historyDays, recentLimit } from './lobby/admin.js';
import { HISTORY_MAX_DAYS, RECENT_ROOMS_MAX } from './lobby/metrics.js';
import { sha256Hex } from './sha256.js';

const MAX_STATUS_BODY_CHARS = 8 * 1024;
const MIN_TOKEN_CHARS = 16;

const SECURITY_HEADERS = {
  'Cache-Control': 'no-store',
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
  'X-Frame-Options': 'DENY',
  'Cross-Origin-Opener-Policy': 'same-origin',
  'Cross-Origin-Resource-Policy': 'same-origin',
  'Content-Security-Policy': "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self'; " +
    "base-uri 'none'; form-action 'none'; frame-ancestors 'none'",
};

const PAGE = [ADMIN_HTML, 'text/html; charset=utf-8'];
const STYLE = [ADMIN_CSS, 'text/css; charset=utf-8'];
const SCRIPT = [ADMIN_JS, 'text/javascript; charset=utf-8'];
const ASSETS = {
  '/admin': PAGE,
  '/admin/': PAGE,
  '/admin/app.css': STYLE,
  '/admin/app.js': SCRIPT,
  '/admin/multiplayer': PAGE,
  '/admin/multiplayer/': PAGE,
  '/admin/multiplayer.css': STYLE,
  '/admin/multiplayer.js': SCRIPT,
};

export const isAdminPath = (pathname) => pathname === '/admin' || pathname.startsWith('/admin/') ||
  pathname === '/admin/multiplayer.css' || pathname === '/admin/multiplayer.js';

function reply(body, status, type, extra = {}) {
  return new Response(body, { status, headers: { ...SECURITY_HEADERS, 'Content-Type': type, ...extra } });
}

const json = (value, status = 200, extra = {}) =>
  reply(JSON.stringify(value), status, 'application/json; charset=utf-8', extra);

// Compares digests so the time taken does not depend on where the texts differ.
export function tokenMatches(authorization, token) {
  if (typeof token !== 'string' || token.length < MIN_TOKEN_CHARS) return false;
  const given = typeof authorization === 'string' && authorization.startsWith('Bearer ') ? authorization.slice(7) : '';
  const a = sha256Hex(given);
  const b = sha256Hex(token);
  let diff = 0;
  for (let i = 0; i < a.length; i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
}

const INCIDENTS_PATH = '/admin/api/incidents';
const METHODS = { incident: ['GET', 'DELETE'], incident_status: ['POST'] };

// The dashboard API behind a path, or null. A report id is checked after the token, before anything reads it.
function adminApi(pathname) {
  if (pathname === '/admin/api/summary' || pathname === '/admin/multiplayer/api/summary') return { name: 'summary' };
  if (pathname === '/admin/api/history' || pathname === '/admin/multiplayer/api/history') return { name: 'history' };
  if (pathname === '/admin/api/leaderboards') return { name: 'leaderboards' };
  if (pathname === INCIDENTS_PATH) return { name: 'incidents' };
  if (pathname.startsWith(`${INCIDENTS_PATH}/`)) {
    const [ticket, rest, ...more] = pathname.slice(INCIDENTS_PATH.length + 1).split('/');
    if (more.length === 0 && rest === undefined) return { name: 'incident', ticket };
    if (more.length === 0 && rest === 'log') return { name: 'incident_log', ticket };
    if (more.length === 0 && rest === 'dump') return { name: 'incident_dump', ticket };
    if (more.length === 0 && rest === 'status') return { name: 'incident_status', ticket };
  }
  return null;
}

async function saveIncidentStatus(request, ticket, store) {
  const text = await request.text();
  if (text.length > MAX_STATUS_BODY_CHARS) return json({ error: 'too_large' }, 413);
  let body = null;
  try {
    body = JSON.parse(text);
  } catch {
    return json({ error: 'bad_request', detail: 'invalid JSON' }, 400);
  }
  const { change, detail } = readStatusChange(body);
  if (!change) return json({ error: 'bad_request', detail }, 400);
  const saved = await store.setIncidentStatus(ticket, change);
  return saved ? json(saved) : json({ error: 'not_found' }, 404);
}

export async function handleAdmin(request, env, store, log = () => {}) {
  const url = new URL(request.url);
  const api = adminApi(url.pathname);
  const methods = METHODS[api?.name] ?? ['GET'];
  if (!methods.includes(request.method)) return json({ error: 'method_not_allowed' }, 405, { Allow: methods.join(', ') });
  const asset = ASSETS[url.pathname];
  if (asset) return reply(asset[0], 200, asset[1]);
  if (!api) return json({ error: 'not_found' }, 404);
  if (typeof env.SOS_DASHBOARD_TOKEN !== 'string' || env.SOS_DASHBOARD_TOKEN.length < MIN_TOKEN_CHARS) {
    return json({ error: 'not_configured' }, 503);
  }
  if (!tokenMatches(request.headers.get('Authorization'), env.SOS_DASHBOARD_TOKEN)) {
    return json({ error: 'unauthorized' }, 401, { 'WWW-Authenticate': 'Bearer' });
  }
  if (api.ticket !== undefined && !isTicket(api.ticket)) return json({ error: 'bad_request', detail: 'invalid report id' }, 400);
  let days;
  let recent;
  if (api.name === 'history') {
    days = historyDays(url.searchParams);
    if (days === null) return json({ error: 'bad_request', detail: `days must be 1 to ${HISTORY_MAX_DAYS}` }, 400);
    recent = recentLimit(url.searchParams);
    if (recent === null) return json({ error: 'bad_request', detail: `recent must be 1 to ${RECENT_ROOMS_MAX}` }, 400);
  }
  try {
    if (api.name === 'summary') return json(await store.summary());
    if (api.name === 'history') return json(await store.history(days, recent));
    if (api.name === 'leaderboards') return json(store.leaderboards ? await store.leaderboards() : { available: false });
    if (api.name === 'incidents') return json(await store.incidents());
    if (api.name === 'incident_status') return await saveIncidentStatus(request, api.ticket, store);
    if (request.method === 'DELETE') {
      return (await store.deleteIncident(api.ticket)) ? json({ deleted: api.ticket }) : json({ error: 'not_found' }, 404);
    }
    const incident = await store.incident(api.ticket);
    if (!incident) return json({ error: 'not_found' }, 404);
    if (api.name === 'incident') return json(incident);
    if (api.name === 'incident_dump') {
      const dump = await store.incidentDump(api.ticket);
      if (!dump) return json({ error: 'not_found' }, 404);
      return reply(dump.bytes, 200, 'application/octet-stream',
        { 'Content-Disposition': `attachment; filename="${dumpDownloadName(incident)}"` });
    }
    return reply(incident.log_text, 200, 'text/plain; charset=utf-8',
      { 'Content-Disposition': `attachment; filename="${logDownloadName(incident)}"` });
  } catch (error) {
    log(`admin: store unavailable: ${error?.message ?? error}`);
    return json({ error: 'unavailable' }, 502);
  }
}

// The Durable Object's internal report routes; a WebSocket upgrade is never one, whatever its path.
export function internalIncidentRoute(request) {
  if (request.headers.get('Upgrade')?.toLowerCase() === 'websocket') return null;
  const { pathname } = new URL(request.url);
  if (pathname === '/incidents') return { kind: 'list' };
  const [ticket, rest, ...more] = pathname.startsWith('/incidents/') ? pathname.slice('/incidents/'.length).split('/') : [];
  if (!isTicket(ticket) || more.length > 0) return null;
  if (rest === undefined) return { kind: request.method === 'DELETE' ? 'delete' : 'one', ticket };
  if (rest === 'dump' && request.method === 'GET') return { kind: 'dump', ticket };
  return rest === 'status' && request.method === 'POST' ? { kind: 'status', ticket } : null;
}
