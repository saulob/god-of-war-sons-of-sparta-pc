# Online play: The Pit of Agonies

Sons of Sparta PC can turn the game's original two-player local Pit into an invitation-only online session. The original
game offers local co-op only; the port adds online co-op through an integrated Remote Play of that mode, **exclusively in
The Pit of Agonies**. The story campaign has no online play. Both players need port versions with the same
online protocol and a supported game build (`CUSA57767` 1.00 or 1.01); the two builds can play together
([Game versions](#game-versions)).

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
2. On **SELECT CHALLENGERS**, press `Y` on Xbox, `Triangle` on PlayStation, or the online menu shortcut (`F9` /
   `L3 + R3` by default, see [Shortcuts](#shortcuts)) while the second seat is free. The picker also opens when the friends
   list is empty.
3. The shortcut opens **INVITE FRIEND**. Online compatible friends are listed first; offline, busy or incompatible
   friends stay visible but cannot be chosen.
4. The first invitation creates the private two-seat session, then sends the invitation. One friend may be invited and
   one remote player may be seated; the server rejects more.
5. The guest accepts from the in-game popup or from the launcher's Online page. Its own game returns to the title screen
   first (see [The guest's own game](#the-guests-own-game)); only then is the invitation taken and the service assigns
   seat 1. The guest does not load The Pit or pick challengers. See
   [Accepting from the launcher](#accepting-from-the-launcher).
6. Once the authenticated direct peer path is up, the host starts sending its game's picture and sound and the guest's
   game shows them from the first decoded picture: the host's Select Challengers screen first. The "Joining" dialog is
   only shown until that picture exists.
7. When the guest's controller input reaches the host, exactly one remote controller is registered. **One Challenger**
   is disabled, **Two Challengers** takes the focus and a notice tells the host the friend joined. The host confirms
   Two Challengers; nothing starts by itself.
8. Everything after that is the original game on the host: loading screens, rooms, combat, enemies, damage, score,
   waves, results and the return to the Pit menu. The guest sees the same picture and hears the same sound.

Controllers: the host's physical controller is Kratos. The guest's physical controller (sticks, triggers, D-pad, face
buttons, Options/Start and Back/touchpad, releases) travels over the encrypted input channel to the host's virtual second
controller, which is Deimos, exactly as a second physical controller would: in combat and in every native menu (chests,
Gear, where each player confirms its own exit, results). Nothing is translated or synchronised by the port; the game
decides. A guest that falls silent for a quarter second releases every button, and the controller is released when the
guest leaves, the connection is lost or the session ends. On the guest, the local game reads a neutral pad while the
host's picture is shown. With two instances on one PC only the focused window reads the physical controller. A physical
second controller on the host keeps native local co-op. Vibration is not sent to the guest.

While the guest is connected and the host has not started the challenge yet, a small message stays on the guest's screen
naming the host and the shortcuts that open the online menu. It has no timeout; Select Challengers does not remove it. It
goes away when the challenge starts or the session ends.

The guest opens **ONLINE SESSION** with the online menu shortcut or the controller's guide button (Xbox / PS button). A
second press closes it. While the menu is open the host's player 2 gets a released pad. **Continue Playing** closes it;
**Disconnect** asks for confirmation, then ends the session: the stream, the decoder and the remote audio stop, the
guest's own title screen, sound and controller come back, and the guest stays online for a new invitation without a
restart.
On Steam Deck and in Steam Big Picture, Steam keeps the guide button; the controller combination needs no keyboard and no
Steam Input binding. If the guest leaves before Two Challengers was confirmed, the host's remote controller is released,
One Challenger and the normal menu selection return and Invite Friend is offered again.

### The guest's own game

The guest's PC simulates nothing of its own while it is a guest:

### Accepting from the launcher

**Accept and play** asks the service to keep the invitation before the launcher closes its connection, then starts the
game, which takes the seat by itself after signing in. No second confirmation is asked.

- The invitation is kept for **three minutes** from the accept. It can be taken once, only by the player it was sent to,
  and only for the session it was sent from. A lost connection while the game starts does not lose it.
- The host is not told that the invitation failed while the guest's game is starting; the guest only shows as offline
  until it signs in.
- **Decline** in the launcher, closing the launcher without starting the game, leaving the loading screen or closing the
  game before it joins release the host at once. A game that crashes or never starts leaves the invitation to expire.
- If the invitation expired or the host ended the session, the game returns to its own title screen and says so.

- Accepting during a campaign or a Pit run shows "Accepting returns your game to the title screen. Unsaved progress will
  be lost." The game's own Return to Main Menu is then used, so saves already queued as critical are finished and nothing
  else is written: the progress kept is what that menu option would keep.
- The return waits for a level load or an open save to finish. The invitation is accepted only once the title screen has
  been up for a second. If the title cannot be reached within 30 seconds, or the invitation is cancelled or expires, the
  entry is dropped: no seat is taken and no stream starts. A game that is still booting is waited for.
- During the session the game stays at its title screen, limited to 10 frames a second, with its audio muted and its
  controller neutral. The friend's picture is still shown at the display's rate.
- However the session ends, the guest is at its own title screen, online, and can accept another invitation or start the
  campaign. It is never taken back into the game it left.

What stays loaded: the title screen's own scene, the memory the game reserves when it starts, the renderer's caches and the
audio engine. The log's `[ONLINE-LOCAL] stage=` lines record the process memory, the game's memory, GPU memory, the local
frame rate and the stream's frame rate before the return, at the title, during the session and after it.

### Shortcuts

| Function | Default | Where to change it |
| --- | --- | --- |
| Online menu, keyboard (Invite Friend for the host, ONLINE SESSION for the guest) | `F9` | **Controls > Port hotkeys > Online menu** |
| Online menu, controller | `L3 + R3` | **Controls > Controller shortcuts > Online menu (controller)** |

The controller combination can be `L3 + R3`, `View / Back + R3`, `View / Back + L3`, `L1 + R3`, `R1 + L3` or Off. While
both buttons of the selected combination are held, and until both are released, the game receives neither; each button
works normally on its own, and Off leaves every button to the game. The keyboard key cannot be shared with a game control
or another port hotkey, and the combination cannot use the Skip Dialogue button. **Reset Keys** restores both defaults.
The choices are saved in `user/sons_of_sparta.ini` (`hotkey_online_menu`, `controller_online_menu`), take effect at the
next game start, and the in-game messages name the saved shortcuts. `Y` / `Triangle` for Invite Friend at Select
Challengers and the guide button are not configurable.

### How a session ends

| What happened | What the guest sees |
| --- | --- |
| A run ends: clear, defeat, Willful Retreat or the pause menu's exit | **SESSION ENDED** |
| The host returns to the main menu or leaves The Pit | **SESSION ENDED** |
| The host disconnects or closes the game on purpose | **SESSION ENDED** |
| The host crashes or the connection is lost for good | **HOST DISCONNECTED**, with "Lost contact with" the host when the guest notices the silence itself |

A host whose guest leaves on purpose is told "Player left". A session the host ended itself shows only "The session
ended", without an extra "Player left" when the guest answers by leaving.

When a run ends, whatever its outcome (defeat, clear, Willful Retreat, or the pause menu's exit to the Pit entrance),
the presentation plays to its end for both players. The session ends once the result has reached the service and the host
is back at the Pit entrance (or Select Challengers): the guest is told, leaves its own room, its own picture, sound and
controller come back, the host's remote controller is released and the room is freed. Both stay online, and Invite Friend
is offered again at Select Challengers for a new invitation without a restart.

Leaving The Pit ends the session at once, with or without a run: Return to Main Menu (and any other way back to the main
menu) once its confirmation is accepted, or The Pit being unloaded. The remote controller is released before the exit goes
on, so the guest never controls the host's menus or campaign; the guest is told in the same way, and the host waits at
most three seconds for a result still queued and three more for the guest to leave. An invitation still being set up is
cancelled. Pause, Gear, Pit menus, room loading and cancelling the exit confirmation keep the session.

Closing the game (Alt+F4, the window's close button or the game's exit) tells the service before the process ends: the
other player is told at once, the host's game keeps running and can invite again at Select Challengers. After a crash, a
killed process or a lasting connection loss, each side ends the session by itself after eight seconds of silence and
shows "Lost contact with" the other player, without waiting for the service to free the seat. A guest the host has not
heard at all is given up 23 seconds after it takes the seat (the time to establish the connection, plus the same eight
seconds); any message from it counts, not only controller input.

### The stream

The host captures only its own game's image (after post processing, before overlays and notices) when the game
flips, at the game's own resolution and never at the window's: the picture goes through the post-process pass once more
into a capture image of the stream size, is read back without waiting for the GPU and is encoded as H.264 on the pinned
FFmpeg. Resizing, maximizing or minimizing the host's window does not change the stream. Hardware first: NVENC, AMF, then Media Foundation hardware on Windows;
NVENC, then VA-API on Linux and Steam Deck. x264 (ultrafast, zerolatency) is the last resort everywhere and the log warns
that it runs on the CPU. A backend is used only after it turned a test picture around with at most two frames of delay;
B-frames and lookahead are off, and a rate change is applied in place where the encoder supports it. The guest decodes
with D3D11VA or VA-API where available. It asks the host for video only once its decoder is open, and it falls back to
software decoding only after the decoder fails three times on frames it had everything to decode. The stream starts
at the game's own picture, up to 1920x1080 at 60 fps and 20 Mbit/s, with its aspect ratio and no bars inside the video; the
size does not depend on the host's or the guest's window. The rate follows the guest's reports between 1.2 and 20 Mbit/s: a
healthy connection is not pushed above 20 Mbit/s, where 1080p60 already holds (`SOS_STREAM_KBPS` sets a higher start and
ceiling).
1080p is kept down to 7 Mbit/s, then the host falls back to 720p60, 720p30 and 540p30, and each step back up needs
headroom, so a healthy connection never settles on 720p. The log shows the capture, encode and display rates once every
five seconds, and the guest's window title shows the stream's resolution and the rate of its new pictures. The guest shows the host's
pictures at its own vblank rate, whether or not its own game flips. The
game's own audio (main and music ports, after their volume) goes as 48 kHz stereo PCM chunks of 256 frames; the guest
plays it on its own device stream and mutes the local game's audio, keeping the game's audio thread paced.

Frames are numbered and split into datagrams of at most 1200 bytes, followed by Reed-Solomon parity (20 percent, at least
one datagram): a frame that loses no more datagrams than its parity is rebuilt on the guest without a retransmission.
A frame that still cannot be completed is dropped, the decoder is never fed a broken chain (a decoder that falls too far
behind drops its whole backlog and starts again at a key frame), and the guest asks for a key
frame (one request per quarter second), also from a stream the host has already replaced. The host judges loss in
datagrams over the last second: it cuts the rate by a quarter above 10 percent, holds it between 2 and 10 percent and
probes upward below 2 percent, and a change of frame rate or size needs more headroom to be undone than it took to be made. Receive and
decode queues are bounded and an overdue picture is dropped instead of shown, so latency never accumulates. Picture and
sound carry the host's capture time and are played together: the playout delay follows the measured lateness of the
last two seconds of pictures (98th percentile plus one frame, at most 160 ms), rises at once when the network gets worse
and falls back within seconds, and the sound is queued one audio-device latency ahead of its picture. Controller input and session control
travel on their own small datagrams and never wait for video.

`SOS_STREAM_KBPS` (1200 to 40000) sets the starting bitrate, `SOS_STREAM_ENCODER` forces one encoder by name (such
as `h264_nvenc` or `libx264`) and `SOS_STREAM_SOFTWARE=1` allows only x264, for tests.

Every datagram between host and guest (picture, sound, controller and control) travels only on a **direct** UDP path
and is sealed with AES-256-GCM. Each side generates an X25519 key per room and publishes its public half to the Worker
over the authenticated websocket (`match.endpoint`, field `key`); the Worker hands it only to the other seat of that room
(`match.peer`, with that seat's player id). The shared secret of the two keys authenticates the hello (HMAC-SHA-256 under
an HKDF key bound to the room, both players and the build), so a datagram sender that is not the peer the Worker
introduced, a different room, player, build, key or an earlier channel cannot complete it. Both hello nonces feed the
session keys; each direction has its own key and counter, a sliding window refuses replays, replayed hellos are
rejected, and anything unsealed, altered, oversized or from an older session is dropped. A guest that can only be
reached through the Worker's relay is told so and the session ends: the relay never carries the game.

The channel counters in the game log are per session. `rejected` counts datagrams the channel refused; `early` is the part
refused before the new channel was confirmed, which includes datagrams of the previous session still waiting in the
socket.

The Worker is the trust anchor: it can introduce the wrong key, and the keys are not pinned across sessions. There is
no fallback: if the Worker delivers no valid key the session ends with a notice. The Worker must be updated for online
play (`server\lobby`: `match.endpoint` accepts and forwards `key`); players on an older Worker see
"The lobby service did not deliver a session key. Update the lobby service to play online." Update it with the
deployment commands below (dry run first); the change is additive and needs no migration.

## Game versions

Two numbers travel with every player, room and invitation:

- `build` is the online protocol, 17. It decides who can play together: older streaming and two-simulation builds cannot
  join.
- `image` is the installed game, `CUSA57767-1.00` or `CUSA57767-1.01`. The service refuses any other, and otherwise only
  shows and records it.

The host runs the only game of the session. The guest receives picture and sound and sends its controller, and the messages
about the session are the port's own, so no offset, hook or value of one game version reaches the other. Each process
installs the hooks of its own game version (`sos_pit_online_sites.h`, `sos_pit_stats_sites.h`) and refuses any other image.
A run is recorded by the host, under the host's version.

The rule lives in `compatible` (`server/lobby/src/lobby/protocol.js`) and `OnlineBuildsCompatible`
(`src/online/protocol.cpp`); `tests/fixtures/online_compatibility_cases.txt` keeps the two equal. The launcher and the game
follow the service's answer. The launcher of v0.2.0 also compares the game versions itself and shows a friend on the other
one as incompatible.

## Current limitations

- x264 costs host CPU time; the log names the encoder in use and warns when no hardware encoder started.
- Linux and Steam Deck use VA-API (`libva.so.2`, `libva-drm.so.2`) for hardware encoding and decoding when the system has it. Without
  it the AppImage says so on its standard error, keeps hardware video off and streams with x264 and software decoding;
  offline play and the game's videos are unaffected.
- The guest's own title screen keeps running, slowed, underneath the host's picture. While it is a guest its own saves are
  never written and its trophies never unlock.
- An invitation received during the guest's own Pit run is shown once that run ends.
- Vibration of the guest's controller is not sent from the host.
- Only 8-bit swapchain formats are streamed; an HDR window shows the guest's own title screen.
- The guest shows at most one new picture per frame its own window presents. A decoded picture that becomes due before the
  previous one was presented replaces it, so the shown rate can be lower than the decoded rate without any loss, notably
  with two instances on one PC. The log's `guest picture` line reports both and the present rate.
- Both players need a direct UDP path between them; there is no relayed play and no public matchmaking.

### What has been validated

- Played: two instances on one Windows PC with CUSA57767 1.01 (co-op play, either instance hosting, return to the main
  menu and session end), and a Windows PC with an Android phone, both on 1.00.
- Real play has covered 1.00 with 1.01 only between an Android phone (1.00) and a Windows PC (1.01). Not validated by real play: other mixes of the two versions, two separate PCs or networks, Linux and Steam Deck.
- The headless tests cover the protocol, the codec, the session logic and the native hooks, not a real game session.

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
| Outcome | `PitMode_Victory` clear, `PitMode_Defeat` defeat, or Willful Retreat when `AddScoreAsAgonyPoints(cashOut: true)` ran before it, `PitMode_Reset` the pause menu's exit to the Pit entrance or `ReturnToMainMenu` with the run open (quit), `PitMode_InitialSetup` or the state machine disabled with the run still open: left without an outcome. A game closed during a run is reported as interrupted at the next start. |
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

A run cut by a disconnection stays the host's run: its result is delivered as usual, the lost guest keeps only the time
the lobby saw them seated, and no duo is recorded. The binding and the close of a run are sent before the room is left,
and closing the game first writes any result not yet delivered to disk, for delivery at the next start.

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

The Worker forwards the peer key of `match.endpoint`; without it every session ends with "The lobby service did not deliver a session key". The published Worker has it. Sessions between game versions 1.00 and 1.01 need the Worker of these sources (`worker_build` `2026-12-23-sos-cross-version` in `/health/lobby`); an older one refuses them and changes nothing else. The Bug Report flow of the v0.1.0, v0.1.1 and v0.1.2 clients keeps working on this Worker (the `legacy_worker` Worker tests replay it from the released sources).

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
`stream` group (`tools\test_stream.ps1`) tests the stream protocol, fragmenting, parity and reassembly, random packet
loss with and without parity, key frame recovery, bounded queues, decoder start order, send pacing on a virtual clock, A/V playout, audio mixing and rate control, and, once `tools\build.ps1` has built the pinned
FFmpeg, encodes and decodes synthetic 1080p60 frames with measured latency. Its last step runs the two stream engines in real
time and needs an unloaded PC; `-DeterministicOnly` (Linux: `SOS_STREAM_DETERMINISTIC=1`) leaves that benchmark out. The pit-online-native group runs the real
detours on both builds and the host/guest session logic. The `crossplay` group runs the online runtimes of Windows, Linux
and a connected Android device against each other, in every combination of host, guest and game version, on the lobby server
run locally ([android/TESTING.md](android/TESTING.md#crossplay)). The `lobby-worker` group (`tools\test_lobby.ps1`) runs the
Worker's own tests and mutated copies of its compatibility rule. No game, launcher, window, GPU, audio device or production
service is started.

The `leaderboards` group (`tools\test_leaderboards.ps1`) tests the integrity store, Pit run telemetry and eligibility, the
delivery queue, the local history, the launcher model, the ten Pit statistics detours on the real method bytes of both
builds (`scripts\pit_stats_sites.py --check --fixtures`) and the Worker's Pit, duo, trophy and participation rules.
