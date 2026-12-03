# Online play: The Pit of Agonies

Sons of Sparta PC can turn the game's original two-player local Pit into an invitation-only online session. Both players
need the same supported game build (`CUSA57767` 1.00 or 1.01), the same port build, and a copy of this port.

The service is the existing Cloudflare Worker `sons-of-sparta-bug-report`; its report Durable Object is untouched. A
second SQLite-backed Durable Object, `SOSLobby`, holds identities, friendships, presence and the private two-seat
session. The Worker address stays the old one, with the multiplayer socket at `/lobby`.

## Launcher

1. Open **Online** and turn **Online play** On (default Off). The page then shows the **Settings**, **Friends** and
   **Lobby** tabs; the selected tab carries the underline.
2. **Settings** holds **Online name**, **Your friend code** and the **Connection test** panel. The identity is
   `sos_online_identity.ini` in the user folder; the friend code is derived from it.
3. **Connection test** measures the service, STUN, router and relay exactly as the reference ports do. The Lobby,
   Public, Direct, Router and Relay rows are measurements, never assumptions. Online play stays blocked on PLAY until a
   test finishes on the UDP port the game will use; PLAY then opens Settings, highlights the panel in gold and focuses
   **Run test**. A limited direct path is usable when the relay is available.
4. **Friends** holds the incoming and outgoing request counts, request cards, **Add a friend** and the friend rows.
   **Lobby** holds the public visibility switch and the players listed there when enabled. The Pit remains
   invitation-only: there are no public rooms and no matchmaking.
5. While Online play is On, every cheat is turned Off and the Cheats page shows
   `Cheats are disabled while Online Play is enabled`. The configured cheat hotkey (F10 by default) shows the same
   message for two seconds in-game. Connection failures and disconnects leave the lock in place.

## Playing

Online play is remote local co-op: the host runs the original native two-player Pit, and the guest watches the host's
game and sends its controller. There is one simulation, on the host.

1. Host starts the game normally and enters **The Pit** from the title menu.
2. On **SELECT CHALLENGERS**, press `Y` on Xbox, `Triangle` on PlayStation or `F9` on the keyboard while the second seat
   is free. The picker also opens when the friends list is empty.
3. The shortcut opens **INVITE FRIEND**. Online compatible friends are listed first; offline, busy or incompatible
   friends stay visible but cannot be chosen.
4. The first invitation creates the private two-seat session, then sends the invitation. One friend may be invited and
   one remote player may be seated; the server rejects more.
5. The guest accepts from the in-game popup or from the launcher's Online page. The service assigns seat 1. The guest
   does not load The Pit, travel anywhere or pick challengers.
6. Once the authenticated direct peer path is up, the host starts sending its game's picture and sound and the guest's
   game shows them from the first decoded picture: the host's Select Challengers screen first. The "Joining" dialog is
   only shown until that picture exists.
7. When the guest's controller input reaches the host, exactly one remote controller is registered. **One Challenger**
   is disabled, **Two Challengers** takes the focus and a notice tells the host the friend joined. The host confirms
   Two Challengers; nothing starts by itself.
8. Everything after that is the original game on the host: loading screens, rooms, combat, enemies, damage, score,
   waves, results and the return to the Pit menu. The guest sees the same picture and hears the same sound.

Controllers: the host's physical controller is Kratos. The guest's physical controller (sticks, triggers, buttons,
releases) travels over the authenticated input channel to the host's virtual second controller, which is Deimos. The
guest's pad reaches the game only during native two-player play; in Select Challengers and in the menus it is neutral,
so the host alone confirms and cancels. On the guest, the local game reads a neutral pad while the host's picture is
shown, and the guest's overlay (Leave menu) keeps the pad to itself. With two instances on one PC only the focused
window reads the physical controller. A physical second controller on the host keeps native local co-op.

The guest leaves with `F9` while watching: **Leave** ends the session, `Esc` goes back to the picture. If the guest
leaves before Two Challengers was confirmed, the host's remote controller is released, One Challenger and the normal
menu selection return and Invite Friend is offered again. No start request exists that could run later.

### The stream

