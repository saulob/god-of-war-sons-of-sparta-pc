// How a session went, derived from a report's log text: the same rules as launcher/session_outcome.h, checked against
// the same cases (tests/fixtures/session_outcome_cases.txt). It is computed when the dashboard reads a report, so old
// reports get it too and the launcher sends no new field. A log that just stops is never called a crash.

// Raise when a rule changes: stored outcomes of older rules are classified again when the service starts.
export const SESSION_OUTCOME_RULES = 6;

export const SESSION_OUTCOMES = [
  'launcher_no_play', 'play_blocked', 'graphics_preflight_failed', 'settings_save_failed', 'launcher_close_hang',
  'runtime_handoff_failed', 'startup_hang', 'startup_crash', 'black_screen', 'device_lost',
  'gpu_driver_access_violation', 'memory_failure', 'crash',
  'normal_exit', 'ended_unexpectedly', 'install_failed', 'frozen', 'exit_incomplete', 'killed', 'unknown',
];

const LABELS = {
  launcher_no_play: 'Launcher open, no PLAY attempt',
  play_blocked: 'PLAY requested but blocked',
  graphics_preflight_failed: 'Graphics check failed',
  settings_save_failed: 'Settings could not be saved',
  launcher_close_hang: 'Hang while the launcher closed',
  runtime_handoff_failed: 'Game did not start after the launcher closed',
  startup_hang: 'Hang while the game started',
  startup_crash: 'Crash while the game started',
  black_screen: 'Black screen (frames made, none shown)',
  device_lost: 'Vulkan device lost',
  gpu_driver_access_violation: 'Access violation in graphics driver',
  memory_failure: 'Memory allocation failure',
  crash: 'Crash during play',
  normal_exit: 'Normal exit',
  ended_unexpectedly: 'Ended without a closing record',
  install_failed: 'Game installation failed',
  frozen: 'Game not responding (no new frames)',
  exit_incomplete: 'Exit Game, shutdown not finished',
  killed: 'Ended by the system or the player',
  unknown: 'Not enough information',
};

export const sessionOutcomeLabel = (key) => LABELS[key] ?? LABELS.unknown;

const NO_RECORD = 'the log ends without a closing record (the process was killed, hung or ended without a report)';
const MEMORY = ['ErrorOutOfDeviceMemory', 'ErrorOutOfHostMemory', 'OUT_OF_DEVICE_MEMORY', 'OUT_OF_HOST_MEMORY', 'Out of memory'];
const isMemoryLine = (line) => MEMORY.some((token) => line.includes(token));
const GRAPHICS_DRIVERS = new Set([
  'igvk64.dll', 'ig9icd64.dll', 'nvoglv64.dll', 'amdvlk64.dll', 'amdvlk.dll', 'amdxc64.dll', 'atio6axx.dll',
]);

function graphicsFaultModule(line) {
  const match = /^ {2}(?:host module: module=([^ ]+)|rip .*? = ([^+]+)\+0x)/.exec(line);
  const module = (match?.[1] ?? match?.[2] ?? '').toLowerCase();
  return GRAPHICS_DRIVERS.has(module) ? module : '';
}

function stageOf(line) {
  const rest = line.slice(7);
  for (const end of [' started +', ' completed', ' failed']) {
    const at = rest.indexOf(end);
    if (at >= 0) return rest.slice(0, at);
  }
  return rest;
}

const joined = (a, b) => (!a ? b : !b ? a : `${a}; ${b}`);

function valueOf(line, key, until = ' ') {
  const at = line.indexOf(key);
  if (at < 0) return '';
  const rest = line.slice(at + key.length);
  const end = rest.indexOf(until);
  return end >= 0 ? rest.slice(0, end) : rest;
}

// The latest installation attempt; a later success or cancel clears its failure.
const newInstall = (attempts = 0) => ({
  attempts, failed: false, pkg: '', error: '', stage: '', progress: '', operation: '', win32: '', pathLength: '',
});

function readInstall(install, line) {
  if (line.startsWith('Launcher: installing the game from ') || line.startsWith('Launcher: installing an update from ')) {
    return newInstall(install.attempts + 1);
  }
  if (line.startsWith('Launcher: package recognized: ')) {
    const is = line.indexOf(' is ');
    if (is >= 0) install.pkg = line.slice(is + 4);
  } else if (line.startsWith('Launcher: game install failed: ')) {
    install.failed = true;
    install.error = line.slice(31);
  } else if (line.startsWith('Launcher: install failure: ')) {
    install.stage = valueOf(line, ' stage=', ' progress=');
    install.progress = valueOf(line, ' progress=');
  } else if (line.startsWith('Launcher: install filesystem error: ')) {
    const rest = line.slice(36);
    const at = rest.indexOf(' failed:');
    install.operation = at >= 0 ? rest.slice(0, at) : rest;
    install.win32 = valueOf(line, ' win32=', '\n');
    install.pathLength = valueOf(line, ' path_length=');
  } else if (line.startsWith('Launcher: game installed: ') || line.startsWith('Launcher: game already up to date') ||
             line === 'Launcher: game install cancelled') {
    install.failed = false;
  }
  return install;
}

