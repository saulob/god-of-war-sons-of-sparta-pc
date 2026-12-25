// The private dashboard (/admin): a static shell, its stylesheet and script, served same-origin under a strict CSP.
// The script keeps the token in memory, in this tab's sessionStorage only when asked, and sends it as a Bearer header.
export const ADMIN_HTML = String.raw`<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="referrer" content="no-referrer">
<meta name="robots" content="noindex, nofollow">
<title>Sons of Sparta Online Admin</title>
<link rel="stylesheet" href="/admin/app.css">
</head>
<body>
<header id="top" class="top">
  <div class="top-bar">
    <h1>Sons of Sparta PC · Online Admin</h1>
    <div id="session" class="session" hidden>
      <button id="menu-button" type="button" class="icon-button" aria-label="Dashboard session menu" aria-haspopup="true" aria-expanded="false" aria-controls="session-menu"><span class="bars" aria-hidden="true"></span></button>
      <div id="session-menu" class="menu" role="menu" aria-label="Dashboard session" hidden>
        <p class="menu-title">Dashboard session</p>
        <p id="session-state" class="muted"></p>
        <button id="signout" type="button" role="menuitem" class="quiet">Sign out</button>
      </div>
    </div>
  </div>
  <p class="muted">Dashboard: anonymous aggregate statistics of the online service, days in America/Sao_Paulo. Bugs: reports players sent from the launcher.</p>
</header>
<main id="main">
  <form id="login" class="panel login" autocomplete="off">
    <label for="token">Dashboard token</label>
    <input id="token" type="password" autocomplete="off" spellcheck="false" required>
    <label class="check"><input id="remember" type="checkbox"> Keep for this tab</label>
    <button type="submit">Open dashboard</button>
    <p id="login-error" class="error" role="alert"></p>
  </form>
  <section id="dash" hidden>
    <nav class="tabs" role="tablist" aria-label="Admin sections">
      <button id="tab-dashboard" type="button" role="tab" aria-selected="true" aria-controls="view-dashboard">Dashboard</button>
      <button id="tab-bugs" type="button" role="tab" aria-selected="false" aria-controls="view-bugs">Bugs <span id="bug-new-count" class="tab-count" title="Reports with status New">–</span></button>
      <button id="tab-leaderboards" type="button" role="tab" aria-selected="false" aria-controls="view-leaderboards">Leaderboards</button>
    </nav>
    <div id="view-dashboard" role="tabpanel" aria-labelledby="tab-dashboard">
    <div class="toolbar">
      <label for="range">Range</label>
      <select id="range">
        <option value="7">7 days</option>
        <option value="30" selected>30 days</option>
        <option value="90">90 days</option>
        <option value="365">365 days</option>
      </select>
      <button id="refresh" type="button">Refresh</button>
      <span id="status" class="muted" role="status"></span>
    </div>
    <div class="cards">
      <div class="card" tabindex="0" data-help="Players connected to the online service right now, counted once per connected account"><span class="label">Online now</span><span id="c-online" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Players currently occupying a seat in an online room"><span class="label">In rooms</span><span id="c-in-rooms" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Multiplayer rooms currently open"><span class="label">Open rooms</span><span id="c-rooms" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Signed-in accounts seen today"><span class="label">Unique players today</span><span id="c-unique" class="value">&ndash;</span></div>
      <div class="card" tabindex="0" data-help="Highest number of players online at the same time today"><span class="label">Peak today</span><span id="c-peak" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Online sessions started today, with reconnects inside the existing 10-minute deduplication window not counted again"><span class="label">Sessions today</span><span id="c-sessions" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Multiplayer rooms created today"><span class="label">Rooms today</span><span id="c-rooms-today" class="value">–</span></div>
      <div class="card" tabindex="0" data-help="Successful room joins today, not unique players, and the same player can contribute more than one join"><span class="label">Joins today</span><span id="c-joins-today" class="value">–</span></div>
    </div>
    <h2 class="section">Period comparison</h2>
    <div class="panel">
      <p id="compare-note" class="muted"></p>
      <div class="scroll"><table id="compare"></table></div>
    </div>
    <h2 class="section">Lobby health</h2>
    <div class="panel">
      <p class="muted">Sessions and who is connected now. They describe the service, not players.</p>
      <div class="cards" id="lobby-cards"></div>
      <div class="grid">
        <div id="d-build"></div>
        <div id="d-protocol"></div>
      </div>
      <div id="rejects"></div>
    </div>
    <h2 class="section">Connection health</h2>
    <div class="panel">
      <p id="health-note" class="muted"></p>
      <div class="cards" id="health"></div>
    </div>
    <h2 class="section">Room lifecycle</h2>
    <div class="panel">
      <p id="activity-note" class="muted"></p>
      <div class="cards" id="activity"></div>
      <div class="grid">
        <div id="d-occupancy"></div>
        <div id="d-lifetime"></div>
      </div>
    </div>
    <h2 class="section">Relay usage</h2>
    <div class="panel">
      <p id="relay-note" class="muted"></p>
      <div class="cards" id="relay-cards"></div>
    </div>
    <h2 class="section">Invitations</h2>
    <div class="panel">
      <p id="invitations-note" class="muted"></p>
      <div class="cards" id="invitation-cards"></div>
    </div>
    <h2 class="section">Abuse protection</h2>
    <details class="panel">
      <summary>Protection counters</summary>
      <div id="abuse"></div>
    </details>
    <h2 class="section">Historical activity</h2>
    <div class="panel">
      <h2>Usage over time</h2>
      <p class="muted">Highest value in each 15-minute interval; kept for 90 days.</p>
      <div id="usage" class="chart"></div>
    </div>
    <div>
      <div class="panel"><h2>Sessions by day</h2><div id="h-sessions" class="chart"></div></div>
      <div class="panel"><h2>Rooms created by day</h2><div id="h-rooms" class="chart"></div></div>
      <div class="panel"><h2>Successful joins by day</h2><div id="h-joins" class="chart"></div></div>
      <div class="panel"><h2>Peak online by day</h2><div id="h-peak-online" class="chart"></div></div>
      <div class="panel"><h2>Peak in rooms by day</h2><div id="h-peak-rooms" class="chart"></div></div>
    </div>
    <div class="panel">
      <h2>Daily totals</h2>
      <div class="scroll"><table id="daily"></table></div>
    </div>
    <h2 class="section">Platforms and countries</h2>
    <div class="grid">
      <div class="panel"><h2>Platform</h2><div id="d-platform"></div></div>
      <div class="panel"><h2>Port version</h2><div id="d-version"></div></div>
      <div class="panel"><h2>Country</h2><div id="d-country"></div></div>
    </div>
    <div class="panel notes">
      <h2>How to read this</h2>
      <ul>
        <li>Platform, version and country by day count sessions started. Online now counts connected accounts once each.</li>
        <li>Country comes from Cloudflare and is stored as a daily count.</li>
        <li>A room is counted when it closes. Occupancy is the largest party that reached its seats.</li>
        <li>Relay usage counts the frames and payload bytes the relay forwarded.</li>
        <li>Period comparison sets the selected range against the same number of preceding days.</li>
        <li>Distinct player counts use keyed pseudonyms. Bug Reports contain the report and files the player chose to send.</li>
      </ul>
    </div>
    </div>
    <div id="view-leaderboards" role="tabpanel" aria-labelledby="tab-leaderboards" hidden>
      <div class="toolbar">
        <button id="lb-refresh" type="button">Refresh</button>
        <span id="lb-status" class="muted" role="status"></span>
      </div>
      <p class="muted">Pit runs and trophies published for the Leaderboards. Every run counts once whoever played it; participants are counted per account. Clean results rank; ineligible ones are kept for these totals only. Names are never shown here.</p>
      <div id="lb-body"></div>
    </div>
    <div id="view-bugs" role="tabpanel" aria-labelledby="tab-bugs" hidden>
      <div class="panel">
        <p class="muted">Reports players sent from the launcher, newest first. The log of a report is stored as the player previewed it and is shown and downloaded exactly as stored. No account or address is kept with a report, and the newest 500 are kept.</p>
        <div class="bug-filters" role="group" aria-label="Report filters">
          <div class="field"><label for="bug-version">Launcher version</label><select id="bug-version"></select></div>
          <div class="field"><label for="bug-build">Game build</label><select id="bug-build"></select></div>
          <div class="field"><label for="bug-day">Date</label><input id="bug-day" type="date"></div>
          <div class="field"><label for="bug-status-filter">Status</label>
          <select id="bug-status-filter">
            <option value="">All statuses</option>
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
          </select></div>
          <div class="field"><label for="bug-feedback-filter">Player feedback</label>
          <select id="bug-feedback-filter">
            <option value="">All</option>
            <option value="pending">Awaiting response</option>
            <option value="fixed">Player confirmed fixed</option>
            <option value="not_fixed">Still happening</option>
          </select></div>
          <div class="bug-filter-actions">
            <button id="bug-refresh" type="button">Refresh</button>
            <span id="bug-count" class="bug-count" role="status"></span>
          </div>
        </div>
        <p id="bug-list-note" class="bug-list-note" role="status"></p>
        <div id="bug-list-scroll" class="scroll bug-list" tabindex="0" role="region" aria-label="Bug reports"><table id="bug-list"></table></div>
      </div>
      <div id="bug-detail" class="panel bug-detail" hidden>
        <a id="bug-back" class="back-link" href="#bug-list-scroll">Back to report list</a>
        <div class="toolbar bug-header">
          <h2 id="bug-title" tabindex="-1"></h2>
          <button id="bug-download" type="button">Download log</button>
          <button id="bug-download-dump" type="button" hidden>Download minidump</button>
          <button id="bug-copy" type="button" class="quiet">Copy log</button>
          <span id="bug-note" class="muted" role="status"></span>
          <button id="bug-close" type="button" class="quiet bug-close">Close report</button>
        </div>
        <p id="bug-text" class="bug-text"></p>
        <dl id="bug-facts" class="bug-facts"></dl>
        <h3>Report status</h3>
        <div class="bug-status-form">
          <label for="bug-status">Status</label>
          <select id="bug-status">
            <option value="new">New</option>
            <option value="investigating">Investigating</option>
            <option value="awaiting_player_test">Awaiting player test</option>
            <option value="fixed">Fixed</option>
            <option value="cannot_reproduce">Cannot reproduce</option>
            <option value="duplicate">Duplicate</option>
            <option value="not_a_bug">Not a bug</option>
            <option value="closed">Closed</option>
          </select>
          <p id="bug-status-meaning" class="muted"></p>
          <div id="bug-feedback" class="bug-feedback" hidden>
            <h3>Player feedback</h3>
            <p id="bug-feedback-state" class="bug-feedback-state"></p>
            <dl id="bug-feedback-facts" class="bug-facts"></dl>
          </div>
          <div id="bug-fixed-field" class="bug-status-field" hidden>
            <label for="bug-fixed">Fixed in version</label>
            <input id="bug-fixed" type="text" maxlength="32" autocomplete="off" placeholder="0.9.3">
          </div>
          <div class="bug-status-field">
            <label for="bug-message">Message to player</label>
            <textarea id="bug-message" rows="3" maxlength="500"></textarea>
          </div>
          <div class="toolbar">
            <button id="bug-status-save" type="button">Save status</button>
            <span id="bug-status-note" class="muted" role="status"></span>
          </div>
        </div>
        <h3 id="bug-log-name"></h3>
        <p class="muted bug-snapshot">This is the sanitized log snapshot captured when the report was sent. Previous report IDs may appear if they were already present in the selected log.</p>
        <pre id="bug-log" class="bug-log" tabindex="0"></pre>
        <a id="bug-back-end" class="back-link bug-back-end" href="#bug-list-scroll">Back to report list</a>
        <div class="bug-danger">
          <h3>Delete report</h3>
          <p class="muted">Permanently removes this report, its log and the status its player sees. Meant for test and unwanted reports.</p>
          <button id="bug-delete" type="button" class="danger">Delete report</button>
        </div>
      </div>
    </div>
  </section>
</main>
<div id="delete-backdrop" class="backdrop" hidden>
  <div id="delete-dialog" class="dialog" role="alertdialog" aria-modal="true" aria-labelledby="delete-title" aria-describedby="delete-text">
    <h2 id="delete-title"></h2>
    <p id="delete-text">This removes the stored report and log and cannot be undone.</p>
    <p id="delete-error" class="error" role="alert"></p>
    <div class="dialog-actions">
      <button id="delete-cancel" type="button" class="quiet">Cancel</button>
      <button id="delete-confirm" type="button" class="danger">Delete report</button>
    </div>
  </div>
</div>
<div id="tip" class="tip" hidden></div>
<script src="/admin/app.js"></script>
</body>
</html>
`;

