<div align="center">

# God of War: Sons of Sparta - PC Port

### The PS4 version of God of War: Sons of Sparta running natively on Windows, on Android (ARM64), Linux and Steam Deck, with exclusive online co-op in The Pit of Agonies, worldwide leaderboards, trophies, True Ultrawide, up to 4K, 240 fps and the TRG launcher

[![Latest release](https://img.shields.io/github/v/release/saulob/god-of-war-sons-of-sparta-pc?style=for-the-badge&label=release&color=e0bb32&labelColor=07101f&include_prereleases&cacheSeconds=300)](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/saulob/god-of-war-sons-of-sparta-pc/total?style=for-the-badge&color=e0bb32&labelColor=07101f&cacheSeconds=300)](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux%20%7C%20Steam%20Deck%20%7C%20Android-00acc1?style=for-the-badge&labelColor=07101f)

<a href="https://recomplauncher.com/game/god-of-war-sons-of-sparta-pc"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

<sub>The game's original PS4 x86-64 code runs directly on the PC, with replacement PS4 system libraries and a Vulkan renderer derived from <a href="https://github.com/shadps4-emu/shadPS4">shadPS4</a>. It is not an emulator. <b>The game itself is not included</b>: bring your own legally obtained God of War: Sons of Sparta PS4 package.</sub>

</div>

<img width="1918" height="811" alt="2026-11-25_18-02" src="https://github.com/user-attachments/assets/a2f109ac-be18-44a5-89b5-9ad51de1db1d" />

## What's new in v0.3.0

This is the **first official Android (ARM64) release**, together with fixes and compatibility work for Windows and Linux.

- **Android**: an ARM64 APK for Android 11 and newer with the launcher, the game, cheats, the online client, an on-screen touch controller and a GPU driver selector. Tested on a Motorola Edge 30; device coverage is still limited. See [Android](#android)
- **Language selector**: **Settings > Language** offers English, Português (Brasil) and System language, with a much wider Portuguese translation of the launcher and the port's in-game menus. New installations start in English
- **Automatic aspect ratio**: **Automatic (Match Display)** picks the listed shape closest to your monitor or phone screen
- **Loading indicator**: it now also appears with Skip Intro off, stays hidden while the intro video plays and keeps moving while the game loads
- **Graphics and compatibility**: changes for legacy Intel Gen9 and Gen9.5 graphics on Windows, aimed at missing text, menus and scenery, **not yet confirmed on real Intel hardware**, and a compatibility profile for Vulkan 1.1 and 1.2 drivers. See [docs/GPU-COMPATIBILITY.md](docs/GPU-COMPATIBILITY.md)
- **Performance and stability**: switching VSync during play keeps frame pacing in step with the display, Windows updates check free space and recover from an interruption, and the game window no longer waits for a focus report under Gamescope
- **Gameplay fixes**: with Cutscene Fast Forward, the parts of a cutscene that move characters with physics or scripted walks play at the original speed (reported in the Skolopendra fight, awaiting player confirmation)

The full list is in the [release notes](docs/RELEASE_NOTES_v0.3.0.md).

## Features

### Online and community

- **Exclusive Online Co-op in The Pit of Agonies**: Kratos and Deimos with one invited friend, as Remote Play of the original local co-op. The host runs the game; the guest receives the picture and sound over an encrypted direct connection and sends its controller back. The campaign stays single-player. See [Online play](#online-play)
- **Worldwide Leaderboards**: Players, The Pit, Trophies, Community and My Records pages, with Global and Friends scopes, weekly, monthly and all-time periods, and optional participation. See [Leaderboards and statistics](#leaderboards-and-statistics)
- **Local PS4 trophies** (`NPWR58134_00`, 36 trophies) shown on the launcher's Trophies page, with an in-game notification (icon, name and grade) and chime that the page's **Trophy Notifications** settings control: on or off, position, duration, size, and the sound and its volume separately
- **Friends**: friend codes, requests and invitations in the launcher's **Online** page, plus an optional listing of the players who chose to be visible

### Gameplay

- **The Pit of Agonies from the beginning**: the game's own challenge mode, reachable without finishing the story first. See [The Pit of Agonies](#the-pit-of-agonies)
- **Local two-player co-op in The Pit**: the original local co-op, with Kratos and Deimos on the same PC. The story campaign stays single-player
- **Unlock The Pit Early** and **Unlock Hermes Mode**: two independent launcher options, off by default, that open The Pit and the game's own Hermes Mode from the start. Your campaign save is never modified. See [Hermes Mode](#hermes-mode)
- **Skip Intro**: skips the startup logos and video and continues to the title screen
- **Loading overlay**: an animated indicator, in the launcher's language, while the game loads behind a black screen. With Skip Intro off it stays hidden during the intro video
- **Skip Dialogue** advances one spoken line per confirm press and can briefly speed up supported cinematic timelines. See [Skip Dialogue](#skip-dialogue).
- **Reveal Full Map** uncovers unexplored areas while keeping the game's real exploration progress. See [Reveal Full Map](#reveal-full-map).
- **Cheats**: God Mode, Super Armor, Infinite Spartan Spirit, Infinite Magic, Damage Multiplier (up to 10x), Movement Speed, Jump Height and Pass Through Gates, all Off by default, with the item actions Add 1000 Blood Orbs and Add 10 Upgrade Materials. The launcher's **Cheats** page saves the defaults; **F10** (configurable under Controls > Port hotkeys) changes them for the current session only. Cheats are disabled while Online play is On. See [Cheats](#cheats)
- **Exit Game** in the title menu
- **SaveData** with atomic writes and backups

### Graphics and display

- **True Ultrawide Hor+**: 21:9 and 32:9 show more of the world at the sides with the same vertical view, without stretching the gameplay image. The HUD and menus keep their proportions
- **Up to 4K**: render at 720p, Native (1080p), 1440p, 1800p or 4K. Above 1080p the game runs in its PlayStation 4 Pro mode
- **High frame rates**: 30, 60 (Original, default), 90, 120, 144, 165, 240 or Unlimited frames per second, with drift-free frame pacing
- **Graphics**: SMAA anti-aliasing, anisotropic texture filtering (Game, 2x, 4x, 8x, 16x), AMD FSR 1 upscaling and RCAS sharpening, VSync and graphics card selection. The cards are detected in the background, so the launcher stays responsive while the driver loads
- **Display**: Windowed and Borderless Fullscreen (**F11** switches while playing), monitor selection, and the 16:9 Original, 16:10, 21:9 Ultrawide, 32:9 Super Ultrawide, 4:3 and 5:4 shapes, or Automatic (Match Display), which picks the listed shape closest to the selected monitor (the screen on Android)

### Controllers

- **Controllers**: DualShock 4, DualSense, Xbox and other SDL gamepads. **Controller prompts: Automatic** shows Xbox symbols while an Xbox controller is used and PlayStation symbols otherwise, or can be forced to either; the Xbox A/B/X/Y, LB/RB and LT/RT glyphs appear in the game's menus and dialogs, including the Settings dialog, the campfire menu, the Map and Region Report screens and The Pit

### Launcher and platforms

- **Bug Report page** in the launcher, with a scrubbed log preview, an optional crash report and **My reports**. See [Reporting problems](#reporting-problems)
- **Language**: the launcher, the port's in-game menus and the Android screens are in English or Portuguese (Brazil). New installations start in English; **Settings > Language** keeps your choice, and **System language** follows the system language. The game's own text keeps its language
- **Self-updater**: the launcher can install a newer release of the port; the installed game files and the `user` and `logs` folders are kept. On Windows the update checks free space first, and an update interrupted by a crash or power loss is undone the next time the launcher starts
- **RecompLauncher**: install and start the port from [RecompLauncher](https://recomplauncher.com). See [Installing](#installing)
- **Native builds**: Windows x64, and a native Linux x86-64 AppImage that needs no Proton or Wine
- **Android**: an ARM64 APK; see [Android](#android)

## Online play

**Exclusive Online Co-op in The Pit of Agonies.** The original game offers local co-op: Kratos and Deimos on one PC with two controllers. This port adds **online co-op through an integrated Remote Play** of that local mode. The host's PC runs the only copy of the game, with Kratos and Deimos exactly as in local co-op; the guest receives the host's picture and sound and sends its controller input back, which the host treats as the second controller. Nothing is simulated on the guest's PC. It works only in The Pit of Agonies; the story campaign is single-player.

### Starting a session

1. On both PCs, open the launcher's **Online** page and turn **Online play** On (Off by default). Choose an **Online name** and run the **Connection test**; PLAY stays blocked until a test has finished.
2. Exchange **friend codes** and add each other under **Friends**. The Pit is invitation-only: there are no public rooms and no matchmaking. The optional **Lobby** listing only shows the players who turned their visibility On.
3. The host starts the game, enters **The Pit** and, on **Select Challengers**, presses `Y` / `Triangle` or the online menu shortcut to open **Invite Friend**, then chooses a friend who is online.
4. The guest accepts the invitation from the in-game popup or from the launcher's **Online** page. From the launcher, **Accept and play** keeps the invitation for up to three minutes while the game starts, and the game joins by itself. A guest who is in the middle of a game is warned first: accepting returns the guest's own game to its title screen and **unsaved progress is lost**, as with the game's own Return to Main Menu.
5. The guest sees the host's game. When the guest's controller reaches the host, **Two Challengers** becomes available and the host confirms it. The guest plays **Deimos**; the host plays **Kratos**.

### What the guest receives and sends

- **Peer to peer, encrypted**: picture, sound, controller input and session control travel only over a direct UDP path between the two PCs, sealed with AES-256-GCM under keys the two PCs agree on per session. The service only introduces the two players; it never carries the game, and there is no relayed play.
- **Video and audio**: the host streams its game's own image (up to 1920x1080 at 60 fps, 20 Mbit/s, adapting to the connection) as H.264, using a hardware encoder when one is available (NVENC, AMD AMF or Media Foundation on Windows; NVENC or VA-API on Linux and Steam Deck) and x264 on the CPU otherwise, together with the game's own audio. Resizing the host's window does not change the stream.
- **Remote control of the second player**: the guest's controller buttons, sticks and triggers drive Deimos in combat and in every native menu (chests, Gear, results). Vibration is not sent to the guest.
- **Shortcuts**: `F9` on the keyboard or `L3 + R3` on the controller open the online menu; on the guest it opens **ONLINE SESSION**, with the Xbox / PS guide button as an alternative. Both shortcuts are configurable under **Controls** in the launcher.

### Joining, leaving and ending a session

- The guest leaves from **ONLINE SESSION > Disconnect**. The guest's own title screen, sound and controller come back, and the guest stays online for another invitation.
- The session ends when a run ends (clear, defeat, Willful Retreat or the pause menu's exit) or when the host returns to the main menu or leaves The Pit. The guest sees **SESSION ENDED** for a normal or voluntary end, and **HOST DISCONNECTED** after a crash or a lost connection; each side gives up after eight seconds of silence. Both players stay online and can start another session without restarting.
- A guest who leaves before the host confirmed Two Challengers releases the remote controller; the host gets One Challenger back and Invite Friend is offered again.

### Saves, trophies and cheats

- **The guest's saves are protected**: while it is a guest, a PC writes none of its own saves and unlocks none of its own trophies. Its game waits on the title screen, muted, with a neutral controller, and is never taken back into the game it left.
- **Cheats are disabled while Online play is On**, on both PCs, so a session is never played with gameplay cheats. Cheats that were On are turned Off when Online play is turned On.

### Requirements and limits

- The same port version on both devices and a direct UDP connection between them (UPnP is tried by default). Sessions are private and have two seats.
- **Game versions can be mixed**: each player may have `CUSA57767` 1.00 or 1.01, on Windows, Linux or Android. The guest only sees the host's game, so nobody has to change the installed game or its saves, and a run counts for the host's version. Friends who still use an earlier version of the port may show a player on the other game version as incompatible.
- **Validated so far by playing**: two instances on one Windows PC with the 1.01 build, and a Windows PC with an Android phone, both on 1.00 and with 1.00 on the phone and 1.01 on the PC. Other mixes of 1.00 and 1.01 have passed automated tests only. Play between two separate PCs, Linux and Steam Deck has **not** been validated.
- The online service must run the version published with this release. With an older service the game says so, and online play and the Leaderboards stay unavailable until it is updated.

See [docs/ONLINE.md](docs/ONLINE.md) for the full flow, the shortcuts, the session messages, the stream, the security model and the limitations.

## Leaderboards and statistics

The launcher's **Leaderboards** page has the tabs **Players**, **The Pit**, **Trophies**, **Community** and **My Records**. The game stays authoritative: every result comes from its own Pit state, and a value the game does not keep is shown as `--`, never as 0.

- **What is tracked**: Pit runs, clears, defeats and deaths, rooms cleared, score, time, Agonies and challenges, play mode (solo, local co-op or online co-op) and trophy collections. Boards cover Highest Score, Deepest Run, Fastest Clear, Most Clears, Most Agonies, Agony Mastery, Challenges Completed, Best Duo, Trophy Collection and Trophy Hunters, by week, month and all time, Global or Friends.
- **Participation is optional**: **Leaderboard Participation** has its own switch on the **Online** page and a one-time notice. Turning it off hides every record of the account from every board. An online guest is published only with its own consent.
- **Integrity**: a run is ranked only when the Pit progression is clean (no cheat marks), no gameplay cheat or multiplier was on at its start, during it or at its end, and nothing was added by cheat during it. Cheat marks are kept outside the saves and are never cleared. A save that existed before tracking began is marked "not certified" and only runs played after that are judged; an imported or externally edited save never ranks. This tracks the official client; it is not anti-cheat.
- **Trophies** are still earned with cheats, but a trophy earned with a cheat on is not a clean unlock for the trophy boards.

If the online service is unreachable, the game plays normally and results wait on your PC until they can be delivered.

## The Pit of Agonies

The Pit of Agonies is the game's original challenge mode and is part of both supported builds. The **Unlock The Pit Early**
option on the launcher's **Gameplay** page, off by default, shows the game's own title menu entry before the main story is
completed. The Pit keeps its original local two-player co-op for Kratos and Deimos. The option marks nothing as completed
and is independent of **Unlock Hermes Mode**; turning it off restores the original unlock requirement. The original cheat
code still works and unlocks both modes.

<img width="1918" height="813" alt="2026-11-25_18-06" src="https://github.com/user-attachments/assets/251dd2f8-5ff0-417a-ad4e-231f2e249efb" />

## Hermes Mode

Hermes Mode is the game's original speedrun mode. The **Unlock Hermes Mode** option on the launcher's **Gameplay** page,
off by default, makes it selectable immediately on the original GAME MODES screen alongside Campaign and Erebus Mode,
without completing the campaign or entering the secret code. Turning the option off restores the original unlock
requirement; the original cheat-code unlock and existing Hermes saves keep working. As in the original game, the selected
game mode is stored with the save and cannot be changed afterwards.

## Skip Dialogue

Set **Skip Dialogue** to **On** on the launcher's **Gameplay** page, then start the game. The default is **Off**,
including after Reset and in older settings files.

The shortcuts are separate from the game's confirmation and jump button and live on **Controls > Port hotkeys**. Press
**G** on the keyboard or **Y** on an Xbox controller (**Triangle** on PlayStation, the top face button on Nintendo
layouts) to advance the current spoken line. Keyboard and controller work at the same time, one press advances one line,
and a held key or button never repeats. **A/Cross** keeps jumping and confirming the game's own prompts without
triggering Skip Dialogue. On Xbox and PlayStation layouts the game may also use **Y/Triangle** for one of its own
actions while a line is showing; that native action is not blocked, so the shortcut can both skip the line and perform it.

Click a shortcut and press the new key, or click the Skip Dialogue controller row and press the new button, to change
them; Esc or Back cancels and keeps the previous value. **Reset Keys**, also on Controls, puts every keyboard control,
the port hotkeys and the Skip Dialogue button back to their defaults without changing the On/Off option. The Gameplay
description and the Cheats menu close hint always name the saved shortcuts. A port hotkey cannot share a key with
another port hotkey, so one press never opens a menu and skips a line at the same time. The defaults avoid the keys the
game already uses: **Tab** is the touchpad and **F** is R2.

The same option includes Cutscene Fast Forward. Eligible cinematic timelines of at least 15 seconds may run at 10×
temporarily after an accepted press. The game continues to evaluate the timeline, and its original speed returns
when the pending continues are handled, the timeline stops, or the three-second timeout expires. Parts of a timeline that move
characters with physics or scripted walks play at the original speed, and lines can still be skipped during them. The
speed also drops briefly where a step would pass over a gameplay event. Other sequences can still advance
individual spoken lines. The game's own full-cutscene controls remain separate.

The hooks use the CUSA57767 1.00 USA and 1.01 USA profiles, including the consolidated 1.01 installation.
They require AVX. The game log reports when a line advances, when a timeline speeds up, and why its speed returns.
The PS5 behaviour reference is [SoS-PS5](https://github.com/OverkillLabs3/SoS-PS5).

## Reveal Full Map

In the launcher's **Gameplay** page, set **Reveal Full Map** to **On** before starting the game. It is **Off** by default,
including after Reset and in older settings files. It supports CUSA57767 1.00 USA and 1.01 USA, including the consolidated
1.01 installation.

The map shows the terrain under the exploration cover, eligible Region Report entries, and authored map markers on
valid tiles. Opening the map refreshes the original tracker for NPCs, Sacred Olive Trees and Sacred Monuments. The
game's other marker conditions still apply.

Campsites and Temples of Olympus use the original map icons. A locked destination appears dimmed and the game replaces
its preview with the live marker when you discover it. The previews never enter the fast-travel list. The original quest,
route, player and screenshot markers follow their own availability rules. Exploration totals, collectible and objective
completion, saves and trophies continue to use the game's actual progress. Turn the setting **Off** and restart to see
the map based on that progress, including any areas you explored while it was **On**.

Both builds ship 46 campsite and 10 temple entries. On map open, `Reveal Full Map points:` reports the catalog,
original and preview counts by category, along with duplicates, invalid positions and entries awaiting an original
marker. It also counts the NPC, olive-tree and monument records read from the authored catalog. The preview hooks
require an AVX-capable host and matching code fingerprints. A refused hook group leaves the
terrain and authored-marker reveal available.

## Cheats

The launcher's **Cheats** page holds the defaults for the next game, saved in `user\sons_of_sparta.ini`; every cheat is
Off until you turn it on. While playing, **F10** (or the key saved under **Controls > Port hotkeys > Cheats menu**) opens
the Cheats menu over the game, below the frame counter when it is shown. Keyboard, mouse
and controller work in it (D-pad or left stick to move, A/Cross to change a row; the Cheats menu key, Escape or B/Circle
close it). Changes made there apply to the current session only and are never saved; the next game starts from
the launcher's values again.

| Group | Cheat | Values |
| --- | --- | --- |
| Player | God Mode, Infinite Spartan Spirit, Infinite Magic | Off / On |
| Combat | Super Armor (take damage normally without knockback, hit stun or knockdown; independent of God Mode) | Off / On |
| Combat | Damage Multiplier (the player's hits on enemies) | Off, 2x, 4x, 6x, 10x |
| Movement | Movement Speed (the player's own walking and running) | Off, 2x |
| Movement | Jump Height | Off, 2x, 4x, 6x |
| Movement | Pass Through Gates (closed gates and supported barriers; normal collisions stay solid) | Off / On |
| Items (Cheats menu only) | Add 1000 Blood Orbs, Add 10 Upgrade Materials | one-shot actions |

**Pass Through Gates** is selective, not a global NoClip: only closed gates, barriers and blocks the game names as such are
ignored, and only for the player's colliders; floors, walls, platforms, ladders, terrain, enemies and everything else stay
solid. The gate is never opened and no quest, save or progression flag is changed. Turning it Off during a crossing keeps the
collisions ignored until the player is clear of the gate (the row shows **Pending** meanwhile), then restores each pair to
the state it had before. Crossing gates out of the order the game expects can reach areas early, and the game may react to
that; no guarantee is made for paths the game was not designed to allow. See [docs/CHEATS.md](docs/CHEATS.md) for the
supported name families, the PS4 hooks and the known limits.

Both CUSA57767 1.00 and 1.01 are supported. A cheat changes the game's code only while it is On; Off is the original
code. See [docs/CHEATS.md](docs/CHEATS.md) for how each
one works and its limits.

## Android

The Android package runs the game's own x86-64 code on ARM64 phones through the FEXCore translator, with the same
Vulkan renderer, launcher, settings, saves, cheats and online client as the PC builds.

Android support has been tested on a Motorola Edge 30 running Android 14, including online co-op with Windows. Compatibility and performance may vary across devices. Device coverage is still limited: that phone (Adreno 642L) is the only one the game has been run on, in
sessions of a few minutes, and Mali phones are unproven.

- **Requirements**: a 64-bit ARM phone with Android 11 or newer, a kernel with 4 KiB memory pages (16 KiB-page
  phones install the app but cannot start the game), and a GPU driver with Vulkan 1.1 or newer. Drivers without Vulkan
  1.3 or robustness2 use the renderer's compatibility fallbacks, which have not been tried on a phone yet
- **Game data**: install the game on the phone from your own PS4 package (`CUSA57767` 1.00 or 1.01) on the launcher's
  **Play** page. The APK contains no game files
- **Game Storage**: the game files can be installed on internal storage, a microSD card or a USB drive, and moved later without the package; saves and settings stay on the phone, and a game already installed is used where it is. Untested on a device; see [Android storage](docs/android/STORAGE.md)
- **Install**: download `SonsOfSpartaPC-v0.3.0-android-arm64.apk` from the release page, allow installation from that
  source when Android asks, and open **Sons of Sparta PC**
- **Saves and updates**: saves and settings are kept in the app's private storage and cannot be exported. Install a new
  version **over** the installed one; **uninstalling the app deletes your saves**
- **Launcher**: works upright and sideways and follows the phone's rotation and font size. Upright, a bottom bar holds
  Play, Settings, Online and More; sideways, the PC sidebar returns. Back closes the open sheet or dialog first
- **First start**: the first start of each build prepares the controller button icons once, with a progress bar on the
  game screen; Back cancels it and it runs again next time
- **Controls**: physical controllers and the on-screen controller, which stays on beside a controller unless
  **On-screen Controller** is Off (touch menu or the launcher's **Controls** page); the icon at the top opens the game menu (online menu,
  cheats, touch settings, exit), and **Show Settings Button** (On by default, same places) can hide it, Android Back then
  opening the menu. Skip Dialogue is one press of Triangle by default, on a physical or the on-screen controller, and can
  be changed on the launcher's **Controls** page. While the on-screen controller is shown, a tap on the picture outside its buttons no longer
  opens the Map; the wide button left of Start does
- **Screen rotation**: the game picture, its menus and the Remote Play picture are drawn already turned to the phone's
  orientation, so Android does not rotate every frame; seen on one phone
- **GPU Driver**: the launcher's Display page offers Automatic, the phone's System Driver and seven bundled Turnip
  and PanVK drivers (including the community build **Stable Turnip v2**, which Automatic loads with SYSMEM on Adreno 830
  with Android 14 or newer, from a Dragon's Crown Pro PC report on one phone; untested with this game), a **GPU Memory Mode** (Automatic, GMEM or SYSMEM) for the bundled Turnip drivers, lets you mark the
  last start's picture as correct or as a problem, and **Capture next start** saves a few pictures of the next start
  to the logs, to diagnose a black screen
- **Quad Rendering** (Display page, next game start): Default keeps the proven quad route, Geometry Shader and Indexed
  Triangles are alternative routes with no device testing yet; compatibility may vary
- **Android Performance Hints**: used automatically on Android 13 or newer when the phone's system supports them, so
  Android can adjust CPU clocks to the game's frame work; other phones run the game without them, and the game log says
  which case applies. The effect is not measured on a device yet
- **Online**: an Android player can join a Pit session and host one, using the phone's hardware H.264 encoder or x264
  as the fallback, and crossplay with Windows, Linux and other phones, with game version 1.00 or 1.01 on either side. The
  connections pass automated tests between real Windows, Linux and Android processes; co-op has been played between a
  phone and a Windows PC with 1.00 on both, and with 1.00 on the phone and 1.01 on the PC
- **Diagnostics**: **Recovery tools > Share device diagnostics** opens the share sheet with a device report that leaves out
  paths and addresses; the app sends nothing by itself

Technical documentation, the build commands and the manual test list are in [docs/android](docs/android/README.md).

## What you need

- Windows 10 or 11, 64-bit
- **Or:** 64-bit Linux on x86-64, including the Steam Deck, with glibc 2.31 or newer; the system's VA-API library (`libva.so.2`, `libva-drm.so.2`, installed with the graphics
  drivers on SteamOS and desktop distributions) is optional and only enables hardware video encoding and decoding for
  Online play (see [Linux and Steam Deck](#linux-and-steam-deck))
- A graphics card and driver with **Vulkan 1.3** (tested). Drivers with only Vulkan 1.1 or 1.2 start through a
  compatibility profile that has not been tested on real hardware
- An x86-64 processor with **AVX** and **POPCNT**: Intel Core 2nd generation (Sandy Bridge) or newer, or AMD FX or newer.
  **AVX2 is not required.** Processors without AVX are not supported. The game's PS4 code also uses MOVBE, BMI1, LZCNT, F16C and SSE4a; on a processor without
  them the port supplies them in software
- **Your own legally obtained God of War: Sons of Sparta PS4 package** of a supported build:

| Build | Package |
| --- | --- |
| `CUSA57767` USA **1.00** | The base game package |
| `CUSA57767` USA **1.01** | The official 1.01 update, installed over 1.00 |

Some USA 1.01 packages ship as one consolidated package whose metadata says `APP_VER 01.00`, `VERSION 01.01`. The
launcher recognizes it as 1.01, verifies the bundled executable and modules against the supported 1.01 build, and installs
it directly; an unknown executable is refused even when the metadata matches.

Both builds have the same features. The PC port version (`0.3.0`) identifies the port, launcher, runtime and renderer; the
game build (`1.00` or `1.01`) identifies the original game content installed from your own `.pkg` files.

## Installing

### RecompLauncher

Add the port in [RecompLauncher](https://recomplauncher.com/game/god-of-war-sons-of-sparta-pc) and select your own PS4 `.pkg` for USA `CUSA57767` 1.00 or a
consolidated 1.01. If you choose 1.00 you can also supply the official USA 1.01 update PKG. The release ZIP and AppImage
carry the RecompLauncher manifest (`recomplauncher.json`).

RecompLauncher installs the files with `--sos-prepare --game=PATH [--update=PATH]` and starts the game with
`--sos-skip-launcher`. Use absolute package paths and omit the whole update argument when you have no update.
In managed mode, `RECOMPLAUNCHER=1` and `RECOMPLAUNCHER_DATA` select the external folder. It holds prepared files
and boot images under `game/`, settings at `user/sons_of_sparta.ini`, saves under `user/data/savedata/` and
`user/savedata/`, and logs under `logs/`. RecompLauncher manages program updates. Standalone installs keep their
own launcher, updater and data folders.

### Standalone

1. Download **SonsOfSpartaPC-v&lt;version&gt;-windows-x64.zip** from the [latest release](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/latest) and extract it into a folder you can write to.
2. Run **sons_of_sparta.exe**. The launcher opens.
3. On the **Play** page click **Install game...** and select your own `CUSA57767` 1.00 `.pkg` file, or a consolidated USA 1.01 package.
4. *(Optional)* Click **Install update...** and select your own official `CUSA57767` 1.01 update `.pkg`. **Remove Update...** returns to 1.00 at any time; your saves are kept.
5. Press **PLAY**. To bring the launcher back after turning **Show this launcher** off, hold **Shift** while starting or start with `--launcher`.

**The game itself is not included**: the release contains no game package or executable, and the port does not download the game.

### Updating

Windows users of any earlier release must install v0.3.0 over the existing installation and keep the `game`, `user` and
`logs` folders. From the 0.1 series, extract the Windows ZIP over it: the built-in updater of those versions cannot
install this release. From the previous release, use the built-in updater or the ZIP. On Linux and Steam Deck, replace
the AppImage with the new one in the same folder. On Android, install the new APK over the installed one.

## Screenshots

<img width="1918" height="816" alt="2026-11-25_18-05" src="https://github.com/user-attachments/assets/08df1988-706b-437a-bb17-773cad726463" />

<img width="1918" height="819" alt="2026-11-25_18-05_1" src="https://github.com/user-attachments/assets/9dfbd707-bdf2-45b6-8176-74500ece230d" />

### Linux and Steam Deck

**Compatibility may vary: Linux has had less runtime testing than Windows.** This is a native Linux build, not Proton or Wine, with the same launcher and options as Windows; the only
Windows-only option is **Allow overlay programs**. The AppImage is built on Ubuntu 20.04 and passes the automated Linux
tests and packaging checks. The release includes fixes based on reports from real Linux and Steam Deck systems, but
runtime coverage is still more limited than on Windows, and Online play has not been played on Linux or Steam Deck.
Please report Linux-specific problems with the log (see
[Reporting problems](#reporting-problems)).

1. Download **SonsOfSpartaPC-v&lt;version&gt;-x86_64.AppImage** from the [latest release](https://github.com/saulob/god-of-war-sons-of-sparta-pc/releases/latest) and make it executable (right-click > **Properties** > **Permissions** > **Is executable**, or `chmod +x`).
2. Run it. The launcher opens.
3. Install your own game package from the **Play** page, exactly as on Windows, then press **PLAY**.

An AppImage normally mounts itself with FUSE. Where that is not possible, it extracts itself and runs from there
automatically. Requirements and details are in [docs/LINUX.md](docs/LINUX.md).

### Adding to Steam

1. In Steam, choose **Games > Add a Non-Steam Game to My Library...** and browse to `sons_of_sparta.exe` (Windows) or the
   AppImage (Linux, or Steam Deck Desktop Mode).
2. On Linux and Steam Deck keep the AppImage executable and in a writable folder (or set `SOS_PORTABLE_DIR`). Do **not**
   force Proton: it is a native Linux program.
3. Optional custom Steam artwork can be set by right-clicking the library entry. See [docs/STEAM-ARTWORK.md](docs/STEAM-ARTWORK.md).

### Windows SmartScreen

Windows may warn the first time you run the program, because the release is not digitally signed. If you downloaded it
from this repository's releases page, choose **More info**, then **Run anyway**. The release notes give the SHA-256 of
each release file and the VirusTotal links of the Windows ZIP and the AppImage.

### Saves and settings

Everything is kept next to the program, so copying the whole folder to another PC takes your data with it:

| Folder | Contents |
| --- | --- |
| `user/sons_of_sparta.ini` | Launcher and game settings |
| `user/data/savedata/` | Your saves, written atomically with backup copies |
| `user/bug_reports.json` | The receipts of the Bug Reports you sent |
| `logs/` | One log per run |
| `game/` | The installed game, unpacked from your own package |

On Linux these folders sit next to the AppImage file when that folder is writable, and under
`$XDG_DATA_HOME/SonsOfSpartaPC` (default `~/.local/share/SonsOfSpartaPC`) otherwise. `SOS_PORTABLE_DIR` chooses
another folder.

## Reporting problems

The easiest way is the launcher's **Bug Report** page: describe the problem, choose the log of that session and press
**Send report**. The log is scrubbed before the preview and the report are built: user and computer names, private
folders, addresses and secrets become placeholders, while crash and GPU diagnostics stay. The preview shows exactly what
is sent. When a crash dump was written, **Attach crash report** adds it; clear the box to send the log alone.
The page can stay open while you play: a session that ends appears in the list within a few seconds, and one that ended
with a problem is selected unless you already chose a log.

On Android the page lists the game sessions too. A session that crashed, stopped responding or was ended by the system
is marked with how it ended and is selected first, also after the launcher or the phone restarted. Nothing is sent until
you review it and press **Send report**.

Every report returns a **Report ID**. **My reports** on the same page shows its status and developer replies, and offers
the player test answer (`Yes, fixed` / `No, still happening`) when a fix awaits it. It needs no account. If the service
cannot be reached, the page says so and keeps your text. See [docs/BUG_REPORT.md](docs/BUG_REPORT.md) for the protocol
and privacy model.

You can also open an [issue](https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues) and attach the newest log
from the `logs` folder.

## Known limitations

- **Linux and Steam Deck** have known compatibility limitations: built and checked automatically, with fixes from real Linux and Steam Deck
  reports, but runtime coverage is still more limited than on Windows.
- **Android** has been tested on one phone only. Mali GPUs are unproven, The Pit runs below 30 FPS on that phone, and
  SD card and USB storage, hosting an online session and leaving and returning to the game are not fully validated.
- **Online co-op** exists only in The Pit of Agonies and has been played only with two instances on one Windows PC and
  the 1.01 build, and between a Windows PC and an Android phone (on 1.00, and 1.00 with 1.01). Runs played between two separate PCs, on Linux and on Steam Deck are not validated. It needs a
  direct UDP path between the players, an encoder or enough CPU for x264 on the host, and the online service published
  with this release.
- **Leaderboards** are tracked by the official client and are not anti-cheat: a modified client or an external editor that
  reproduces a recorded state is not detected.
- **Processors without AVX2** (Intel Sandy Bridge and Ivy Bridge, AMD FX): these are covered by compatibility tests
  that check the supplied instructions one by one against the real game code, but the game has not yet been played on
  such a processor. MOVBE and BMI1 are emulated as they run there, which may cost performance.
- **Shapes other than 16:9** have known compatibility limitations: the game was authored for 16:9, so some 2D scenes
  may show the edges of their original backgrounds. The boot splash video stays 16:9.
- **4K and the other resolutions above 1080p** need a powerful graphics card.
- **Vulkan 1.3 is recommended**: Vulkan 1.1 and 1.2 drivers start through a compatibility profile that is untested on
  real hardware. Update the graphics driver if Vulkan device creation fails; the message names what is missing. On laptops with two graphics
  cards, choose the discrete one on the launcher's **Display** page.
- **Legacy Intel graphics on Windows**: Skylake and Gen9.5 integrated GPUs using an Intel 101.x Windows driver switch
  every guest graphics pass to classic render passes, avoiding a known `igvk64.dll` crash inside
  `vkCmdBeginRendering`. NVIDIA, AMD, Intel Arc, Iris Xe and Mesa ANV keep dynamic rendering. Text and scenery can
  still go missing on these GPUs: it was reported with the previous release on HD Graphics 530, UHD 630 and Comet Lake UHD Graphics.
  This release changes how vertex data is stored for and read by their driver, which is not confirmed on that hardware
  yet; see
  [docs/GPU-COMPATIBILITY.md](docs/GPU-COMPATIBILITY.md).
- **Overlays**: third-party Vulkan overlays (RivaTuner, Bandicam, OBS hooks) can interfere with graphics start-up. Keep
  **Allow overlay programs** off unless you need it.

## Building it yourself

### Windows (MSYS2 CLANG64)

```powershell
.\tools\setup.ps1                # checks the prerequisites
.\tools\build.ps1                # incremental development build
.\tools\test.ps1                 # the current development focus
.\tools\test.ps1 -Full           # the complete headless test suite
.\tools\test.ps1 -Preflight      # seconds: stale test scripts, Linux FFmpeg build host, Android signing; builds nothing
.\tools\package.ps1              # Release build, dist\SonsOfSpartaPC-v<version>-windows-x64\ and its verified ZIP
.\tools\package-release.ps1      # the whole local release: test gate, Windows ZIP, Linux AppImage, notes
```

One PowerShell session drives every platform; the Linux build and tests run in the WSL distribution `UbuntuBuild` without any
WSL command, path or `bash` typed by hand, and the Android steps need no device:

```powershell
.\tools\build.ps1 -Linux                          # Linux build (UbuntuBuild, incremental)
.\tools\build.ps1 -Android                        # signed ARM64 Release with FEX and the video core
.\tools\build.ps1 -All                            # Windows, Linux and Android, one report
.\tools\test.ps1 -Filter cheats                   # one feature on Windows
.\tools\test.ps1 -Linux -Filter avplayer          # only these Linux suites (wildcards allowed), never the whole gate
.\tools\test.ps1 -AndroidTests -Filter native-hooks   # the FEX programs of that feature on the device
.\tools\test.ps1 -Full -Linux -AndroidTests       # every platform's tests, one report
.\tools\build-android-device.ps1                  # signed APK to the phone's Download folder (no install, no launch)
.\tools\android-logs.ps1                          # collects the app and device logs
```

Every run ends with a report that names the platform of each step (PASS, FAIL, SKIPPED, BLOCKED or INTERRUPTED) and keeps one
log per step; a missing UbuntuBuild, signing key or tool is BLOCKED with the reason, never a pass. `-FailFast` stops a run at its
first failed step. See [docs/android/BUILD.md](docs/android/BUILD.md) for the Android commands.

`tools\test.ps1 -Full` checks both supported builds from the sources and needs no game installed; a local boot image or game
folder only adds evidence, and its absence is reported as `DATA UNAVAILABLE`, never as a pass or a failure. The build
and test scripts show their progress and end with one report; the full output is in `build\logs\validation`, and
`build\logs\validation\latest\summary.txt` is the file to share when something fails (`-Verbose` prints everything).
`.\tools\test.ps1 -AndroidAll` validates the Android builds and `-All` the whole project
([reports](docs/android/BUILD.md#build-and-test-reports)).
Independent test groups run three at a time (`-TestJobs 1-4`, `SOS_TEST_JOBS`, or `-Sequential` for one by one); groups that share the
WSL distribution, the GPU build tree or loopback ports take turns, and groups that measure real time run last, alone. The static
audit of the selected groups' scripts fails a stale group in seconds, and `-FailFast` stops at the first failure while keeping the report
and the logs.
A group that passed is remembered under `build\test-cache` with a fingerprint of the working tree (uncommitted changes included), its test
scripts, the toolchain and the machine and game data it reads. The next run reports it as `CACHED PASS` with the run it comes from, and
runs it again as soon as anything it depends on changed; failed, interrupted, skipped or device-bound groups are never reused, so an
interrupted run resumes where it stopped. Groups that measure real time are reused only inside the run that ran them, and a group whose
inputs are fully known (the files its compiled test reads) stays cached when only unrelated files changed. The Linux suites run by
`-Linux` keep their own results the same way, under the same rules, and the report counts them as `CACHED`. `-Fresh` ignores earlier
results on both platforms and runs every selected check again (compiled test programs whose inputs are unchanged are still reused),
and `SOS_TEST_CACHE_MODE=off` turns the cache off.

`tools\package-release.ps1` builds the Linux AppImage in the Ubuntu 20.04 WSL2 distribution `UbuntuBuild` (`-WslDistro <name>` picks another,
see [docs/LINUX.md](docs/LINUX.md)), fails if either platform fails, and writes each VirusTotal entry as PENDING. After the
files have been scanned and the URLs recorded, `tools\package-release.ps1 -NotesOnly` regenerates the notes without
building or touching any package (see [docs/RELEASE_SECURITY.md](docs/RELEASE_SECURITY.md)). Nothing uploads, tags or
publishes anything. The release version is the project `VERSION` in `CMakeLists.txt`.

### Linux (Ubuntu 20.04, x86-64)

From Windows use `.\tools\build.ps1 -Linux` and `.\tools\test.ps1 -Linux`. On a Linux machine run the scripts directly:

```sh
./tools/build.sh --release --test
./tools/package-linux.sh
```

See [docs/LINUX.md](docs/LINUX.md) for the full Linux build and AppImage details.

### Repository layout

| Path | Purpose |
| --- | --- |
| `src/` | Native loader, PS4 compatibility runtime, patches and trophy engine |
| `gpu/` | shadPS4-derived Vulkan video core, shader recompiler, GnmDriver, VideoOut, AvPlayer |
| `launcher/` | TRG launcher: install, settings, controls, trophies, Bug Report and updater |
| `tools/` | Build, headless test and local release packaging scripts (Windows and Linux) |
| `scripts/` | Build parity, import preflight, lifecycle and patch verification gates |
| `tests/` | Headless unit and mutation test suites |
| `server/lobby/` | The Cloudflare Worker for Bug Reports and the invitation-only Pit lobby, with its dashboards and tests |
| `packaging/` | Application icons, Linux desktop and AppStream metadata, packaged README and licenses |
| `assets/launcher/` | Launcher art and icons |
| `docs/` | Platform, import and engineering documentation |

## Sponsoring

God of War: Sons of Sparta PC is maintained and developed in my free time. If you enjoy the project or find it useful, consider supporting its continued development.

<p align="center">
<a href="https://github.com/sponsors/saulob" target="_blank"><img src="https://img.shields.io/badge/GitHub%20Sponsors-Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white" alt="GitHub Sponsors"></a>
</p>

## Credits

- God of War and God of War: Sons of Sparta belong to their respective rights holders. This is an unofficial fan-made PC port. It is not affiliated with or endorsed by Sony Interactive Entertainment, Santa Monica Studio or any other rights holder, and it contains no game package or executable.
- [shadPS4](https://github.com/shadps4-emu/shadPS4) for the Vulkan renderer, shader recompiler, GnmDriver, VideoOut, AvPlayer and kernel event queues the video core is built on (GPL-2.0-or-later; see `gpu/VENDOR.txt`)
- [gow3_pc](https://github.com/FelipePrado0/gow3_pc) and its lineage, MediEvil PC and uncharted-ndc-native, through which the video core came to this port
- The Dragon's Crown Pro PC port, the base of the loader, launcher and renderer, and the dreams-pc and catherine-full-body-pc ports for parts of the PS4 system library stubs (see [docs/INVESTIGATION.md](docs/INVESTIGATION.md))
- [TRG Launcher](https://github.com/TekRantGaming/trg-launcher), the launcher interface, pinned at v1.1.0, licensed under the MIT License
- [SMAA](https://github.com/iryoku/smaa) by Jorge Jimenez et al., and AMD FidelityFX Super Resolution 1
- [LibAtrac9](https://github.com/Thealexbarney/LibAtrac9) by Alex Barney for ATRAC9 audio decoding
- The licenses of the libraries the release includes are in the `licenses` folder of the ZIP

## AI disclosure

AI tools were used to assist with code analysis, development, debugging and documentation. Changes were directed, tested and reviewed by the maintainer.

## License

Original code in this project is licensed under the GNU General Public License v2.0 or later (GPL-2.0-or-later). See [LICENSE](LICENSE).

Third-party components retain their respective licenses and notices. See [packaging/licenses/THIRD-PARTY-LICENSES.txt](packaging/licenses/THIRD-PARTY-LICENSES.txt), with the full component license texts in `packaging/licenses/components/`.

The game package and executable are not included. God of War: Sons of Sparta and its assets are not covered by this project's license.