The host captures only its own game's final image (after post processing, before overlays and notices) in the
renderer's present step, scales it to the stream size with its aspect preserved, reads it back without waiting for the
GPU and encodes H.264 on the pinned LGPL FFmpeg: hardware first (Media Foundation hardware encoders on Windows), then
the system's software encoder. The practical profile is 1280x720 at 60 fps and 6 Mbit/s; the host lowers the rate, the
frame rate (30 fps) and the size (960x540) from the guest's reports and raises them again when the path is clean. The
game's own audio (main and music ports, after their volume) goes as 48 kHz stereo PCM chunks of 256 frames; the guest
plays it on its own device stream and mutes the local game's audio, keeping the game's audio thread paced.

Frames are numbered and split into datagrams of at most 1200 bytes. A frame that cannot be completed is dropped, the
decoder is never fed a broken chain, and the guest asks for a key frame (one request per quarter second). Receive and
decode queues are bounded and an overdue picture is dropped instead of shown, so latency never accumulates. Picture and
sound carry the host's capture time and are played together. Controller input and session control travel on their own
small datagrams and never wait for video.

`SOS_STREAM_KBPS` (1200 to 12000) sets the starting bitrate and `SOS_STREAM_SOFTWARE=1` forces the software encoder, for tests.

Video is sent only on a **direct** UDP path. The Worker's relay carries input and control, never a game stream: a guest
that can only be reached through the relay is told so and the session ends instead of loading the Worker. A relay for
video would need a separate transport with its own bandwidth budget.