function installDetail(install) {
  const parts = [install.pkg, install.error];
  if (install.stage && install.stage !== '-') {
    parts.push(`stage: ${install.stage}${!install.progress || install.progress === 'unknown' ? '' : ` at ${install.progress}`}`);
  }
  if (install.operation) {
    parts.push(`${install.operation} failed${install.win32 ? `, win32=${install.win32}` : ''}` +
      `${install.pathLength ? `, path_length=${install.pathLength}` : ''}`);
  }
  if (install.attempts > 1) parts.push(`${install.attempts} install attempts`);
  return parts.filter(Boolean).join('; ');
}

// Android session logs: "HH:MM:SS.mmm [source] text" (DiagnosticLog.java), one log per launcher start and one per game
// run. The launcher closes a game's log with "[outcome]" lines (SessionOutcome.java).
const ANDROID_LINE = /^\d{2}:\d{2}:\d{2}\.\d{3} \[([^\]]+)\] ([^]*)$/;
const CRASH_SIGNAL = /^ended by SIG(?:ILL|TRAP|ABRT|BUS|FPE|SEGV)\b/;
const ENDED_FROM_OUTSIDE = /^(?:ended by SIG(?:KILL|TERM)|ended by the system|ended: |closed by the user|stopped by the user)/;
// A player can choose Exit Game in a short load; from this long without a frame on, the game had stopped.
const FROZEN_EXIT_SECONDS = 10;

const newAndroid = () => ({ game: false, launcher: false, gameLog: '', result: '', screen: '', exitGame: false, frames: -1, stall: null });

const digitsAfter = (line, key) => /^[0-9.]*/.exec(valueOf(line, key, '\n'))[0];
const countAfter = (line, key) => Number(digitsAfter(line, key) || -1);

function readAndroid(a, source, line) {
  if (source === 'session') {
    if (line.startsWith('game session ')) a.game = true;
    if (line.startsWith('launcher session ')) a.launcher = true;
  }
  if (source === 'outcome') {
    if (line.startsWith('result: ')) a.result = line.slice(8);
    if (a.result.startsWith('left with Exit Game')) a.exitGame = true;
    if (line.startsWith('game screen result: ')) a.screen = line.slice(20);
  }
  if (line.startsWith('game session log: ')) a.gameLog = line.slice(18);
  if (line.startsWith('game boot: Exit Game chosen') || line === 'outcome: Exit Game') a.exitGame = true;
  if (line.startsWith('Frame stall: no guest flip for ')) {
    a.stall = { seconds: digitsAfter(line, 'no guest flip for '), flips: countAfter(line, 'after flip ') };
  } else if (line.startsWith('Frame stall unresolved ')) {
    a.stall = { seconds: digitsAfter(line, 'after '), flips: countAfter(line, 'flip prepared=') };
  } else if (line.startsWith('Frame stall ended after ')) {
    // 0.3.0 also wrote this when the game was only hidden or closed: the frame count tells them apart.
    const flips = a.stall?.flips ?? a.frames;
    const stopped = flips >= 0 && countAfter(line, 'flip prepared=') === flips;
    a.stall = stopped ? { seconds: digitsAfter(line, 'ended after '), flips } : null;
  } else if (line.startsWith('game boot heartbeat: video: ')) {
    a.frames = countAfter(line, 'video: ');
    if (a.stall && a.frames > a.stall.flips) a.stall = null;
  }
}

// How the process of a game session ended, in words. A SIGKILL after the game screen gave its result is the app's own.
function androidEnd(a) {
  if (!a.result) return NO_RECORD;
  const own = a.screen && !a.screen.startsWith('unknown (');
  if (!own || !a.result.startsWith('ended by SIGKILL')) return a.result;
  return a.exitGame ? 'left with Exit Game; the shutdown did not finish, so the app ended its own process'
    : 'the game stopped; the app ended its own process';
}

const androidCrash = (a) => a.result.startsWith('native crash') || a.result.startsWith('Java crash') || CRASH_SIGNAL.test(a.result);