export const ADMIN_CSS = String.raw`:root {
  color-scheme: light;
  --surface-0: #f3f3f1;
  --surface-1: #fcfcfb;
  --border: #dcdbd6;
  --grid: #e7e6e2;
  --text-primary: #0b0b0b;
  --text-secondary: #52514e;
  --text-muted: #6d6c67;
  --accent: #2a78d6;
  --series-1: #2a78d6;
  --series-2: #eb6834;
  --series-3: #1baf7a;
  --error: #b42318;
  --tone-warn: #b7791f;
  --tone-clear: #a16207;
  --tone-wait: #7a5af5;
  --row-hover: #f0efeb;
}
@media (prefers-color-scheme: dark) {
  :root:where(:not([data-theme="light"])) {
    color-scheme: dark;
    --surface-0: #111110;
    --surface-1: #1a1a19;
    --border: #34332f;
    --grid: #2a2a27;
    --text-primary: #f0efec;
    --text-secondary: #c3c2b7;
    --text-muted: #9a998f;
    --accent: #3987e5;
    --series-1: #3987e5;
    --series-2: #d95926;
    --series-3: #199e70;
    --error: #f97066;
    --tone-warn: #d69e2e;
    --tone-clear: #e3b341;
    --tone-wait: #a593f8;
    --row-hover: #222220;
  }
}
:root[data-theme="dark"] {
  color-scheme: dark;
  --surface-0: #111110;
  --surface-1: #1a1a19;
  --border: #34332f;
  --grid: #2a2a27;
  --text-primary: #f0efec;
  --text-secondary: #c3c2b7;
  --text-muted: #9a998f;
  --accent: #3987e5;
  --series-1: #3987e5;
  --series-2: #d95926;
  --series-3: #199e70;
  --error: #f97066;
  --tone-warn: #d69e2e;
  --tone-clear: #e3b341;
  --tone-wait: #a593f8;
  --row-hover: #222220;
}
* { box-sizing: border-box; }
[hidden] { display: none !important; }
html { -webkit-text-size-adjust: 100%; }
body {
  margin: 0;
  background: var(--surface-0);
  color: var(--text-primary);
  font: 15px/1.45 system-ui, -apple-system, "Segoe UI", Roboto, sans-serif;
}
.top, main { max-width: 1120px; margin: 0 auto; padding: 0 16px; }
.top.wide, main.wide { max-width: 1480px; }
.top { padding-top: 24px; }
.top-bar { display: flex; align-items: flex-start; justify-content: space-between; gap: 12px; }
h1 { font-size: 22px; margin: 0 0 4px; min-width: 0; }
.session { position: relative; flex: none; }
.icon-button { padding: 8px 10px; background: transparent; color: var(--text-secondary); border-color: var(--border); line-height: 0; }
.icon-button[aria-expanded="true"] { color: var(--text-primary); border-color: var(--accent); }
.bars, .bars::before, .bars::after { display: block; width: 18px; height: 2px; border-radius: 1px; background: currentColor; }
.bars { position: relative; }
.bars::before, .bars::after { content: ""; position: absolute; left: 0; }
.bars::before { top: -6px; }
.bars::after { top: 6px; }
.menu { position: absolute; right: 0; top: calc(100% + 6px); z-index: 20; width: 260px; padding: 12px; background: var(--surface-1); border: 1px solid var(--border); border-radius: 10px; box-shadow: 0 6px 20px rgba(0, 0, 0, .18); }
.menu-title { margin: 0 0 4px; font-weight: 600; }
.menu .muted { margin: 0 0 12px; }
.menu button { width: 100%; }
h2 { font-size: 15px; margin: 0 0 8px; }
h2.section { font-size: 17px; margin: 24px 0 10px; }
.up { color: var(--series-3); }
.down { color: var(--error); }
.muted { color: var(--text-muted); margin: 0 0 12px; font-size: 13px; }
.panel {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 16px;
  margin: 0 0 16px;
  min-width: 0;
}
.login { max-width: 420px; display: grid; gap: 10px; }
.check { display: flex; gap: 8px; align-items: center; color: var(--text-secondary); }
input[type="password"], input[type="date"], select {
  font: inherit;
  padding: 8px 10px;
  border: 1px solid var(--border);
  border-radius: 6px;
  background: var(--surface-0);
  color: var(--text-primary);
  width: 100%;
}
select, input[type="date"] { width: auto; }
button {
  font: inherit;
  padding: 8px 14px;
  border-radius: 6px;
  border: 1px solid var(--accent);
  background: var(--accent);
  color: #fff;
  cursor: pointer;
}
button.quiet { background: transparent; color: var(--text-secondary); border-color: var(--border); }
.error { color: var(--error); margin: 0; min-height: 1.2em; }
.toolbar { display: flex; flex-wrap: wrap; gap: 10px; align-items: center; margin: 0 0 16px; }
.toolbar #status { flex: 1; margin: 0; }
.cards { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 12px; margin: 0 0 8px; }
.card {
  background: var(--surface-1);
  border: 1px solid var(--border);
  border-radius: 10px;
  padding: 14px 16px;
  display: flex;
  flex-direction: column;
}
.card[data-help] { cursor: help; }
.card[data-help]:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.card .label { color: var(--text-secondary); font-size: 13px; }
.card .value { font-size: 30px; font-weight: 600; font-variant-numeric: tabular-nums; overflow-wrap: anywhere; }
.card .delta { color: var(--text-muted); font-size: 12px; }
.card.clear { border-color: var(--tone-clear); }
.card.clear .value { color: var(--tone-clear); }
.card.defeat { border-color: var(--error); }
.card.defeat .value { color: var(--error); }
.card .value svg { width: 0.7em; height: 0.7em; margin-left: 8px; fill: currentColor; vertical-align: baseline; }
.card .value svg .cut { fill: var(--surface-1); }
.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(280px, 1fr)); gap: 16px; }
.grid .panel { margin: 0 0 16px; }
.chart svg { display: block; width: 100%; height: auto; }
.chart .axis { fill: var(--text-muted); font-size: 11px; }
.chart .gridline { stroke: var(--grid); stroke-width: 1; }
.chart .baseline { stroke: var(--border); stroke-width: 1; }
.chart .line { fill: none; stroke-width: 2; stroke-linejoin: round; }
.chart .s1 { stroke: var(--series-1); }
.chart .s2 { stroke: var(--series-2); }
.chart .s3 { stroke: var(--series-3); }
.chart .bar { fill: var(--series-1); }
.chart .bar:hover { opacity: 0.8; }
.chart .value-label { fill: var(--text-secondary); font-size: 10px; font-variant-numeric: tabular-nums; }
.chart .cursor { stroke: var(--text-muted); stroke-width: 1; }
.chart .hit { fill: transparent; }
.legend { display: flex; flex-wrap: wrap; gap: 14px; margin: 0 0 8px; color: var(--text-secondary); font-size: 13px; }
.legend i { display: inline-block; width: 14px; height: 3px; border-radius: 2px; margin-right: 6px; vertical-align: middle; }
.legend .k1 { background: var(--series-1); }
.legend .k2 { background: var(--series-2); }
.legend .k3 { background: var(--series-3); }
.dist h3 { font-size: 12px; font-weight: 600; color: var(--text-secondary); margin: 10px 0 6px; text-transform: uppercase; letter-spacing: .04em; }
.row { display: grid; grid-template-columns: minmax(0, 9em) 1fr auto; gap: 8px; align-items: center; margin: 4px 0; font-size: 13px; }
.row .name { overflow: hidden; text-overflow: ellipsis; white-space: nowrap; color: var(--text-primary); }
.row .track { height: 8px; border-radius: 4px; background: var(--grid); overflow: hidden; }
.row .fill { display: block; height: 100%; border-radius: 4px; background: var(--series-1); }
.row .count { font-variant-numeric: tabular-nums; color: var(--text-secondary); }
.empty { color: var(--text-muted); font-size: 13px; margin: 4px 0; }
.scroll { overflow-x: auto; }
table { border-collapse: collapse; width: 100%; font-size: 13px; font-variant-numeric: tabular-nums; }
th, td { padding: 6px 8px; text-align: right; border-bottom: 1px solid var(--grid); white-space: nowrap; }
th:first-child, td:first-child { text-align: left; }
th { color: var(--text-secondary); font-weight: 600; }
details summary { cursor: pointer; font-weight: 600; }
.tabs { display: flex; flex-wrap: wrap; gap: 6px; align-items: center; margin: 0 0 16px; border-bottom: 1px solid var(--border); }
.tabs button[role="tab"] { background: transparent; color: var(--text-secondary); border: 0; border-bottom: 3px solid transparent; border-radius: 0; padding: 8px 14px; }
.tabs button[role="tab"][aria-selected="true"] { color: var(--text-primary); border-bottom-color: var(--accent); font-weight: 600; }
.tabs .quiet { margin-left: auto; }
.tab-count { display: inline-block; min-width: 2.2em; margin-left: 4px; padding: 0 6px; border-radius: 999px; border: 1px solid var(--border); font-size: 12px; line-height: 1.5; text-align: center; font-variant-numeric: tabular-nums; color: var(--text-muted); }
.tab-count.active { background: var(--accent); border-color: var(--accent); color: #fff; font-weight: 600; }
.bug-feedback { margin: 0 0 24px; }
.bug-feedback-state { margin: 0 0 8px; font-weight: 600; }
.bug-feedback .bug-facts { margin: 0; }
.bug-filters { display: flex; flex-wrap: wrap; align-items: flex-end; gap: 10px 14px; margin: 0 0 12px; padding: 12px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 8px; }
.field { display: flex; flex-direction: column; gap: 4px; min-width: 0; }
.field label { font-size: 12px; font-weight: 600; color: var(--text-secondary); }
.field select, .field input { padding: 6px 8px; min-width: 8.5em; max-width: 100%; }
.bug-filter-actions { display: flex; align-items: center; gap: 12px; margin-left: auto; }
.bug-filter-actions button { padding: 6px 14px; }
.bug-count { color: var(--text-secondary); font-size: 13px; font-variant-numeric: tabular-nums; white-space: nowrap; }
.bug-list-note { margin: 0 0 8px; font-size: 13px; color: var(--text-secondary); }
.bug-list-note:empty { display: none; }
.badge { display: inline-flex; align-items: center; gap: 6px; padding: 0 8px; border: 1px solid var(--border); font-size: 12px; line-height: 18px; white-space: nowrap; color: var(--text-primary); }
.badge::before { content: ""; flex: none; width: 7px; height: 7px; border-radius: 50%; background: var(--text-muted); }
.status-badge { border-radius: 4px; background: var(--surface-0); }
.status-badge.new { border-color: var(--accent); font-weight: 600; }
.status-badge.new::before { background: var(--accent); }
.status-badge.investigating::before { background: var(--tone-warn); }
.status-badge.awaiting_player_test::before { background: var(--tone-wait); }
.status-badge.fixed::before { background: var(--series-3); }
.status-badge.cannot_reproduce, .status-badge.duplicate, .status-badge.not_a_bug, .status-badge.closed { color: var(--text-secondary); }
.feedback-badge { border-radius: 999px; }
.feedback-badge.pending::before { background: var(--tone-wait); }
.feedback-badge.fixed { border-color: var(--series-3); font-weight: 600; }
.feedback-badge.fixed::before { background: var(--series-3); }
.feedback-badge.not_fixed { border-color: var(--error); font-weight: 600; }
.feedback-badge.not_fixed::before { background: var(--error); }
.bug-detail h2 { margin: 0; }
.bug-list { max-height: max(260px, calc(100vh - 220px)); overflow-y: auto; border: 1px solid var(--border); border-radius: 8px; }
.bug-list:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
#bug-list th, #bug-list td { padding: 7px 10px; text-align: left; vertical-align: top; }
#bug-list tr:last-child td { border-bottom: 0; }
#bug-list thead th { position: sticky; top: 0; z-index: 1; background: var(--surface-1); box-shadow: inset 0 -1px 0 var(--border); font-size: 12px; }
#bug-list td.col-id, #bug-list td.col-status, #bug-list td.col-feedback, #bug-list td.col-submitted, #bug-list td.col-launcher { width: 1%; }
#bug-list td.col-build, #bug-list td.col-os { white-space: normal; overflow-wrap: anywhere; }
#bug-list td.col-build { min-width: 8em; max-width: 13em; }
#bug-list td.col-os { min-width: 7em; max-width: 11em; }
#bug-list td.col-submitted { color: var(--text-secondary); }
#bug-list td.bug-summary { white-space: normal; overflow-wrap: anywhere; width: 100%; min-width: 16em; color: var(--text-secondary); }
@media (max-width: 1000px) {
  #bug-list .col-os { display: none; }
}
@media (max-width: 760px) {
  #bug-list .col-launcher { display: none; }
  #bug-list td.bug-summary { min-width: 12em; }
}
#bug-list tbody tr:hover td { background: var(--row-hover); }
#bug-list tr.selected td { background: var(--grid); }
#bug-list tr.selected td:first-child { box-shadow: inset 3px 0 0 var(--accent); }
button.ticket { padding: 0; background: transparent; border: 0; border-radius: 2px; color: var(--accent); font-weight: 600; text-decoration: none; font-variant-numeric: tabular-nums; }
button.ticket:hover { text-decoration: underline; }
button.ticket:focus-visible, .back-link:focus-visible { outline: 2px solid var(--accent); outline-offset: 2px; }
.back-link { display: inline-block; margin: 0 0 12px; color: var(--accent); font-size: 13px; font-weight: 600; text-decoration: none; }
.back-link::before { content: "\2190\00a0"; }
.back-link:hover { text-decoration: underline; }
.bug-back-end { margin: 16px 0 0; }
#bug-title:focus { outline: none; }
.bug-detail { margin-top: 16px; scroll-margin-top: 12px; }
.bug-header { margin-bottom: 20px; }
#bug-list td.col-outcome { max-width: 10em; white-space: normal; }
.bug-close { margin-left: auto; }
.bug-detail h3 { font-size: 14px; margin: 0 0 4px; }
.bug-text { white-space: pre-wrap; overflow-wrap: anywhere; margin: 0 0 24px; }
.bug-facts { display: grid; grid-template-columns: max-content 1fr; gap: 4px 12px; margin: 0 0 24px; font-size: 13px; }
.bug-snapshot { margin-bottom: 8px; }
.bug-status-form { margin: 0 0 24px; }
.bug-status-form > .muted { margin: 4px 0 12px; }
.bug-status-form .toolbar { margin: 12px 0 0; }
.bug-status-field { display: flex; flex-direction: column; gap: 4px; margin: 0 0 12px; }
.bug-status-field[hidden] { display: none; }
.bug-status-field input { max-width: 200px; }
.bug-status-field textarea { max-width: 640px; font: inherit; }
.bug-facts dt { color: var(--text-secondary); }
.bug-facts dd { margin: 0; overflow-wrap: anywhere; }
.bug-danger { margin: 28px 0 0; padding: 16px 0 0; border-top: 1px solid var(--border); }
.bug-danger .muted { margin: 0 0 10px; }
button.danger { background: var(--error); border-color: var(--error); color: #fff; }
.backdrop { position: fixed; inset: 0; z-index: 30; display: flex; align-items: center; justify-content: center; padding: 16px; background: rgba(0, 0, 0, .5); }
.dialog { width: 100%; max-width: 420px; padding: 20px; background: var(--surface-1); border: 1px solid var(--border); border-radius: 10px; }
.dialog h2 { font-size: 17px; margin: 0 0 8px; overflow-wrap: anywhere; }
.dialog p { margin: 0 0 12px; color: var(--text-secondary); }
.dialog p.error { margin: 0 0 12px; }
.dialog-actions { display: flex; flex-wrap: wrap; justify-content: flex-end; gap: 10px; }
.bug-log { max-height: 480px; overflow: auto; margin: 0; padding: 10px; background: var(--surface-0); border: 1px solid var(--border); border-radius: 6px; font: 12px/1.45 ui-monospace, Consolas, monospace; white-space: pre; }
.notes ul { margin: 0; padding-left: 18px; color: var(--text-secondary); font-size: 13px; }
.notes li { margin: 4px 0; }
.tip {
  position: fixed;
  pointer-events: none;
  background: var(--surface-1);
  color: var(--text-primary);
  border: 1px solid var(--border);
  border-radius: 6px;
  padding: 6px 8px;
  font-size: 12px;
  box-shadow: 0 2px 8px rgba(0, 0, 0, .15);
  z-index: 10;
  white-space: nowrap;
}
`;

