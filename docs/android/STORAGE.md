# Android storage and game installation

## What the player provides

The player's own copy of God of War: Sons of Sparta for PS4, title `CUSA57767`, version **1.00** or **1.01**, in one
of these forms, picked with the system file picker (no storage permission, no root):

- a PKG file;
- an extracted game folder;
- a build's `prepared` folder from a desktop installation of this port.

The APK contains no game data, executables or saves. The package validator (`tools\_android_package.ps1`,
`Get-GameDataEntries`) fails a build whose APK holds a file that looks like game data.

## Installation

`GameImporter` runs the desktop installer (`android\native\install_session.cpp`, which calls the same preparation code
as the desktop launcher) in the `:native` process:

1. A PKG is read through its file descriptor with `pread` (`Package::OpenDescriptor`, `InstallPackageDescriptor`) and
   never copied or reopened by path: the picker grants the descriptor, not the file's path, so reopening
   `/proc/self/fd/N` fails with `EACCES` (`Permission denied`) on a device. A folder is first copied into the app's storage,
   installed from there with hard links, and the copy removed. The copy and the installation are on the chosen volume. The source is only read.
2. Before writing, the free space is compared with what the installation needs; the session log and the progress
   screen show both.
3. The result is validated with the desktop readiness check (`launcher\game_files.cpp`): the build must be
   `CUSA57767` 1.00 or 1.01 by its `param.sfo` identity, and the report names the executable's SHA-256. A damaged or
   partial installation is reported as invalid, another build as unsupported.
4. Cancel stops the copy at its next buffer and the installer at its next block; the previous installation stays
   unchanged, the staging folders are removed and anything that could not be removed is listed in the log.

The development screen also has **Loader Check**, which runs the loader's import check (`--check-imports --cpu-only`)
on the installed build without starting the game.

Both versions can be installed side by side, in one location; the launcher's version selection chooses the one that starts, as on the
desktop.

## Game Storage: where the game is installed

The game files (the installed builds and their boot images) can be kept on internal storage, a microSD card or a USB
drive. Saves, settings, trophies, leaderboards, online identity, GPU drivers, caches, logs and the records of installs
and moves always stay on internal storage. Only the app's own folder on each volume is used, so no storage permission is
needed, and uninstalling the app removes the files. A volume is recognised by its file-system UUID. On a removable
volume the game lives in `Android/data/<app>/files/game-<id>/`, with `prepared/`, `image/` and an identity file.

**Existing installations.** A game already installed in `files/game/` is used where it is: nothing is moved, converted or
imported again. It gets a location record the first time the launcher opens.

**Installing.** After a PKG or folder is chosen the launcher reads its metadata only and shows **Install Game**: the
build, a card per location with free and total space, the space required and what remains. A location without room,
read-only, or on FAT32 when a game file is 4 GB or larger, cannot be chosen and says why. A PKG is never copied; a folder
is copied onto the chosen volume, installed from there and the copy removed. Versions 1.00 and 1.01 are kept together in
one location, so updates and reinstalls go there.

**When a location becomes active.** Choosing a location records only the install target. It becomes active after the
game installed there passes the readiness check. A cancelled or failed install, a killed process or a removed card before
that point leave the previous installation active and untouched.

**Move Game Installation** moves every installed version without the original package. Files are copied into a staging
folder on the destination, hashed (SHA-256) as read and again after writing, and the readiness check runs on the copy.
Only then is the new location recorded, and only then is the old copy removed. A cancel, I/O error, full or removed card
before that point removes the partial copy and leaves the game where it was.

**Interruptions.** Each step of a move is recorded. When the launcher opens again, an unfinished copy is removed, a
verified copy is checked again and activated, and an activated move finishes its cleanup. An install ended after its
files were complete is activated, otherwise rolled back; an interrupted swap of the old and new build is finished or
undone. Nothing is deleted on a volume that is absent or whose identity is not proven, and a folder is removed only with
the identity file of that installation.

**Storage removed.** The Play page shows **Game storage unavailable** with **Retry** and **Change Location**; Play and
installs are disabled, and nothing is installed elsewhere by itself. The same card returning restores Play. **Change
Location** reinstalls from the package or folder; the installation on the missing card stays listed as an **Old game
copy** and is removed only on request. A card removed while the game runs stops the game. Saves are unaffected.

**Default Installation Location** only decides which card is selected first; it never moves a game.

Records, in `files/game/`: `game-storage.ini` (active location), `game-storage-default.ini`, `game-storage-install.ini`,
`game-storage-move.ini` and `game-storage-retired.ini`. Logs name volumes as `<internal-storage>` or
`<sd-card abcd...>`, never by path or full UUID.

Game Storage has not been validated on a device: behaviour on real cards, USB drives and file systems is untested.

## Layout on the device

The app's private storage is `/data/data/io.github.sonsofspartapc/files/`. The game files are there unless Game Storage put them on another volume:

| Path | Contents |
|---|---|
| `game/prepared/<build>`, `game/image/<build>` | The installed builds, as on the desktop |
| `game/user` | Saves, `sons_of_sparta.ini`, trophies, online identity, GPU runtime record |
| `logs/sos_android_NNN.log` | Numbered session logs |
| driver folders | Extracted bundled drivers and imported drivers |

The save format, the settings file and the integrity and leaderboard records are the desktop ones, unchanged. The app
has no save export or import, and its private storage cannot be read without root, so saves stay on the device.

Uninstalling the app deletes everything above, including saves. The development package (`.dev`) has its own separate
storage.

## Logs and bug reports

The launcher's **Bug Report** page sends the session log as on the desktop (game files are never attached). For the
development package, `tools\android-logs.ps1` collects logs over ADB (see [BUILD.md](BUILD.md#install-and-logs)).