// A game session that neither crashed nor lost its device.
function androidOutcome(a, { firstPresent, normalExit }, where, out) {
  const ended = androidEnd(a);
  const detail = joined(joined(where, a.stall ? `no new frame for ${a.stall.seconds} s` : ''), ended);
  const clean = normalExit || a.result.startsWith('ended normally');
  if (a.result.startsWith('ended by the system for low memory')) return out('memory_failure', detail);
  if (a.result.includes('not responding') ||
      (a.stall && ((!a.exitGame && !clean) || Number(a.stall.seconds) >= FROZEN_EXIT_SECONDS))) {
    return out('frozen', detail);
  }
  if (a.result.startsWith('failed to start')) return out('startup_crash', detail);
  if (clean) return out('normal_exit', detail);
  if (a.exitGame) return out('exit_incomplete', detail);
  if (!firstPresent) return out('startup_hang', detail);
  return out(ENDED_FROM_OUTSIDE.test(ended) ? 'killed' : 'ended_unexpectedly', detail);
}

export function analyzeSessionOutcome(log) {
  const s = {
    launcherShown: false, play: false, playStarting: false, launcherClosed: false, handoff: false, gameChild: false,
    firstPresent: false, firstFlip: false, normalExit: false, quitRequested: false, crash: false, fatalStop: false,
    memoryNearEnd: false, blackScreen: false, deviceLost: false, watchdog: false, endedBySignal: false,
  };
  let blocked = '';
  let lastStage = '';
  let watchdogStage = '';
  let signalLine = '';
  let accessViolation = false;
  let driverModule = '';
  let trace = ''; // the GPU trace summary of a device loss or GPU assertion, without its prefix
  // A closing record counts for the game only after the handoff ("Launcher: closed, starting the game" is in every
  // in-process start). Logs with no Stage/Session line come from before 0.1.1, which wrote no closing record.
  let gameQuit = false;
  let modern = false;
  let closedLoading = false;
  const recent = [];
  let install = newInstall();
  const android = newAndroid();

  for (let line of String(log ?? '').split('\n')) {
    if (line.endsWith('\r')) line = line.slice(0, -1);
    const stamped = ANDROID_LINE.exec(line);
    if (stamped) {
      line = stamped[2];
      readAndroid(android, stamped[1], line);
      if (stamped[1] === 'outcome') continue;
    }
    if (!line) continue;
    install = readInstall(install, line);
    if (line.startsWith('Stage: ')) lastStage = stageOf(line);
    if (line.startsWith('Stage') || line.startsWith('Session: ')) modern = true;
    if (line === 'Launcher: shown') s.launcherShown = true;
    if (line.startsWith('Stage event: PLAY requested') || line === 'Launcher: settings saved, starting the game') {
      s.play = true;
      blocked = '';
    }
    if (line.startsWith('Stage: play: starting started') || line === 'Launcher: settings saved, starting the game') {
      s.playStarting = true;
    }
    if (line.startsWith('Stage event: PLAY blocked: ')) {
      blocked = line.slice(27);
      const plus = blocked.lastIndexOf(' +');
      if (plus >= 0) blocked = blocked.slice(0, plus);
    }
    if (line.startsWith('Stage: play: settings save failed')) blocked = 'settings save failed';
    if (line.startsWith('Launcher: closed') || (android.launcher && line.startsWith('END launcher'))) s.launcherClosed = true;
    if (line.includes('quit requested by the system') || line === 'Launcher: window close requested') {
      s.quitRequested = true;
      if (s.handoff) gameQuit = true;
    }
    if (line.startsWith('Stage event: Runtime handoff') || line.startsWith('Startup: game-only child process') ||
        line.startsWith('Launcher: the game process continues this log') || line.startsWith('Overlay compatibility: ')) {
      s.handoff = true;
    }
    if (line.startsWith('Startup: game-only child process')) s.gameChild = true;
    // Play starts with the first frame of the game itself ("Runtime: first present", also in 0.1.0 logs), not with
    // "Startup: first present", which is the renderer's loading screen before the guest even starts.
    if (line === 'Runtime: first present' || line.startsWith('Stage: game running started')) s.firstPresent = true;
    if (line.startsWith('Runtime: first flip taken') || line.startsWith('Runtime: first flip prepared')) s.firstFlip = true;
    if (line.startsWith('Session: normal exit')) s.normalExit = true;
    if (line.startsWith('Stage event: closed while the game was still loading')) closedLoading = true;
    if (line.startsWith('Session: ended by signal')) {
      s.endedBySignal = true;
      signalLine = line;
    }
    if (line.startsWith('Presenter diagnostic: no successful present')) s.blackScreen = true;
    if (line.startsWith('Presenter diagnostic: presenting resumed')) s.blackScreen = false;
    if (line.startsWith('GPU device lost: first detected in ')) s.deviceLost = true;
    if (line.startsWith('Stage watchdog: ')) {
      s.watchdog = true;
      const rest = line.slice(16);
      const at = rest.indexOf(' still running');
      watchdogStage = at >= 0 ? rest.slice(0, at) : rest;
    }
    const crashed = line.startsWith('CRASH:') || (android.game && line.startsWith('FATAL signal '));
    const fatal = crashed || line.startsWith('STOP: ');
    if (accessViolation && !driverModule) driverModule = graphicsFaultModule(line);
    accessViolation = line.startsWith('CRASH: access violation (0xc0000005)') ||
      (accessViolation && line.startsWith('  '));
    if (fatal) {
      if (recent.some(isMemoryLine) || isMemoryLine(line)) s.memoryNearEnd = true;
      if (crashed) s.crash = true;
      else s.fatalStop = true;
    }
    if (!trace && line.startsWith('GPU trace: summary: ')) trace = line.slice(20);
    // The GPU trace (up to 1000 lines) is printed between the failure and its stop line: it is not evidence of its own
    // and must not push the failure out of the window.
    if (line.startsWith('GPU trace: ')) continue;
    recent.push(line);
    if (recent.length > 40) recent.shift();
  }
  if (!s.crash && !s.fatalStop && recent.some((line) => isMemoryLine(line) && line.includes('fatal'))) s.memoryNearEnd = true;

  if (android.game && androidCrash(android)) s.crash = true;

  const closedRecord = s.normalExit || s.launcherClosed || s.quitRequested || s.endedBySignal;
  const where = lastStage ? `last stage: ${lastStage}` : '';
  const out = (key, detail) => ({ key, label: sessionOutcomeLabel(key), detail });

  const traced = trace ? `GPU trace: ${trace}` : '';
  if (s.deviceLost) return out('device_lost', joined(where, traced));
  if (driverModule) return out('gpu_driver_access_violation', joined(where, `faulting module: ${driverModule}`));
  if ((s.crash || s.fatalStop) && s.memoryNearEnd) return out('memory_failure', joined(where, traced));
  if (s.crash || s.fatalStop) {
    return out(s.firstPresent ? 'crash' : 'startup_crash',
      joined(joined(where, s.fatalStop && !s.crash ? 'fatal stop' : android.result || 'crash report written'), traced));
  }
  if (s.blackScreen) return out('black_screen', where);
  if (s.memoryNearEnd) return out('memory_failure', where);
  if (android.game) return androidOutcome(android, s, where, out);
  if (android.gameLog) return out('unknown', `a launcher log; the game session has its own, ${android.gameLog}`);

  const game = s.handoff || s.gameChild || s.firstPresent;
  if (!game) {
    if (install.failed && !s.playStarting) return out('install_failed', installDetail(install));
    if (!s.launcherShown && !s.play) return out('unknown', joined(where, closedRecord ? '' : NO_RECORD));
    if (!s.play) return out('launcher_no_play', joined(where, closedRecord ? 'the launcher was closed' : NO_RECORD));
    if (blocked && !s.playStarting) {
      if (blocked.startsWith('graphics preflight')) return out('graphics_preflight_failed', blocked);
      if (blocked.startsWith('settings save')) return out('settings_save_failed', blocked);
      return out('play_blocked', blocked);
    }
    if (s.playStarting && !s.launcherClosed) {
      return out('launcher_close_hang', joined(where, s.watchdog ? `watchdog: ${watchdogStage}` : NO_RECORD));
    }
    if (s.launcherClosed) return out('runtime_handoff_failed', joined(where, closedRecord ? '' : NO_RECORD));
    return out('play_blocked', joined(where, 'PLAY did not start the game'));
  }
  const gameClosed = s.normalExit || gameQuit || s.endedBySignal;
  if (s.normalExit) return out('normal_exit', joined(where, closedLoading ? 'closed while the game was still loading' : ''));
  if (!s.firstPresent) {
    if (s.watchdog || !gameClosed) {
      return out(s.firstFlip ? 'black_screen' : 'startup_hang', joined(where, s.watchdog ? `watchdog: ${watchdogStage}` : NO_RECORD));
    }
    return out('startup_hang', joined(where, s.endedBySignal ? signalLine : 'closed before the first frame'));
  }
  if (s.endedBySignal) return out('ended_unexpectedly', joined(where, signalLine));
  if (gameQuit) return out('normal_exit', joined(where, 'quit requested by the system'));
  if (!modern) return out('unknown', joined(where, 'a log from a version before 0.1.1, which wrote no closing record'));
  return out('ended_unexpectedly', joined(where, NO_RECORD));
}