Windows hosts need a Media Foundation H.264 encoder (hardware or the system's software encoder). Other platforms build
without an encoder for now and refuse to host with a clear message; they can still watch a Windows host.

## Current limitations

- The software H.264 encoder of Windows buffers about 16 frames (roughly a quarter second at 60 fps); the hardware
  encoders do not. The log says which one is in use.
- The guest's own game keeps running underneath the host's picture with neutral input, at its normal frame rate.
  The guest's own saves are never written from the host's game.
- Only 8-bit swapchain formats are streamed; an HDR window shows the guest's own game.
- The guest's picture is presented at the guest game's frame rate.
- Verify every step above with two clients against the production Worker; the headless tests cover the protocol, the
  codec, the session logic and the native hooks, not a real game session.
## Leaderboards

The launcher's **Leaderboards** page (right below Online) has the tabs Players, The Pit, Trophies, Community and My
Records. It is a port of the Dragon's Crown Pro PC Leaderboards on the same Worker and lobby as online play. The game
stays authoritative: every result comes from its own Pit state, and a value the game does not keep is shown as `--`,
never as 0.

Summary cards keep **Pit Runs** (every run that started), **Clears** (runs completed successfully), **Defeats** (runs that
ended in defeat) and **Deaths** (each time a player died) apart: a run can also end in a Willful Retreat, a quit or an
interruption, and a co-op partner can revive a dead player, so a cleared run can hold deaths. Clears carry a gold edge and a
star, Defeats and Deaths a red edge and a skull, in Community, My Records, the Players table and the Worker admin Leaderboards
tab; every other card has a small muted icon (crossed swords, trend, people, gamepad, globe, door, clock) drawn from shapes or
the launcher's own SVGs, and an unknown value takes no accent. The Players boards Pit Runs Played, Solo, Local and Online Co-op
Runs show Runs, Clears and Deaths; Most Defeats and Most Deaths are boards of their own, descriptive, not achievements.

Deaths are this port's own observation (the game keeps no death total): `PlayerCharacterState.OnDead`, the listener of
`Vitals.OnDead`, which the game raises once when `Vitals.dead` turns on; the dead player is the slot of
`PitModeManager.PlayerInstances` whose Pawn the character state belongs to (slot 0 Kratos, slot 1 Deimos). In co-op a dead
player can be revived by the partner (`PitPlayerReviveInteractable.StopCountdownRoutine`, after `reviveResolved`) or by the
super move (`PitPlayerUtils.RevivePlayer`); revives are counted apart. Only deaths inside an open Pit run in Pit mode count:
campaign deaths, enemies, NPCs and the inactive Deimos of a solo run never do, a repeated callback in one frame counts once,
and nothing after the run's outcome counts. Online, Kratos's deaths are the host's and the Deimos deaths while the guest
controlled Deimos are the guest's, credited only when the lobby saw the guest stay; later Deimos deaths stay character-level
only. Results carry them as `player_deaths` (older lobbies ignore the key); a run from an older client has no Deaths, shown as a
dash and never as 0, and an interrupted run's partial count is kept locally but never published as a total. Deaths by rooms
cleared use the rooms the game had scored as cleared at that moment.

### Taking part

- **Online Play** plus **Leaderboard Participation** (Online page, right under Online play, On by default) and the
  Leaderboards notice confirmed once (`leaderboards_notice = 1`). Participation never turns Online Play on; solo and
  local co-op play without publishing anything. Online Play (Off on a fresh install), Participation and the confirmed notice are
  written to the settings file the moment they change, without Save or Play, and are read back at the next start; turning
  Online Play off keeps both. `-ForceOnline` of `tools/online-instance.ps1` only overrides the instance's session.
- Participation Off is kept per account on the lobby (`lb_participation`), sent in every hello
  (`leaderboard_participation`) and changed live with `leaderboards.participation`. It hides every published record of
  the account from every board, Friends, Show Me, search, duos and the counts, and stores nothing new from it. Turning it
  back On shows the earlier records again, never anything played while it was Off.
- Each result is stamped `publish` when it is recorded; a result waiting for delivery loses a consent withdrawn later
  and is never widened.
- An online co-op guest is published only with its **own** consent: its hello says `leaderboard_publish` (Online Play,
  Participation and the notice), and the lobby stamps that on the run when the host binds it. The host's consent never
  publishes the guest.

### What is measured, and from where

The Pit hooks (`src/sos_pit_stats.cpp`, table generated by `scripts/pit_stats_sites.py` from the IL2CPP metadata and code
of CUSA57767 1.00 and 1.01, identical field offsets in both) read only plain fields of `PitModeManager`'s statics; no game
method is called from a hook.

| Data | Native source |
|---|---|
| Run start | `PitMode_RunSetup.EnterState` (the jump into the Pit). Opening the Pit menu is not a run. |
| Outcome | `PitMode_Victory` clear, `PitMode_Defeat` defeat, or Willful Retreat when `AddScoreAsAgonyPoints(cashOut: true)` ran before it, `PitMode_Reset` the pause menu's exit (quit), `PitMode_InitialSetup` or the state machine disabled with the run open: left without an outcome. A game closed during a run is reported as interrupted at the next start. |
| Score | `CurrentRunScore` at the end (the game's own formula, Agony points included). Best score during the run from `AddValueToScore`. |
| Rooms cleared | `AddValueToScore` calls from the room-end coroutine with points (combat rooms only); 21 on a clear (every path of the map has 21 combat rooms, bosses at 5, 12 and 21). |
| Agonies | `AgoniesInCurrentRun` at the start and end: type (`AgonyType`, ids `health` Fear, `magic` Misery, `spirit` Despair, `regeneration` Torment, `explosion` Calamity, `health_drain` Pain, `momentum` Dread, `status_effect` Anguish, `meter_gate` Terror) and level (the game's stack + 1; every Agony stacks 0 to 2, `PitAgonyMechanic.MAX_STACK`, so levels are 1 to 3 and a player's mastery at most 27). Agony changes: the new and upgrade score calls in `AddNewActiveAgony`. |
| Challenges | `GambleChallenge.StartChallenge` (its `GambleChallengeType`) and the gamble room's result callback (Success or Fail). The shipped room pools (`PitRoomsPool`, identical in both builds) place five: Nocrates, Defender, Deadeye, Imbibe and Foresight. Avoidance has scenes but is in no pool; the other enum values are placeholders without scenes or classes. The lobby refuses a result that names a type the game cannot place. |
| Permanent upgrades | `GeneralSaveData.PermanentUpgradesData` at the run start and end: the level of each of the 14 `PermanentUpgradeType`s (only eight have data and can be bought; a level the game cannot reach is refused). |
| Mode | `IsCoopActive`; online co-op when the online guest's controller is the native second player. |
| Time | Wall clock from the run start to its outcome (timing version 1), and the native `CurrentRunTime` (combat time only). |

Not measured, for lack of a native source: enemies defeated, damage dealt or taken (the game keeps no per-run counter), Symbols of Suffering (no such string exists in either build; the only trace is a UI field named
`symbolsOfSuffering`, and the currency the game banks is Ashes of Agony, which is not measured per run), rooms entered. The Enemies Defeated board
is not offered. `rooms_cleared` (also sent as `depth`) counts the game's room-clear score calls, so Community's
**Rooms Cleared Before Defeat** is the most common number of rooms a defeated run had cleared, not the room it ended in.
`PitModeManager.CurrentDepth` counts Pit Stop sections, not rooms, and is not used.

### Boards

Players: Pit Runs Played, Pit Runs Cleared, Rooms Cleared, Solo Runs, Local Co-op Runs, Online Co-op Runs, Time Played.
The Pit: Highest Score, Deepest Run, Most Clears, Fastest Clear, Most Agonies, Agony Mastery (the highest level of each
Agony cleared, added), Challenges Completed, Best Duo. Trophies: Trophy Collection and Trophy Hunters (clean unlocks).
Periods are UTC weeks from Monday, months and All Time; scopes Global and Friends; ties go to the earlier result.

- Highest Score ranks the game's own score, which already counts the Agonies chosen; a personal best keeps its Agony
  configuration.
- Fastest Clear compares only clears of one play mode and one exact Agony configuration (every Agony at its level). A run
  in which Skip Dialogue skipped a line or fast-forwarded a scene, or whose native time exceeds the wall clock, keeps its
  clear but not its time. Pausing only adds time. The comparison also holds the permanent-upgrade tier: Base when none of
  the upgrades that change how fast a run clears (rare gear odds, Grace of Agon frequency, orb
  potency and Olpe refill: types 1, 5, 6 and 12) is owned, Upgraded when any is; prices, Blood Orbs, Ashes and the retreat
  pedestal do not touch a clear. The lobby invents no difficulty multiplier between tiers. A time from a client that did
  not read the upgrade levels is not ranked. The time is wall clock from the run start to the Victory: loading and pause
  time are inside it, the frame rate is not, and the native combat timer is kept only to flag an implausible time.
- Best Duo pairs two accounts in a fixed order, so the same players are one duo whoever hosts. Each clean run counts once.

### Online co-op

There is one simulation, on the host, and one run. When the native run starts with the guest's controller as the second
player, the host's game sends `pit.bind {room, run}` on its existing lobby link; the lobby records the host and the guest
it sees seated and connected in that room, with the guest's own consent. `pit.close` records whether that guest was still
seated at the end; a seat that leaves, expires or a room that closes marks the guest gone. The host alone delivers the
result; a report of a bound run from any other account is refused (`not_host`), and a run id binds once.

The lobby counts one run in every community total (rooms, score, time, outcomes), one participation for the host and one
for the guest, and one duo result. A guest who left before the end gets the run played but not its outcome, progress or
duo. An online co-op result without a binding ranks for nobody (`party`). The guest's own game records nothing while it
shows the host's game, and unlocks no trophies.

### Save integrity

Kept outside the saves in `user/online_integrity.dat` (the Dragon's Crown format: atomic replace, an OS lock on
`online_integrity.dat.lock` held by the launcher and every game process, never overwritten when unreadable or newer). A
mark is never cleared.

- Scopes: the Pit progression (`pit`) of the global save `GOWSOSSAVE999` (attempts, clears, high score, Ashes of Agony,
  permanent upgrades and Agony completions, shared by every campaign slot), and each campaign slot `GOWSOSSAVEn`
  (`campaign`).
- What a Pit run keeps for good (verified in both builds): a clear banks Ashes of Agony, completes the run, raises the
  high score and the Agony levels; a Willful Retreat banks Ashes and counts an attempt; a defeat or leaving through the
  pause menu counts an attempt only; quitting the game mid-run keeps nothing. Podium purchases of permanent upgrades and
  Agony unlocks are saved at once, whatever happens to the run after. So a gameplay cheat during a Pit run marks the Pit
  progression when the run is a clear or a Willful Retreat and the global save is written, and an item added in Pit mode
  (its Ashes could fund a purchase) marks it at the next write whatever the outcome. A cheat outside the Pit marks the
  campaign slot the game writes next. When the context cannot be told (no Pit hooks on the build), the written save is
  marked unknown.
- Unknown is never clean. A Pit progression with cheat marks keeps every later run of it off the boards.
- Existing saves: the first time the game mounts a save container of the title, that container and its siblings are
  recorded as existing before tracking (`preexisting`). That is not evidence of cheats and not a certificate: My Records
  says "No Cheats Recorded" and that earlier progress is not certified; only runs played after that are judged, and no
  historical run is made from a saved high score. When gameplay cheats were configured in the settings at that moment, the
  progress is marked unknown instead. A progression the game creates itself is tracked from its first write ("Clean
  Progress").
- Integrity follows the progression, not the folder name. `user/save_lineage.json` keeps, per progression, a ledger of the
  progression fingerprints (SHA-256 of the save's progression fields; settings such as volume are left out) its
  containers held; the game records the state it is about to save before the save is committed. A mounted container
  whose content matches a state of one known progression is that progression, whatever it is called: a renamed folder, a
  copy, a backup the game restores or a copy under another user id inherits its marks (a restore into another progression
  moves the container into the restored one's lineage). Content no recorded state explains, or two progressions both
  held, is unknown and never ranks: an imported save, a save edited outside the game, a save from another PC, an unreadable
  ledger or integrity file. Marks are written before the save they describe; when that write fails, or the ledger cannot be
  updated, the progression reads unknown, never clean.
- A campaign slot is its own progression: marking one never marks another because the global save was written. Cheat
  activity waits as pending until the container it benefited is written, and a failed mark keeps it pending.
- This tracks the official client; it is not anti-cheat. A modified client, memory editing, or an external editor that
  reproduces a recorded state is not detected.

### Cheat eligibility

A run is eligible only with a clean Pit progression (0), no gameplay cheat or multiplier on at its start, at any frame
during it or at its end, and no cheat turned on or item added during it. Turning a cheat off before the end never restores
the run. The lobby recomputes eligibility from the integrity and attempt flags; the client's `eligible` alone never makes
a result eligible. Unlock The Pit Early, graphics, display, controller, frame rate, localization and accessibility options
are not considered. Trophies are still earned with cheats; a trophy earned while a cheat was on or after one was used this
session is not a clean unlock.

### Delivery

The game thread only hands results to a queue. A background thread keeps them in `user/pit_telemetry.dat` (header
`SOSPT 1 <friend code>`, atomic, at most 200, 13 days), sends up to 20 per `pit.report` on its own short sign-in
(`presence: false`: never shown online, no room, no session count), retries after 30 s doubling to 30 minutes, and forgets
accepted and duplicate results. Another account's queue is discarded. Event ids are kept 90 days on the lobby, so a result
resent after a crash is a duplicate. Every run is also kept on this PC in `user/pit_history.dat` (the newest 100, ranked or
not), which My Records shows with the reason a run did not rank.

Trophies: the launcher shares the collection read from `user/trophy/<NP id>/progress_user1.txt` with
`leaderboards.collection` when it differs from what the lobby last accepted (`user/leaderboards_trophy_sync.txt`): ids,
grades and times only, never the Trophy Key or a file. A clean unlock is reported after the trophy service wrote it,
platinum included; previews, loaded progress and failed writes never are.

### Lobby

`server/lobby/src/lobby/leaderboards.js`, `pit_telemetry.js`, `pit_sessions.js`, `pit_data.js` and
`trophy_collection.js`, on the existing `SOSLobby` Durable Object (no new binding or migration; every table is created
with `CREATE TABLE IF NOT EXISTS`). Capability `leaderboards: 1` and `pit_telemetry: 1` in the hello answer. Older clients
send none of the new fields and keep working; a newer client on an older Worker shows "Unsupported server version" on the
page, keeps its results queued and plays normally. Report requests may be 48 KiB; every other request keeps the 4 KiB
limit. Reads and reports have their own rate limits per account, address group and lobby. The dashboard's Leaderboards tab
shows the aggregate figures, outcomes, room distribution, Agony and challenge statistics, integrity and refusal reasons,
bindings, participation and trophies.

## Two isolated instances on one PC (production service)

Online testing uses the existing production Cloudflare Worker; no local lobby, localhost server or endpoint override is
needed. Each instance keeps its own user folder, settings, saves, identity, friend code, online name, logs, UDP port and
window titles.

```
.\tools\online-instance.ps1 -Name a -ForceOnline -OnlineName SauloA -Build CUSA57767-1.01
.\tools\online-instance.ps1 -Name b -ForceOnline -OnlineName SauloB -Build CUSA57767-1.01
```

Instance `a` uses `user\test-client-a` and `build\logs\test-client-a`, instance `b` the same with `b`. The first start
copies `sons_of_sparta.ini` and the saves from `user\`; later starts keep the instance's own settings, saves and
`sos_online_identity.ini`, so the friend code and friendships survive a restart. `-ForceOnline` turns Online play On in
that instance only, `-OnlineName` sets its display name, and `-Build` pins the launcher and game to that prepared build
(`CUSA57767-1.00` or `CUSA57767-1.01`). The default ports are 7201 for `a` and 7202 for `b`; use `-Port` for another
name. `SOS_INSTANCE` labels the launcher and game window titles, for example `God of War: Sons of Sparta PC [a]` and
`God of War: Sons of Sparta PC [b]`, while the frame-rate and resolution readouts keep refreshing normally. Use
`-PrepareOnly` to create the folders and settings without starting a game.

The default resource profile keeps A's settings and runs B windowed at 720p with audio muted. Use `-Resources Light`
to apply that profile to A as well, or `-Resources Normal` to restore earlier graphics settings that still match the
light profile. Both instances share the read-only game data and keep their controller-icon and shader caches separate.

`tools\online-lobby.ps1` remains available only for developing the Worker itself; it is not part of the supported
manual test path.

## Deployment (manual)

Run these commands from the repository root to review the dry run and deploy manually.

```
.\tools\worker.ps1 -DryRun
.\tools\worker.ps1
```

The dashboard at `/admin` shares one `SOS_DASHBOARD_TOKEN` session between Bugs and Dashboard. `/admin/multiplayer`
opens the metrics tab. The additive migrations keep `ReportObject` at `v1` and add `SOSLobby` in `v2`.

## Tests

`tools\test_online.ps1` (also the `online` group of `tools\test.ps1`) builds and runs the headless C++ online and Online
page tests and the Node lobby/report tests. It checks the Settings/Friends/Lobby sections and tab underline, the
Connection test panel and PLAY gating, the saved test result, identity stability, friend-code derivation, bounded
input packets, ordering, replay and cross-session rejection, the guest pad gate, two-seat capacity, invitation
accept/decline/expiry, lobby listing, additive schema upgrade, build compatibility, relay frame routing, the Worker
configuration, edge upgrade limits, per-address socket caps, rate limits and the instance window-title suffix. The
`launcher` group adds Online settings: environment overrides, duplicate-key normalisation, Connection test persistence,
automatic cheat deactivation and the cheat lockout. The `online-instance` group runs
`tests\online_instance_tests.ps1` on a synthetic build tree: both builds, the exact
`-Name`/`-ForceOnline`/`-OnlineName`/`-Build` arguments, isolated folders, identity and settings persistence, the
production endpoint, the same launcher/runtime environment, and no process started under `-WhatIf`. The `cheats` group
covers Online Play turning toggles and multipliers Off, dropping pending one-shot actions and removing native hooks. The
`stream` group (`tools\test_stream.ps1`) tests the stream protocol, fragmenting and reassembly, packet loss and key frame
recovery, bounded queues, A/V playout, audio mixing and rate control, and, once `tools\build.ps1` has built the pinned
FFmpeg, encodes and decodes synthetic 720p60 frames with measured latency. The pit-online-native group runs the real
detours on both builds and the host/guest session logic. No game, launcher, window, GPU, audio device or production
service is started.

The `leaderboards` group (`tools\test_leaderboards.ps1`) tests the integrity store, Pit run telemetry and eligibility, the
delivery queue, the local history, the launcher model, the ten Pit statistics detours on the real method bytes of both
builds (`scripts\pit_stats_sites.py --check --fixtures`) and the Worker's Pit, duo, trophy and participation rules.