export const ADMIN_JS = String.raw`(function () {
  'use strict';
  var KEY = 'sos-bug-report-token';
  var VIEW_KEY = 'sos-dashboard-view';
  var ZONE = 'America/Sao_Paulo';
  var SVG = 'http://www.w3.org/2000/svg';
  var token = '';
  var kept = false;
  var menuOpen = false;
  var deleteTicket = '';
  var deleting = false;
  var timer = null;
  var $ = function (id) { return document.getElementById(id); };
  var regionNames = null;
  try { regionNames = new Intl.DisplayNames(['en'], { type: 'region' }); } catch (e) { regionNames = null; }
  var timeLabel = new Intl.DateTimeFormat('en-GB', { timeZone: ZONE, day: 'numeric', month: 'short', hour: '2-digit', minute: '2-digit' });
  var dayLabel = new Intl.DateTimeFormat('en-GB', { timeZone: 'UTC', day: 'numeric', month: 'short' });
  var ABUSE = {
    ws_upgrade_accepted: 'WebSocket upgrades accepted', ws_upgrade_limited: 'WebSocket upgrades refused at the edge',
    ws_upgrade_ip_cap: 'WebSocket upgrades refused: too many sockets from one address', hello_accepted: 'Sign-ins accepted',
    hello_reconnect_deduped: 'Reconnects not counted as new sessions', hello_limited: 'Sign-ins refused: too many',
    room_host_accepted: 'Rooms created', room_host_limited: 'Room creations refused', room_join_limited: 'Room joins refused',
    invite_limited: 'Invitations refused: too many', room_resume_limited: 'Room resumes refused: too many',
    relay_abuse_closed: 'Relay connections closed for abuse', relay_backpressure_drop: 'Relay frames dropped: recipient buffer full',
    lobby_abuse_closed: 'Lobby connections closed for repeated refusals',
    ws_preauth_closed: 'Connections closed: too many frames before sign-in'
  };
  var REJECTS = { proto: 'Different lobby protocol', bad_game: 'Unsupported game', bad_image: 'Unsupported game build',
    version_mismatch: 'Incompatible online build' };

  function readStored(key) {
    try { return sessionStorage.getItem(key) || ''; } catch (e) { return ''; }
  }
  function writeStored(key, value) {
    try { if (value) sessionStorage.setItem(key, value); else sessionStorage.removeItem(key); } catch (e) { /* storage blocked */ }
  }
  function storeToken(value) {
    writeStored(KEY, value);
    writeStored('sos-dashboard-token', '');
    kept = Boolean(value) && readStored(KEY) === value;
    if (!kept) writeStored(VIEW_KEY, '');
  }

  function el(tag, cls, text) {
    var node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined) node.textContent = text;
    return node;
  }
  function svg(tag, attrs) {
    var node = document.createElementNS(SVG, tag);
    for (var k in attrs) node.setAttribute(k, attrs[k]);
    return node;
  }
  function clear(node) { while (node.firstChild) node.removeChild(node.firstChild); }
  function fmt(n) { return Number(n || 0).toLocaleString('en-US'); }
  function dayText(day) { return dayLabel.format(new Date(day + 'T12:00:00Z')); }
  function countryText(code) {
    if (code === 'Unknown' || code === 'Other' || !regionNames) return code;
    try { return code + ' · ' + regionNames.of(code); } catch (e) { return code; }
  }

  function AuthError() {}

  function request(path, body, method) {
    return fetch(path, { method: method || (body ? 'POST' : 'GET'), body: body, headers: { Authorization: 'Bearer ' + token }, cache: 'no-store', credentials: 'omit' })
      .then(function (r) {
        if (r.status === 401) throw new AuthError();
        if (!r.ok) {
          var failure = new Error('The service answered ' + r.status + '.');
          failure.status = r.status;
          throw failure;
        }
        return r;
      });
  }
  function api(path) {
    return request(path).then(function (r) { return r.json(); });
  }

  var tip = $('tip');
  function showTip(event, lines) {
    clear(tip);
    lines.forEach(function (line, i) { tip.appendChild(el('div', i ? '' : 'tip-head', line)); });
    tip.hidden = false;
    var x = event.clientX + 14;
    var y = event.clientY + 14;
    var w = tip.offsetWidth;
    var h = tip.offsetHeight;
    if (x + w > window.innerWidth - 8) x = event.clientX - w - 14;
    if (y + h > window.innerHeight - 8) y = event.clientY - h - 14;
    tip.style.left = Math.max(8, x) + 'px';
    tip.style.top = Math.max(8, y) + 'px';
  }
  function hideTip() { tip.hidden = true; }

  Array.prototype.forEach.call(document.querySelectorAll('.card[data-help]'), function (card) {
    var help = card.getAttribute('data-help');
    card.addEventListener('mousemove', function (event) { showTip(event, [help]); });
    card.addEventListener('mouseleave', hideTip);
    card.addEventListener('focus', function () {
      var box = card.getBoundingClientRect();
      showTip({ clientX: box.left, clientY: box.bottom - 14 }, [help]);
    });
    card.addEventListener('blur', hideTip);
  });

  function niceMax(v) {
    if (v <= 4) return 4;
    var p = Math.pow(10, Math.floor(Math.log10(v)));
    var steps = [1, 2, 2.5, 5, 10];
    for (var i = 0; i < steps.length; i++) if (steps[i] * p >= v) return steps[i] * p;
    return 10 * p;
  }

  function frame(width, height, max, pad) {
    var root = svg('svg', { viewBox: '0 0 ' + width + ' ' + height, role: 'img' });
    for (var i = 0; i <= 4; i++) {
      var y = pad.top + (height - pad.top - pad.bottom) * (1 - i / 4);
      root.appendChild(svg('line', { x1: pad.left, x2: width - pad.right, y1: y, y2: y, 'class': i ? 'gridline' : 'baseline' }));
      var label = svg('text', { x: pad.left - 6, y: y + 4, 'text-anchor': 'end', 'class': 'axis' });
      label.textContent = fmt(Math.round(max * i / 4));
      root.appendChild(label);
    }
    return root;
  }

  var SERIES = [
    { key: 'online', label: 'Online', cls: 's1', key_cls: 'k1' },
    { key: 'in_rooms', label: 'In rooms', cls: 's2', key_cls: 'k2' },
    { key: 'rooms', label: 'Open rooms', cls: 's3', key_cls: 'k3' }
  ];

  function usageChart(node, history) {
    clear(node);
    var samples = history.samples;
    if (!samples.length) { node.appendChild(el('p', 'empty', 'No samples in this range yet.')); return; }
    var step = history.sample_ms;
    var byBucket = {};
    samples.forEach(function (s) { byBucket[s.bucket] = s; });
    var start = samples[0].bucket;
    var end = Math.max(samples[samples.length - 1].bucket, history.generated - (history.generated % step));
    var points = [];
    for (var b = start; b <= end; b += step) points.push(byBucket[b] || { bucket: b, online: 0, in_rooms: 0, rooms: 0 });
    var legend = el('div', 'legend');
    SERIES.forEach(function (s) {
      var item = el('span');
      item.appendChild(el('i', s.key_cls));
      item.appendChild(document.createTextNode(s.label));
      legend.appendChild(item);
    });
    node.appendChild(legend);
    var W = 900, H = 260, pad = { top: 10, right: 12, bottom: 26, left: 44 };
    var max = niceMax(Math.max.apply(null, points.map(function (p) { return Math.max(p.online, p.in_rooms, p.rooms); })));
    var root = frame(W, H, max, pad);
    var plotW = W - pad.left - pad.right;
    var plotH = H - pad.top - pad.bottom;
    var n = points.length;
    var xAt = function (i) { return pad.left + (n === 1 ? plotW / 2 : plotW * i / (n - 1)); };
    var yAt = function (v) { return pad.top + plotH * (1 - v / max); };
    var ticks = Math.min(6, n);
    for (var t = 0; t < ticks; t++) {
      var i = ticks === 1 ? 0 : Math.round((n - 1) * t / (ticks - 1));
      var label = svg('text', { x: xAt(i), y: H - 8, 'text-anchor': t === 0 ? 'start' : t === ticks - 1 ? 'end' : 'middle', 'class': 'axis' });
      label.textContent = timeLabel.format(points[i].bucket);
      root.appendChild(label);
    }
    SERIES.slice().reverse().forEach(function (s) {
      var d = points.map(function (p, i) { return (i ? 'L' : 'M') + xAt(i).toFixed(1) + ' ' + yAt(p[s.key]).toFixed(1); }).join('');
      root.appendChild(svg('path', { d: d, 'class': 'line ' + s.cls }));
    });
    var cursor = svg('line', { y1: pad.top, y2: pad.top + plotH, 'class': 'cursor', visibility: 'hidden' });
    root.appendChild(cursor);
    var hit = svg('rect', { x: pad.left, y: pad.top, width: plotW, height: plotH, 'class': 'hit' });
    root.appendChild(hit);
    hit.addEventListener('mousemove', function (event) {
      var box = root.getBoundingClientRect();
      var x = (event.clientX - box.left) * W / box.width;
      var i = Math.max(0, Math.min(n - 1, Math.round((x - pad.left) / plotW * (n - 1))));
      cursor.setAttribute('x1', xAt(i));
      cursor.setAttribute('x2', xAt(i));
      cursor.setAttribute('visibility', 'visible');
      var p = points[i];
      showTip(event, [timeLabel.format(p.bucket)].concat(SERIES.map(function (s) { return s.label + ': ' + fmt(p[s.key]); })));
    });
    hit.addEventListener('mouseleave', function () { cursor.setAttribute('visibility', 'hidden'); hideTip(); });
    node.appendChild(root);
  }

  function barChart(node, daily, key, metric) {
    clear(node);
    var W = 900, H = 200, pad = { top: 22, right: 12, bottom: 26, left: 44 };
    var labelled = daily.length <= 30;
    var max = niceMax(Math.max.apply(null, daily.map(function (d) { return d[key]; })));
    var root = frame(W, H, max, pad);
    var plotW = W - pad.left - pad.right;
    var plotH = H - pad.top - pad.bottom;
    var slot = plotW / daily.length;
    var gap = Math.min(2, slot * 0.2);
    daily.forEach(function (d, i) {
      var h = plotH * d[key] / max;
      var x = pad.left + slot * i + gap / 2;
      var w = Math.max(1, slot - gap);
      if (h > 0) {
        var r = Math.min(4, w / 2, h);
        var y = pad.top + plotH - h;
        var path = 'M' + x + ' ' + (pad.top + plotH) + 'V' + (y + r) + 'Q' + x + ' ' + y + ' ' + (x + r) + ' ' + y +
          'H' + (x + w - r) + 'Q' + (x + w) + ' ' + y + ' ' + (x + w) + ' ' + (y + r) + 'V' + (pad.top + plotH) + 'Z';
        root.appendChild(svg('path', { d: path, 'class': 'bar' }));
        if (labelled) {
          var value = svg('text', { x: x + w / 2, y: y - 5, 'text-anchor': 'middle', 'class': 'value-label' });
          value.textContent = fmt(d[key]);
          root.appendChild(value);
        }
      }
      var hit = svg('rect', { x: pad.left + slot * i, y: pad.top, width: slot, height: plotH, 'class': 'hit' });
      hit.addEventListener('mousemove', function (event) { showTip(event, [dayText(d.day), metric + ': ' + fmt(d[key])]); });
      hit.addEventListener('mouseleave', hideTip);
      root.appendChild(hit);
    });
    var ticks = Math.min(6, daily.length);
    for (var t = 0; t < ticks; t++) {
      var i = ticks === 1 ? 0 : Math.round((daily.length - 1) * t / (ticks - 1));
      var label = svg('text', { x: pad.left + slot * (i + 0.5), y: H - 8, 'text-anchor': 'middle', 'class': 'axis' });
      label.textContent = dayText(daily[i].day);
      root.appendChild(label);
    }
    node.appendChild(root);
  }

  function rows(node, title, items, name) {
    var box = el('div', 'dist');
    box.appendChild(el('h3', '', title));
    var total = items.reduce(function (a, b) { return a + b.count; }, 0);
    if (!(total > 0)) {
      box.appendChild(el('p', 'empty', 'No data yet'));
      node.appendChild(box);
      return;
    }
    var top = Math.max.apply(null, items.map(function (i) { return i.count; }));
    items.slice(0, 12).forEach(function (item) {
      var row = el('div', 'row');
      var label = name ? name(item.value) : item.value;
      row.appendChild(el('span', 'name', label)).title = label;
      var track = el('span', 'track');
      var fill = el('span', 'fill');
      fill.style.width = (item.count > 0 ? Math.max(2, 100 * item.count / top) : 0) + '%';
      track.appendChild(fill);
      row.appendChild(track);
      row.appendChild(el('span', 'count', fmt(item.count) + ' · ' + Math.round(100 * item.count / total) + '%'));
      box.appendChild(row);
    });
    if (items.length > 12) box.appendChild(el('p', 'empty', (items.length - 12) + ' more not shown'));
    node.appendChild(box);
  }

  function distribution(id, live, range, days, name) {
    var node = $(id);
    clear(node);
    rows(node, 'Now · players online', live, name);
    rows(node, 'Sessions · last ' + days + ' days', range, name);
  }

  function table(node, head, body, rowClass, columns) {
    clear(node);
    var thead = el('thead');
    var tr = el('tr');
    head.forEach(function (h, i) { tr.appendChild(el('th', columns ? columns[i] : '', h)); });
    thead.appendChild(tr);
    node.appendChild(thead);
    var tbody = el('tbody');
    body.forEach(function (cells, i) {
      var row = el('tr', rowClass ? rowClass(i) : '');
      cells.forEach(function (c, i) {
        var td = typeof c === 'string' ? el('td', '', c) : c;
        if (columns && columns[i]) td.className = td.className ? td.className + ' ' + columns[i] : columns[i];
        row.appendChild(td);
      });
      tbody.appendChild(row);
    });
    node.appendChild(tbody);
    return tbody;
  }

  function changeCell(c) {
    var td = el('td');
    if (c.change === null) { td.textContent = c.current > 0 ? 'new' : '-'; return td; }
    var diff = c.current - c.previous;
    td.className = diff > 0 ? 'up' : diff < 0 ? 'down' : '';
    td.textContent = (diff > 0 ? '+' : '') + fmt(diff) + ' (' + (c.change > 0 ? '+' : '') + c.change + '%)';
    return td;
  }

  var COMPARE = [['sessions', 'Sessions'], ['rooms_created', 'Rooms created'], ['joins', 'Successful joins'],
    ['rooms_with_guest', 'Rooms with a guest'], ['unique_players', 'Unique players'], ['peak_online', 'Peak online'], ['peak_in_rooms', 'Peak in rooms']];

  function shiftDay(day, offset) {
    var date = new Date(day + 'T12:00:00Z');
    date.setUTCDate(date.getUTCDate() + offset);
    return date.toISOString().slice(0, 10);
  }

  function comparison(history) {
    $('compare-note').textContent = history.first + ' to ' + history.last + ' compared with ' + shiftDay(history.first, -history.days) +
      ' to ' + shiftDay(history.first, -1) + '.';
    table($('compare'), ['Metric', 'This period', 'Previous period', 'Change'], COMPARE.map(function (m) {
      var c = history.comparison[m[0]];
      return [m[1], fmt(c.current), fmt(c.previous), changeCell(c)];
    }));
  }

  function deltaText(c) {
    if (c.change === null) return 'Previous period ' + fmt(c.previous);
    return 'Previous period ' + fmt(c.previous) + ' · ' + (c.change > 0 ? '+' : '') + c.change + '%';
  }

  function card(label, value, change) {
    var node = el('div', 'card');
    node.appendChild(el('span', 'label', label));
    node.appendChild(el('span', 'value', value));
    if (change) node.appendChild(el('span', 'delta', deltaText(change)));
    return node;
  }

  function bytesText(n) {
    n = Number(n) || 0;
    if (n < 1024) return fmt(n) + ' B';
    var units = ['KB', 'MB', 'GB'];
    var v = n / 1024;
    var i = 0;
    while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
    return v.toFixed(1) + ' ' + units[i];
  }

  function dim(history, name) { return history.dimensions[name] || []; }

  function share(part, whole) { return whole > 0 ? Math.round(100 * part / whole) + '%' : '–'; }
  function sum(items, names) {
    return items.reduce(function (a, i) { return names.indexOf(i.value) >= 0 ? a + i.count : a; }, 0);
  }

  var LIFETIME = { under_1m: 'Under 1 minute', '1_5m': '1 to 5 minutes', '5_15m': '5 to 15 minutes', '15_60m': '15 to 60 minutes',
    over_1h: 'Over 1 hour' };

  function ordered(items, order) {
    return Object.keys(order).map(function (k) {
      var found = items.filter(function (i) { return i.value === k; })[0];
      return { value: k, count: found ? found.count : 0 };
    });
  }

  function activity(history) {
    var t = history.totals;
    var c = history.comparison;
    var node = $('activity');
    clear(node);
    node.appendChild(card('Rooms created', fmt(t.rooms_created), c.rooms_created));
    node.appendChild(card('Successful joins', fmt(t.joins), c.joins));
    node.appendChild(card('Rooms with a guest', fmt(t.rooms_with_guest) + ' \u00b7 ' + share(t.rooms_with_guest, t.rooms_closed), c.rooms_with_guest));
    node.appendChild(card('Rooms without a guest', fmt(t.rooms_closed - t.rooms_with_guest)));
    $('activity-note').textContent = 'Last ' + history.days + ' days. Occupancy and lifetime cover rooms that closed.';
    var occupancy = $('d-occupancy');
    var lifetime = $('d-lifetime');
    clear(occupancy);
    clear(lifetime);
    rows(occupancy, 'Largest party in rooms with guests', dim(history, 'room_occupancy'));
    rows(lifetime, 'Room lifetime', ordered(dim(history, 'room_lifetime'), LIFETIME), function (v) { return LIFETIME[v]; });
  }

  function lobbyHealth(history) {
    var t = history.totals;
    var c = history.comparison;
    var node = $('lobby-cards');
    clear(node);
    node.appendChild(card('Sessions', fmt(t.sessions), c.sessions));
    node.appendChild(card('Peak online', fmt(t.peak_online), c.peak_online));
    node.appendChild(card('Unique players', fmt(t.unique_players), c.unique_players));
    var builds = $('d-build');
    var protocols = $('d-protocol');
    clear(builds);
    clear(protocols);
    rows(builds, 'Sessions by game build', dim(history, 'image'));
    rows(protocols, 'Sessions by online protocol build', dim(history, 'build'));
  }

  function health(history) {
    var t = history.totals;
    var c = history.comparison;
    var node = $('health');
    clear(node);
    node.appendChild(card('Connections established', fmt(t.sessions_established), c.sessions_established));
    node.appendChild(card('Direct paths selected', fmt(t.direct_selected), c.direct_selected));
    node.appendChild(card('Relay paths selected', fmt(t.relay_selected), c.relay_selected));
    node.appendChild(card('Reconnects deduplicated', fmt(sum(dim(history, 'abuse'), ['hello_reconnect_deduped']))));
    $('health-note').textContent = 'Last ' + history.days + ' days. Path counts are first choices reported by each seat.';
  }

  function relayUsage(history) {
    var relay = dim(history, 'relay');
    var frames = sum(relay, ['frames']);
    var bytes = sum(relay, ['bytes']);
    var node = $('relay-cards');
    clear(node);
    node.appendChild(card('Frames forwarded', fmt(frames)));
    node.appendChild(card('Payload forwarded', bytesText(bytes)));
    node.appendChild(card('Average frame', frames > 0 ? bytesText(bytes / frames) : '–'));
    $('relay-note').textContent = frames + bytes > 0
      ? 'Last ' + history.days + ' days. Frames and payload bytes the relay forwarded; peer-to-peer traffic is not visible to the lobby.'
      : 'No data yet: the relay has not forwarded anything in the last ' + history.days + ' days.';
  }

  function invitations(history) {
    var t = history.totals;
    var c = history.comparison;
    var node = $('invitation-cards');
    clear(node);
    node.appendChild(card('Invitations sent', fmt(t.invites_sent), c.invites_sent));
    node.appendChild(card('Invitations expired', fmt(t.invites_expired), c.invites_expired));
    $('invitations-note').textContent = 'Last ' + history.days + ' days.';
  }

  function dailyTable(daily) {
    var table = $('daily');
    clear(table);
    var cols = [['day', 'Day'], ['sessions', 'Sessions'], ['peak_online', 'Peak online'], ['peak_in_rooms', 'Peak in rooms'],
      ['peak_rooms', 'Peak rooms'], ['rooms_created', 'Rooms created'], ['joins', 'Joins'], ['rooms_with_guest', 'With guest'],
      ['rooms_relay', 'Relay rooms'], ['incompatible_rejects', 'Rejects']];
    var head = el('tr');
    cols.forEach(function (c) { head.appendChild(el('th', '', c[1])); });
    var thead = el('thead');
    thead.appendChild(head);
    table.appendChild(thead);
    var body = el('tbody');
    daily.slice().reverse().forEach(function (d) {
      var tr = el('tr');
      cols.forEach(function (c) { tr.appendChild(el('td', '', c[0] === 'day' ? d.day : fmt(d[c[0]]))); });
      body.appendChild(tr);
    });
    table.appendChild(body);
  }

  function rejects(history) {
    var node = $('rejects');
    clear(node);
    var total = history.daily.reduce(function (a, d) { return a + d.incompatible_rejects; }, 0);
    node.appendChild(el('p', 'muted', fmt(total) + ' compatibility refusals in the last ' + history.days + ' days.'));
    rows(node, 'Rejects by reason', dim(history, 'reject'), function (v) { return REJECTS[v] || v; });
  }

  function abuse(history) {
    var node = $('abuse');
    clear(node);
    var items = dim(history, 'abuse');
    node.appendChild(el('p', 'muted', 'Counts over the last ' + history.days + ' days, written about every 15 minutes.'));
    if (!items.length) node.appendChild(el('p', 'empty', 'None'));
    var table = el('table');
    var body = el('tbody');
    items.forEach(function (item) {
      var tr = el('tr');
      tr.appendChild(el('td', '', ABUSE[item.value] || item.value));
      tr.appendChild(el('td', '', fmt(item.count)));
      body.appendChild(tr);
    });
    table.appendChild(body);
    node.appendChild(table);
  }

  var bugReports = [];
  var bugTicket = '';
  var bugLoadingTicket = '';
  var bugLogText = '';
  var bugOrigin = null;
  var bugRowNodes = {};
  var bugSaving = false;
  var initialView = /\/multiplayer\/?$/.test(window.location && window.location.pathname) ? 'dashboard' : 'bugs';
  var view = initialView;
  var stampLabel = new Intl.DateTimeFormat('en-GB', { timeZone: ZONE, day: 'numeric', month: 'short', year: 'numeric', hour: '2-digit', minute: '2-digit' });
  var bugDayLabel = new Intl.DateTimeFormat('en-CA', { timeZone: ZONE, year: 'numeric', month: '2-digit', day: '2-digit' });
  var BUG_STATUSES = {
    new: ['New', 'The report has not been reviewed yet.'],
    investigating: ['Investigating', 'The report is being investigated.'],
    awaiting_player_test: ['Awaiting player test', 'The player is asked in the launcher whether a possible fix solved the issue. Write the test instructions as the message; saving a new message asks again. The answer never changes the status.'],
    fixed: ['Fixed', 'The problem has been corrected.'],
    cannot_reproduce: ['Cannot reproduce', 'The problem could not be reproduced with the available information.'],
    duplicate: ['Duplicate', 'The same problem is already tracked by another report.'],
    not_a_bug: ['Not a bug', 'The reported behavior is expected or is not an Sons of Sparta PC bug.'],
    closed: ['Closed', 'The report was intentionally finished without a specific fix or another more precise status. It does not mean Fixed.']
  };

  function bugOptions(id, key) {
    var select = $(id);
    var chosen = select.value;
    var seen = {};
    bugReports.forEach(function (r) { seen[r[key]] = true; });
    clear(select);
    var all = el('option', '', 'All');
    all.value = '';
    select.appendChild(all);
    Object.keys(seen).sort().forEach(function (value) {
      var option = el('option', '', value);
      option.value = value;
      select.appendChild(option);
    });
    select.value = seen[chosen] ? chosen : '';
  }

  function bugShown() {
    var version = $('bug-version').value;
    var build = $('bug-build').value;
    var day = $('bug-day').value;
    var status = $('bug-status-filter').value;
    var feedback = $('bug-feedback-filter').value;
    return bugReports.filter(function (r) {
      return (!version || r.launcher_version === version) && (!build || r.game_build === build) &&
        (!day || bugDayLabel.format(r.ms) === day) && (!status || r.status === status) &&
        (!feedback || r.player_feedback === feedback);
    });
  }

  function showNewCount() {
    var count = bugReports.filter(function (r) { return r.status === 'new'; }).length;
    var badge = $('bug-new-count');
    badge.textContent = fmt(count);
    badge.className = count > 0 ? 'tab-count active' : 'tab-count';
    badge.title = count + ' ' + (count === 1 ? 'report' : 'reports') + ' with status New';
  }

  var FEEDBACK_LABELS = { pending: 'Awaiting response', fixed: 'Player confirmed fixed', not_fixed: 'Still happening' };

  function feedbackBadge(feedback) {
    return FEEDBACK_LABELS[feedback] ? el('span', 'badge feedback-badge ' + feedback, FEEDBACK_LABELS[feedback]) : null;
  }

  function bugFeedbackFacts(r) {
    var label = FEEDBACK_LABELS[r.player_feedback];
    var list = $('bug-feedback-facts');
    clear(list);
    $('bug-feedback').hidden = !label;
    $('bug-feedback-state').textContent = label || '';
    if (!label || r.player_feedback === 'pending') return;
    bugFact(list, 'Response time', stampLabel.format(r.player_feedback_at) + ' (Sao Paulo)');
    bugFact(list, 'Launcher version', r.player_feedback_launcher_version);
    bugFact(list, 'Game build', r.player_feedback_game_build);
  }

  function bugFact(list, name, value) {
    list.appendChild(el('dt', '', name));
    list.appendChild(el('dd', '', value || '–'));
  }

  function showBugStatusMeaning() {
    var status = $('bug-status').value;
    $('bug-status-meaning').textContent = BUG_STATUSES[status][1];
    $('bug-fixed-field').hidden = status !== 'fixed';
  }

  function bugStatusForm(r) {
    $('bug-status').value = r.status;
    $('bug-fixed').value = r.fixed_version;
    $('bug-message').value = r.player_message;
    $('bug-status-note').textContent = '';
    showBugStatusMeaning();
    bugFeedbackFacts(r);
  }

  function bugDumpLabel(r) {
    if (r.dump_status === 'stored') return 'Attached, ' + r.dump_file + ' (' + fmt(r.dump_bytes) + ' bytes)';
    if (r.dump_status === 'uploading') return 'Announced, upload not finished (' + r.dump_file + ')';
    return 'None';
  }

  function bugDetail(r) {
    bugTicket = r.ticket;
    bugLoadingTicket = '';
    bugLogText = r.log_text;
    $('bug-title').textContent = r.ticket;
    $('bug-text').textContent = r.description;
    var facts = $('bug-facts');
    clear(facts);
    bugFact(facts, 'Report ID', r.ticket);
    bugFact(facts, 'Submitted', stampLabel.format(r.ms) + ' (Sao Paulo)');
    bugFact(facts, 'Launcher version', r.launcher_version);
    bugFact(facts, 'Game build', r.game_build);
    bugFact(facts, 'Game version', r.game_version);
    bugFact(facts, 'CUSA', r.cusa);
    bugFact(facts, 'Operating system', r.operating_system);
    bugFact(facts, 'Original log file', r.log_file);
    bugFact(facts, 'Log clipped', r.log_clipped === 'yes' ? 'Yes, only its end was sent' : 'No');
    bugFact(facts, 'Session outcome', r.session_outcome_label
      ? r.session_outcome_label + (r.session_outcome_detail ? ' (' + r.session_outcome_detail + ')' : '') : '-');
    bugFact(facts, 'Crash detected', r.crash_detected === 'yes' ? 'Yes' : 'No');
    bugFact(facts, 'Crash classification', r.crash_kind || '-');
    bugFact(facts, 'Last startup stage', r.last_startup_stage);
    bugFact(facts, 'Vulkan device lost', r.device_lost === 'yes' ? 'Yes' : 'No');
    bugFact(facts, 'Device-lost reason', r.device_lost_reason);
    bugFact(facts, 'Device fault details', r.device_fault_summary);
    bugFact(facts, 'Crash report', bugDumpLabel(r));
    $('bug-download-dump').hidden = r.dump_status !== 'stored';
    $('bug-log-name').textContent = 'Sanitized log';
    $('bug-log').textContent = bugLogText;
    $('bug-note').textContent = '';
    bugStatusForm(r);
    $('bug-detail').hidden = false;
    renderBugList();
  }

  function revealBugDetail() {
    $('bug-detail').scrollIntoView({ block: 'start' });
    $('bug-title').focus({ preventScroll: true });
  }

  function openBugReport(ticket, origin) {
    bugLoadingTicket = ticket;
    return api('/admin/api/incidents/' + encodeURIComponent(ticket)).then(function (report) {
      if (report.ticket !== bugLoadingTicket) return;
      bugOrigin = origin || null;
      bugDetail(report);
      $('bug-back').href = $('bug-back-end').href = '#' + bugRowId(report.ticket);
      revealBugDetail();
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket !== bugLoadingTicket) return;
      bugLoadingTicket = '';
      $('bug-count').textContent = 'Could not open ' + ticket + '.';
    });
  }

  function forgetBugReport() {
    bugTicket = '';
    bugLoadingTicket = '';
    bugLogText = '';
    bugOrigin = null;
    $('bug-detail').hidden = true;
  }

  function closeBugReport() {
    forgetBugReport();
    renderBugList();
  }

  function toggleBugReport(ticket, origin) {
    if (ticket === bugTicket) closeBugReport();
    else openBugReport(ticket, origin);
  }

  function bugRowId(ticket) { return 'report-' + ticket; }

  function bugListPlace(ticket) {
    var list = $('bug-list-scroll');
    var row = bugRowNodes[ticket];
    var rowTop = row ? row.getBoundingClientRect().top : 0;
    return { ticket: ticket, pageX: window.scrollX, pageY: window.scrollY, listTop: list.scrollTop, listLeft: list.scrollLeft,
      rowTop: rowTop, rowInList: rowTop - list.getBoundingClientRect().top, hadRow: Boolean(row) };
  }

  // The saved offsets come first; the row's anchor then corrects for rows added or removed above it since.
  function restoreBugListPlace(place) {
    var list = $('bug-list-scroll');
    window.scrollTo(place.pageX, place.pageY);
    list.scrollTop = place.listTop;
    list.scrollLeft = place.listLeft;
    var row = bugRowNodes[place.ticket];
    if (!row || !place.hadRow) {
      list.focus({ preventScroll: true });
      return false;
    }
    list.scrollTop += row.getBoundingClientRect().top - list.getBoundingClientRect().top - place.rowInList;
    var drift = row.getBoundingClientRect().top - place.rowTop;
    if (drift) window.scrollTo(place.pageX, window.scrollY + drift);
    var button = row.firstChild && row.firstChild.firstChild;
    if (button) button.focus({ preventScroll: true });
    return true;
  }

  function bugMissingNote(ticket) {
    var stored = bugReports.some(function (r) { return r.ticket === ticket; });
    return stored ? ticket + ' no longer matches the current filters.' : ticket + ' is no longer in the report list.';
  }

  function backToBugList(event) {
    if (event && event.preventDefault) event.preventDefault();
    var origin = bugOrigin;
    closeBugReport();
    if (origin && !restoreBugListPlace(origin)) $('bug-list-note').textContent = bugMissingNote(origin.ticket);
  }

  function downloadBugLog() {
    return downloadBugFile('log', '.log', 'the log');
  }

  function downloadBugDump() {
    return downloadBugFile('dump', '.dmp', 'the minidump');
  }

  function downloadBugFile(path, extension, what) {
    var ticket = bugTicket;
    if (!ticket) return Promise.resolve();
    return request('/admin/api/incidents/' + encodeURIComponent(ticket) + '/' + path).then(function (r) {
      var named = /filename="([^"]+)"/.exec(r.headers.get('Content-Disposition') || '');
      return r.blob().then(function (blob) {
        var url = URL.createObjectURL(blob);
        var link = el('a');
        link.href = url;
        link.download = named ? named[1] : ticket + extension;
        link.click();
        setTimeout(function () { URL.revokeObjectURL(url); }, 1000);
      });
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-note').textContent = 'Could not download ' + what + '.';
    });
  }

  function copyBugLog() {
    if (!bugLogText) return Promise.resolve();
    var say = function (text) { $('bug-note').textContent = text; };
    if (!navigator.clipboard || !navigator.clipboard.writeText) { say('Copying is not available in this browser.'); return Promise.resolve(); }
    return navigator.clipboard.writeText(bugLogText).then(function () { say('Log copied.'); }, function () { say('Could not copy the log.'); });
  }

  function setBugSaving(busy) {
    bugSaving = busy;
    $('bug-status-save').disabled = busy;
  }

  function saveBugStatus() {
    var ticket = bugTicket;
    if (!ticket || bugSaving) return Promise.resolve();
    setBugSaving(true);
    var status = $('bug-status').value;
    var change = { status: status, fixed_version: status === 'fixed' ? $('bug-fixed').value.trim() : '', player_message: $('bug-message').value };
    return request('/admin/api/incidents/' + encodeURIComponent(ticket) + '/status', JSON.stringify(change)).then(function (r) {
      return r.json();
    }).then(function (saved) {
      bugReports.forEach(function (r) {
        if (r.ticket === ticket) { r.status = saved.status; r.status_updated_at = saved.status_updated_at; r.player_feedback = saved.player_feedback; }
      });
      renderBugList();
      if (ticket !== bugTicket) return;
      bugStatusForm(saved);
      $('bug-status-note').textContent = 'Saved.';
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      if (ticket === bugTicket) $('bug-status-note').textContent = 'Could not save the status. Check the version and the message.';
    }).then(function () { setBugSaving(false); });
  }

  var BUG_COLUMNS = ['Report ID', 'Status', 'Player feedback', 'Submitted', 'Launcher', 'Game build', 'Operating system', 'Outcome', 'Description'];
  var BUG_COLUMN_CLASSES = ['col-id', 'col-status', 'col-feedback', 'col-submitted', 'col-launcher', 'col-build', 'col-os', 'col-outcome', ''];
  // Short names of the session outcomes (src/session_outcome.js); the detail view shows the full label.
  var OUTCOME_SHORT = {
    launcher_no_play: 'No PLAY', play_blocked: 'PLAY blocked', graphics_preflight_failed: 'Graphics check failed',
    settings_save_failed: 'Settings not saved', launcher_close_hang: 'Launcher close hang',
    runtime_handoff_failed: 'Handoff failed', startup_hang: 'Startup hang', startup_crash: 'Startup crash',
    black_screen: 'Black screen', device_lost: 'Device lost', gpu_driver_access_violation: 'Graphics driver access violation',
    memory_failure: 'Out of memory', crash: 'Crash',
    normal_exit: 'Normal exit', ended_unexpectedly: 'No closing record', install_failed: 'Install failed',
    frozen: 'Not responding', exit_incomplete: 'Exit not finished', killed: 'Ended from outside', unknown: '-'
  };

  function removeBugReport(ticket) {
    var origin = bugTicket === ticket ? bugOrigin : null;
    bugReports = bugReports.filter(function (r) { return r.ticket !== ticket; });
    if (bugTicket === ticket || bugLoadingTicket === ticket) forgetBugReport();
    bugOptions('bug-version', 'launcher_version');
    bugOptions('bug-build', 'game_build');
    renderBugList();
    $('bug-count').textContent = ticket + ' deleted. ' + $('bug-count').textContent;
    if (origin) restoreBugListPlace(origin);
  }

  function setDeleteBusy(busy) {
    deleting = busy;
    $('delete-cancel').disabled = busy;
    $('delete-confirm').disabled = busy;
  }

  function openDelete() {
    if (!bugTicket) return;
    deleteTicket = bugTicket;
    $('delete-title').textContent = 'Delete ' + deleteTicket + ' permanently?';
    $('delete-error').textContent = '';
    setDeleteBusy(false);
    $('delete-backdrop').hidden = false;
    $('delete-cancel').focus();
  }

  function closeDelete() {
    if (deleting) return;
    deleteTicket = '';
    $('delete-backdrop').hidden = true;
  }

  function confirmDelete() {
    var ticket = deleteTicket;
    if (!ticket || deleting) return Promise.resolve();
    setDeleteBusy(true);
    var finish = function () {
      setDeleteBusy(false);
      deleteTicket = '';
      $('delete-backdrop').hidden = true;
      removeBugReport(ticket);
    };
    return request('/admin/api/incidents/' + encodeURIComponent(ticket), undefined, 'DELETE').then(finish, function (error) {
      if (error instanceof AuthError) { setDeleteBusy(false); signOut('The token was not accepted.'); return; }
      if (error && error.status === 404) { finish(); return; }
      setDeleteBusy(false);
      $('delete-error').textContent = 'Could not delete the report. Try again.';
    });
  }

  function bugTicketCell(r) {
    var td = el('td');
    var button = el('button', 'ticket', r.ticket);
    button.type = 'button';
    button.addEventListener('click', function () { toggleBugReport(r.ticket, bugListPlace(r.ticket)); });
    td.appendChild(button);
    return td;
  }

  function bugStatusCell(r) {
    var td = el('td');
    td.appendChild(el('span', 'badge status-badge ' + r.status, BUG_STATUSES[r.status][0]));
    return td;
  }

  function bugFeedbackCell(r) {
    var badge = feedbackBadge(r.player_feedback);
    if (!badge) return el('td', 'muted', '–');
    var td = el('td');
    td.appendChild(badge);
    return td;
  }

  // Rebuilding the table must not move the list, so its scroll offsets are put back afterwards.
  function renderBugList() {
    var shown = bugShown();
    var list = $('bug-list-scroll');
    var top = list.scrollTop;
    var left = list.scrollLeft;
    showNewCount();
    $('bug-list-note').textContent = '';
    var body = table($('bug-list'), BUG_COLUMNS, shown.map(function (r) {
      return [bugTicketCell(r), bugStatusCell(r), bugFeedbackCell(r), stampLabel.format(r.ms), r.launcher_version, r.game_build || '–',
        r.operating_system, OUTCOME_SHORT[r.session_outcome] || '?', el('td', 'bug-summary', r.preview)];
    }), function (i) { return shown[i].ticket === bugTicket ? 'selected' : ''; }, BUG_COLUMN_CLASSES);
    bugRowNodes = {};
    shown.forEach(function (r, i) {
      var row = body.children[i];
      row.id = bugRowId(r.ticket);
      bugRowNodes[r.ticket] = row;
    });
    list.scrollTop = top;
    list.scrollLeft = left;
    $('bug-count').textContent = !bugReports.length ? 'No reports yet.'
      : shown.length === bugReports.length ? fmt(shown.length) + ' reports' : fmt(shown.length) + ' of ' + fmt(bugReports.length) + ' reports';
  }

  function loadBugReports() {
    $('bug-count').textContent = 'Loading…';
    return api('/admin/api/incidents').then(function (r) {
      bugReports = r.incidents;
      bugOptions('bug-version', 'launcher_version');
      bugOptions('bug-build', 'game_build');
      renderBugList();
    }).catch(function (error) {
      if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
      $('bug-count').textContent = error && error.message ? error.message : 'Could not load the reports.';
    });
  }

  function showView(name) {
    view = name;
    if (kept) writeStored(VIEW_KEY, name);
    $('view-dashboard').hidden = name !== 'dashboard';
    $('view-bugs').hidden = name !== 'bugs';
    $('view-leaderboards').hidden = name !== 'leaderboards';
    $('tab-leaderboards').setAttribute('aria-selected', String(name === 'leaderboards'));
    $('top').className = name === 'bugs' ? 'top wide' : 'top';
    $('main').className = name === 'bugs' ? 'wide' : '';
    $('tab-dashboard').setAttribute('aria-selected', String(name === 'dashboard'));
    $('tab-bugs').setAttribute('aria-selected', String(name === 'bugs'));
  }

  function render(summary, history) {
    $('c-online').textContent = fmt(summary.live.online);
    $('c-in-rooms').textContent = fmt(summary.live.in_rooms);
    $('c-rooms').textContent = fmt(summary.live.rooms);
    $('c-unique').textContent = fmt(summary.today.unique_players);
    $('c-peak').textContent = fmt(summary.today.peak_online);
    $('c-sessions').textContent = fmt(summary.today.sessions);
    $('c-rooms-today').textContent = fmt(summary.today.rooms_created);
    $('c-joins-today').textContent = fmt(summary.today.joins);
    comparison(history);
    activity(history);
    lobbyHealth(history);
    health(history);
    relayUsage(history);
    invitations(history);
    usageChart($('usage'), history);
    barChart($('h-sessions'), history.daily, 'sessions', 'Sessions');
    barChart($('h-rooms'), history.daily, 'rooms_created', 'Rooms created');
    barChart($('h-joins'), history.daily, 'joins', 'Successful joins');
    barChart($('h-peak-online'), history.daily, 'peak_online', 'Peak online');
    barChart($('h-peak-rooms'), history.daily, 'peak_in_rooms', 'Peak in rooms');
    distribution('d-platform', summary.live.platform, history.dimensions.platform, history.days);
    distribution('d-version', summary.live.version, history.dimensions.version, history.days,
      function (v) { return /^[0-9]/.test(v) ? 'v' + v : v; });
    distribution('d-country', summary.live.country, history.dimensions.country, history.days, countryText);
    dailyTable(history.daily);
    rejects(history);
    abuse(history);
    $('status').textContent = 'Updated ' + timeLabel.format(summary.generated) + ' (Sao Paulo)';
  }

  function load() {
    var days = $('range').value;
    $('status').textContent = 'Loading…';
    return Promise.all([api('/admin/api/summary'), api('/admin/api/history?days=' + encodeURIComponent(days))])
      .then(function (r) { render(r[0], r[1]); })
      .catch(function (error) {
        if (error instanceof AuthError) { signOut('The token was not accepted.'); return; }
        $('status').textContent = error && error.message ? error.message : 'Could not load the metrics.';
      });
  }

  function setMenu(open) {
    menuOpen = open;
    $('session-menu').hidden = !open;
    $('menu-button').setAttribute('aria-expanded', String(open));
  }

  function showSessionState() {
    $('session-state').textContent = kept
      ? 'Signed in. The token is kept for this tab only, until you sign out or close the tab.'
      : 'Signed in. The token is held in memory only; reloading the page asks for it again.';
  }

  function showDashboard() {
    showView(view);
    $('login').hidden = true;
    $('dash').hidden = false;
    $('session').hidden = false;
    setMenu(false);
    showSessionState();
    if (timer) clearInterval(timer);
    timer = setInterval(function () { if (!document.hidden && view === 'dashboard') load(); }, 60000);
    if (view === 'bugs') loadBugReports();
    else if (view === 'leaderboards') loadLeaderboards();
    else load();
  }

  // The Leaderboards section: aggregate figures of the private lobby only; a part the lobby could not read shows a dash.
  function lbTable(title, head, rowsOf) {
    var box = el('div', 'panel');
    box.appendChild(el('h2', 'section', title));
    var table = el('table');
    var tr = el('tr');
    head.forEach(function (h) { tr.appendChild(el('th', '', h)); });
    table.appendChild(tr);
    if (!rowsOf.length) {
      var empty = el('tr');
      var td = el('td', 'muted', 'No data yet');
      td.colSpan = head.length;
      empty.appendChild(td);
      table.appendChild(empty);
    }
    rowsOf.forEach(function (cells) {
      var row = el('tr');
      cells.forEach(function (c) { row.appendChild(el('td', '', c === null || c === undefined ? '-' : String(c))); });
      table.appendChild(row);
    });
    var scroll = el('div', 'scroll');
    scroll.appendChild(table);
    box.appendChild(scroll);
    return box;
  }
  function lbPct(v) { return v === null || v === undefined ? '-' : Math.round(v * 100) + '%'; }
  function starMark() {
    var mark = svg('svg', { viewBox: '0 0 100 100', 'aria-hidden': 'true' });
    var points = [];
    for (var i = 0; i < 10; i++) {
      var angle = -Math.PI / 2 + i * Math.PI / 5;
      var r = i % 2 === 0 ? 50 : 20;
      points.push((50 + r * Math.cos(angle)).toFixed(1) + ',' + (54 + r * Math.sin(angle)).toFixed(1));
    }
    mark.appendChild(svg('polygon', { points: points.join(' ') }));
    return mark;
  }
  function skullMark() {
    var mark = svg('svg', { viewBox: '0 0 100 100', 'aria-hidden': 'true' });
    mark.appendChild(svg('circle', { cx: 50, cy: 42, r: 40 }));
    mark.appendChild(svg('rect', { x: 28, y: 62, width: 44, height: 30, rx: 8 }));
    mark.appendChild(svg('circle', { cx: 35, cy: 46, r: 10, 'class': 'cut' }));
    mark.appendChild(svg('circle', { cx: 65, cy: 46, r: 10, 'class': 'cut' }));
    mark.appendChild(svg('rect', { x: 46, y: 60, width: 8, height: 10, 'class': 'cut' }));
    [37, 47.5, 58].forEach(function (x) { mark.appendChild(svg('rect', { x: x, y: 78, width: 5, height: 14, 'class': 'cut' })); });
    return mark;
  }
  // A card may name a tone as its third entry: clear (gold, star) or defeat (red, skull); the other cards stay neutral.
  function lbCards(pairs) {
    var cards = el('div', 'cards');
    pairs.forEach(function (p) {
      var known = p[1] !== null && p[1] !== undefined;
      var tone = known && (p[2] === 'clear' || p[2] === 'defeat') ? p[2] : '';
      var card = el('div', tone ? 'card ' + tone : 'card');
      var value = el('span', 'value', known ? fmt(p[1]) : '-');
      if (tone) value.appendChild(tone === 'clear' ? starMark() : skullMark());
      card.appendChild(value);
      card.appendChild(el('span', 'label', p[0]));
      cards.appendChild(card);
    });
    return cards;
  }
  function renderLeaderboards(d) {
    var body = $('lb-body');
    body.textContent = '';
    var c = d.community || {};
    var h = d.health || {};
    var r = d.ranked || {};
    var s = d.sessions || {};
    var t = d.trophies || {};
    body.appendChild(lbCards([['Pit Runs', c.runs], ['Clears', c.clears, 'clear'], ['Defeats', c.defeats, 'defeat'],
      ['Total Deaths', c.deaths, 'defeat'], ['Solo Runs', c.solo_runs], ['Local Co-op Runs', c.local_runs], ['Online Co-op Runs', c.online_runs], ['Unique Participants', c.participants],
      ['Unique Duos', c.duos], ['Clean Results', h.eligible], ['Ineligible Results', h.ineligible], ['Rejected Results', h.rejected],
      ['Duplicate Results', h.duplicates], ['Ranked Accounts', r.ranked_accounts]]));
    body.appendChild(el('p', 'muted', 'Pit Runs: every run that started. Clears: runs completed successfully. Defeats: runs that ended in defeat. ' +
      'Deaths: each time a player died (a co-op partner can revive), from ' + fmt(c.death_runs || 0) +
      ' run(s) of clients that track them; older runs have none.'));
    body.appendChild(lbTable('Run outcomes', ['Defeats', 'Left', 'Willful Retreat', 'Interrupted', 'No outcome', 'Win rate (clears / clears + defeats)'],
      [[c.defeats, c.quits, c.cash_outs, c.interrupted, c.unknown, lbPct(c.win_rate)]]));
    body.appendChild(lbTable('Deaths by character', ['Kratos', 'Deimos', 'Revives', 'Runs with deaths tracked'],
      c.deaths === null || c.deaths === undefined ? [] : [[c.kratos_deaths, c.deimos_deaths, c.revives, c.death_runs]]));
    body.appendChild(lbTable('Deaths by rooms cleared', ['Rooms cleared', 'Deaths'],
      (c.death_rooms || []).map(function (x) { return [x.rooms_cleared, x.deaths]; })));
    body.appendChild(lbTable('Room distribution (rooms cleared per run)', ['Rooms cleared', 'Runs'],
      (c.depths || []).map(function (x) { return [x.depth, x.runs]; })));
    body.appendChild(lbTable('Agony popularity', ['Agony', 'Runs', 'Clears', 'Defeats', 'Clear rate'],
      (c.agonies || []).map(function (x) { return [x.agony, x.runs, x.clears, x.defeats, lbPct(x.clear_rate)]; })));
    body.appendChild(lbTable('Challenges', ['Challenge', 'Attempts', 'Completed', 'Failed', 'Success rate'],
      (c.challenges || []).map(function (x) { return [x.challenge, x.attempts, x.completed, x.failed, lbPct(x.success_rate)]; })));
    var reasons = Object.keys(c.reasons || {}).map(function (k) { return [k, c.reasons[k]]; });
    body.appendChild(lbTable('Integrity reasons of stored runs', ['Reason', 'Runs'], reasons));
    var refused = Object.keys(h.reasons || {}).map(function (k) { return [k, h.reasons[k]]; });
    body.appendChild(lbTable('Submission and delivery errors (' + (h.days || 30) + ' days)', ['Reason', 'Count'], refused));
    var errors = Object.keys(h.errors || {}).map(function (k) { return [k, h.errors[k]]; });
    body.appendChild(lbTable('Leaderboards errors', ['Operation', 'Count'], errors));
    body.appendChild(lbTable('Online co-op bindings', ['Bound runs', 'Closed by the host', 'Guest left before the end'],
      [[s.bound, s.closed, s.guest_left]]));
    var notes = r.notes || {};
    body.appendChild(lbTable('Results not ranked, per account note', ['Note', 'Count'], Object.keys(notes).map(function (k) { return [k, notes[k]]; })));
    var p = r.participation || {};
    body.appendChild(lbTable('Leaderboard Participation', ['Accounts that changed it', 'Hidden now'], [[p.changed, p.hidden]]));
    body.appendChild(lbTable('Trophies', ['Collections stored', 'Public collections', 'Shared trophies', 'Clean unlocks', 'Platinum players', 'Average completion'],
      [[t.collections_stored, t.collections_public, t.shared_trophies, t.clean_unlocks, t.main ? t.main.platinum_players : null,
        t.main ? lbPct(t.main.average_completion) : null]]));
  }
  function loadLeaderboards() {
    $('lb-status').textContent = 'Loading...';
    return api('/admin/api/leaderboards').then(function (d) {
      if (d && d.available === false) {
        $('lb-status').textContent = 'This Worker has no Leaderboards.';
        return;
      }
      renderLeaderboards(d || {});
      $('lb-status').textContent = 'Updated ' + new Date().toLocaleTimeString();
    }).catch(function (error) {
      $('lb-status').textContent = error && error.message ? error.message : 'Could not load the Leaderboards.';
    });
  }

  function signOut(message) {
    token = '';
    storeToken('');
    writeStored(VIEW_KEY, '');
    if (timer) clearInterval(timer);
    timer = null;
    bugReports = [];
    $('bug-new-count').textContent = '–';
    $('bug-new-count').className = 'tab-count';
    deleting = false;
    deleteTicket = '';
    $('delete-backdrop').hidden = true;
    setBugSaving(false);
    forgetBugReport();
    showView(initialView);
    setMenu(false);
    $('session').hidden = true;
    $('dash').hidden = true;
    $('login').hidden = false;
    $('remember').checked = false;
    $('token').value = '';
    $('login-error').textContent = message || '';
    $('token').focus();
  }

  $('login').addEventListener('submit', function (event) {
    event.preventDefault();
    token = $('token').value.trim();
    $('token').value = '';
    if (!token) return;
    storeToken($('remember').checked ? token : '');
    $('login-error').textContent = '';
    showDashboard();
  });
  $('tab-dashboard').addEventListener('click', function () { showView('dashboard'); load(); });
  $('tab-bugs').addEventListener('click', function () { showView('bugs'); loadBugReports(); });
  $('tab-leaderboards').addEventListener('click', function () { showView('leaderboards'); loadLeaderboards(); });
  $('lb-refresh').addEventListener('click', loadLeaderboards);
  $('bug-refresh').addEventListener('click', loadBugReports);
  $('bug-download').addEventListener('click', downloadBugLog);
  $('bug-download-dump').addEventListener('click', downloadBugDump);
  $('bug-copy').addEventListener('click', copyBugLog);
  $('bug-close').addEventListener('click', backToBugList);
  $('bug-back').addEventListener('click', backToBugList);
  $('bug-back-end').addEventListener('click', backToBugList);
  $('bug-status').addEventListener('change', showBugStatusMeaning);
  $('bug-status-save').addEventListener('click', saveBugStatus);
  $('refresh').addEventListener('click', load);
  $('range').addEventListener('change', load);
  ['bug-version', 'bug-build', 'bug-day', 'bug-status-filter', 'bug-feedback-filter'].forEach(function (id) { $(id).addEventListener('change', renderBugList); });
  $('signout').addEventListener('click', function () { signOut(''); });
  $('menu-button').addEventListener('click', function () {
    setMenu(!menuOpen);
    if (menuOpen) $('signout').focus();
  });
  $('bug-delete').addEventListener('click', openDelete);
  $('delete-cancel').addEventListener('click', closeDelete);
  $('delete-confirm').addEventListener('click', confirmDelete);
  $('delete-backdrop').addEventListener('click', function (event) { if (event.target === $('delete-backdrop')) closeDelete(); });
  document.addEventListener('click', function (event) {
    if (menuOpen && !$('session').contains(event.target)) setMenu(false);
  });
  document.addEventListener('keydown', function (event) {
    if (deleteTicket && event.key === 'Tab') {
      event.preventDefault();
      ($('delete-cancel') === document.activeElement ? $('delete-confirm') : $('delete-cancel')).focus();
    } else if (event.key === 'Escape' && deleteTicket) {
      closeDelete();
    } else if (event.key === 'Escape' && menuOpen) {
      setMenu(false);
      $('menu-button').focus();
    }
  });

  var savedView = readStored(VIEW_KEY);
  showView(savedView === 'dashboard' ? savedView : initialView);
  token = readStored(KEY) || readStored('sos-dashboard-token');
  if (token) {
    storeToken(token);
    $('remember').checked = true;
    showDashboard();
  }
}());
`;
