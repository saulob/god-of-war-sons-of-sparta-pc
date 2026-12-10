import { HISTORY_MAX_DAYS, RECENT_ROOMS_DEFAULT, RECENT_ROOMS_MAX, countryCode } from './metrics.js';

export const COUNTRY_HEADER = 'X-SOS-Edge-Country';
export const LIMITED_HEADER = 'X-SOS-Edge-Limited';
const MAX_LIMITED_COUNT = 1_000_000;
export const DEFAULT_HISTORY_DAYS = 30;
// days=N for 1..HISTORY_MAX_DAYS, else null; no parameter is the default range.
export function historyDays(params) {
  const text = params.get('days');
  if (text === null) return DEFAULT_HISTORY_DAYS;
  if (!/^[1-9][0-9]{0,2}$/.test(text)) return null;
  const days = Number(text);
  return days <= HISTORY_MAX_DAYS ? days : null;
}

// recent=N for 1..RECENT_ROOMS_MAX closed rooms, else null; no parameter is the default list.
export function recentLimit(params) {
  const text = params.get('recent');
  if (text === null) return RECENT_ROOMS_DEFAULT;
  if (!/^[1-9][0-9]?$/.test(text)) return null;
  const limit = Number(text);
  return limit <= RECENT_ROOMS_MAX ? limit : null;
}

// The Durable Object's internal metrics routes; a WebSocket upgrade is never one, whatever its path.
export function internalMetricsRoute(request) {
  if (request.headers.get('Upgrade')?.toLowerCase() === 'websocket') return null;
  const url = new URL(request.url);
  if (url.pathname === '/metrics/summary') return { kind: 'summary' };
  if (url.pathname === '/metrics/leaderboards') return { kind: 'leaderboards' };
  if (url.pathname === '/metrics/history') {
    const days = historyDays(url.searchParams);
    const recent = recentLimit(url.searchParams);
    return days === null || recent === null ? { kind: 'bad_request' } : { kind: 'history', days, recent };
  }
  return null;
}

export const edgeCountry = (cf) => countryCode(cf?.country);

// The request the lobby receives: any edge header from the client is replaced by the Worker's.
export function withEdgeCountry(request, cf = request.cf, limited = 0) {
  const headers = new Headers(request.headers);
  headers.set(COUNTRY_HEADER, edgeCountry(cf));
  if (limited > 0) headers.set(LIMITED_HEADER, String(limited));
  else headers.delete(LIMITED_HEADER);
  return new Request(request, { headers });
}

export function limitedCount(headers) {
  const count = Number(headers.get(LIMITED_HEADER));
  return Number.isInteger(count) && count > 0 ? Math.min(count, MAX_LIMITED_COUNT) : 0;
}
