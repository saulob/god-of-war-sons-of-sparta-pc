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
