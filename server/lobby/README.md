# Sons of Sparta Service

Cloudflare Worker + SQLite Durable Objects for the launcher's Bug Report page and the invitation-only Pit lobby. It
speaks the Dragon's Crown Pro incident protocol over WebSocket (`incident.file`, `incident.status`, `incident.read`,
`incident.feedback`, `incident.dump`, `incident.dump_end`) and serves a private `/admin` dashboard.

## Multiplayer

The same Worker now hosts the invitation-only two-player Pit lobby in a second SQLite Durable Object,
`SOSLobby` (`src/lobby`, migration `v2`). Released clients use `REPORTS` (`ReportObject`, migration `v1`) through `/ws`.
The lobby uses `/lobby` and additive SQL schema changes in its own database. Players can meet when their online protocol
(`build`) is the same; the game version (`image`, 1.00 or 1.01) must be a supported one and need not match. The private dashboard at `/admin` has
Dashboard and Bugs tabs under one `SOS_DASHBOARD_TOKEN` session. `/admin/multiplayer` opens the metrics tab.

An invitation lasts 60 seconds and ends with the invited player's last connection. `invite.hold`, sent by the launcher
when the player accepts there, keeps it for 180 seconds from the first hold, across disconnections and restarts of the
object, and offers it again at each sign-in until `invite.accept` takes it once. Only the invited player can hold, accept
or decline it; its host hears no refusal while it is held, and may invite another friend once its own 60 seconds pass.

## Files

- `src/worker.js`: Worker entry and the `ReportObject` Durable Object (binding `REPORTS`).
- `src/service.js`: the WebSocket session, in-memory budgets and operation dispatch.
- `src/incidents.js`: validation, SQLite store, receipts, statuses, player feedback and crash dump chunks.
- `src/admin.js`, `src/admin_page.js`: token-authenticated dashboard.
- `src/abuse.js`, `src/edge.js`, `src/sha256.js`: rate limits, IPv6 grouping and digests.
- `src/lobby/`: the Pit lobby, its Durable Object, relay, metrics and abuse protection.
- `local/`: headless local service used by the tests.
- `test/`: report, lobby, security, admin and Worker configuration tests.

## Local testing

```sh
npm test
```

Tests cover the three tagged clients, report database continuity, the integrated dashboard and lobby security.

## Deploying

Use the existing `sons-of-sparta-bug-report` Worker and dashboard secret. Run these commands from the repository root.

```powershell
.\tools\worker.ps1 -DryRun
.\tools\worker.ps1
```

The production launcher default is `wss://sons-of-sparta-bug-report.saulobenigno.workers.dev/ws`, compiled once in
`launcher/bug_report_link.cpp`. `user/bug_report_url.txt` and `SOS_BUG_REPORT_URL` are development/local overrides;
see [docs/BUG_REPORT.md](../../docs/BUG_REPORT.md). The private dashboard secret is never recorded here.

## Protocol

Requests: `{"op":"...","seq":N,...}`. Answers: `{"re":N,"code":"ok"|error,...}`. Text frames are limited to
160 Ki characters. Crash dumps are binary frames beginning `44 49 01 01` followed by up to 64 KiB of bytes; the
socket's own `incident.dump` call decides which report they append to.
