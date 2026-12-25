God of War: Sons of Sparta — PC Port (v0.3.1)
==============================================

Native PC port of the PlayStation 4 release of God of War: Sons of Sparta
(CUSA57767, USA). The game's original x86-64 code runs natively on your PC
with replacement PS4 system libraries and a Vulkan renderer derived from
shadPS4.

NO GAME FILES ARE INCLUDED. Bring your own legally obtained PS4 package.

Supported Versions
------------------
- PC Port Version: 0.3.1
- Supported PS4 Game Builds:
    * CUSA57767 1.00 USA (base game)
    * CUSA57767 1.01 USA (official update 1.01, separate or consolidated package)

Both 1.00 and 1.01 expose equivalent features.

Requirements
------------
- Windows x64 (Windows 10/11) or Linux x86_64 (glibc 2.31+ / Ubuntu 20.04+;
  On Linux and Steam Deck compatibility may vary: the release includes fixes from
  real Linux and Steam Deck reports, but runtime coverage is still more limited
  than on Windows)
- Vulkan 1.3-capable GPU with current graphics drivers (Vulkan 1.1 and 1.2
  drivers start through a compatibility profile untested on real hardware)
- x86-64 processor with AVX and POPCNT (Intel Core 2nd generation or newer,
  AMD FX or newer); AVX2 is not required, processors without AVX are not
  supported

Quick Start
-----------
1. Extract this archive to a writable folder (Windows) or mark the .AppImage
   executable with `chmod +x` (Linux).
2. Run `sons_of_sparta.exe` (Windows) or `SonsOfSpartaPC-v0.3.1-x86_64.AppImage`
   (Linux).
3. On the Play page, click "Install game..." and choose your CUSA57767 1.00 .pkg,
   or a consolidated USA 1.01 package.
4. (Optional) Click "Install update..." and choose your official CUSA57767 1.01
   update .pkg. Use "Remove Update..." to revert to 1.00 without losing saves.
5. Configure Display, Graphics, Gameplay, and Controls, then click Play.
   Hold Shift on launch (or pass --launcher) to reopen the launcher later.

Key Features
------------
- True Ultrawide Hor+ (21:9 and 32:9) and configurable render resolutions
- Frame rate options: 30, 60, 90, 120, 144, 165, 240 FPS, or Unlimited
- SMAA anti-aliasing, anisotropic texture filtering (up to 16x), FSR 1
- Automatic / PlayStation / Xbox controller prompts and prepared Xbox icons
- Skip Intro, Exit Game in the title menu, and optional Unlock Hermes Mode
  (off by default; saves are never modified)
- Optional Unlock The Pit Early (off by default): the game's own The Pit of
  Agonies entry appears in the title menu before the story is completed, and
  saves are never modified. The Pit keeps its original local two-player co-op
- Exclusive Online co-op via Remote Play in The Pit of Agonies (off by default;
  the story campaign stays single-player): Kratos and Deimos with one invited
  friend. The host runs the game and streams its picture and sound directly to
  the guest, whose controller plays Deimos. Accepting returns the guest's own
  game to its title screen: unsaved progress is lost, and a guest's own saves
  and trophies are never written during a session. Cheats are disabled while
  Online play is On. F9 or L3 + R3 open the online menu (configurable under
  Controls). Needs a direct UDP connection; game builds 1.00 and 1.01 can play
  together, and updating the port on both sides is recommended. Validated with
  two instances on one Windows PC (1.01) and between a Windows PC and an Android
  phone; two separate computers, Linux and Steam Deck are not validated
- Worldwide Leaderboards (optional, own participation setting) with Pit boards,
  statistics, trophy rankings and a Community page; only runs without cheat
  marks are ranked. Friends, friend codes and invitations are on the Online page
- Trophy notifications (icon, name, grade and chime, configurable on the
  Trophies page) and trophy unlocking through the game's own Toolkit2 calls
- RecompLauncher manifest (recomplauncher.json) for installing and starting the
  port from RecompLauncher
- Optional cheats, all Off by default: God Mode, Super Armor (take damage
  normally without knockback, hit stun or knockdown; independent of God Mode),
  Infinite Spartan Spirit, Infinite Magic, Damage Multiplier (2x/4x/6x/10x),
  Movement Speed (2x), Jump Height (2x/4x/6x) and Pass Through Gates. The
  launcher's Cheats page saves the defaults; F10 (or the key set under
  Controls > Port hotkeys) while playing changes them for that session only
  (not saved) and adds 1000 Blood Orbs or 10 of each upgrade material
- Skip Dialogue (off by default): its own keyboard key and controller button on
  Controls > Port hotkeys (G and Y / Triangle by default), separate from the
  confirm and jump button; the Gameplay page describes the saved shortcuts. Y
  and Triangle can also perform their normal game action during a dialogue,
  because that native input is not blocked
- Reveal Full Map (off by default): shows unexplored terrain and the game's own
  undiscovered location, campsite and Temple of Olympus markers without changing
  exploration progress, discoveries, fast travel, saves or trophies
- Native SaveData with atomic writes and backups, plus full Trophy support

Save Data & Portable Files
--------------------------
- Windows: `user/`, `game/`, and `logs/` are created next to sons_of_sparta.exe.
- Linux AppImage: `user/`, `game/`, and `logs/` are created next to the AppImage
  file (or under $XDG_DATA_HOME/SonsOfSpartaPC if that directory is read-only).
  Set SOS_PORTABLE_DIR to override.
- Saves live under `user/data/savedata/`. Settings live in `user/sons_of_sparta.ini`.

Adding to Steam (Non-Steam Game)
--------------------------------
1. In Steam: Games -> Add a Non-Steam Game to My Library...
2. Select sons_of_sparta.exe (Windows) or the .AppImage (Linux / Steam Deck).
3. On Linux / Steam Deck, run natively (do NOT enable Proton compatibility).
4. Optional custom artwork can be assigned via right-click -> Manage in Steam.

Troubleshooting & Bug Reports
-----------------------------
- Update your GPU drivers if Vulkan initialization fails.
- Select your discrete GPU on the Display page on multi-GPU laptops.
- Keep "Allow overlay programs" off if third-party overlays cause instability.
- Report issues at https://github.com/saulob/god-of-war-sons-of-sparta-pc/issues
  with the relevant log from logs/.

Licenses & Source Code
----------------------
GPL-2.0-or-later (see LICENSE.txt, licenses/THIRD-PARTY-LICENSES.txt, and the full
component texts in licenses/components/).
Source code: https://github.com/saulob/god-of-war-sons-of-sparta-pc
