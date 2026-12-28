# Mods

A mod is a folder in `mods` next to the game, with a `mod.json` and a library (DLL). The launcher's **Mods** page lists them, each Off by default, with its options. Windows only for now.

A mod's library is ordinary code with every right the game has. Only turn on mods you trust.

## What the port does for the player

- With no mod on, nothing is loaded and the game's code is the same as without this feature.
- Any number of mods can be on together. Each looks at the code it changes and stays off when another mod has already changed it.
- While a mod with `"gameplay": true` is on, Online Play is off and it counts as a cheat in effect: the saves that are written are marked, so nothing of it is published or ranked. Other mods leave Online Play as the player set it.
- Mods with `"own_saves": true` keep saves, trophies and records in `user\mods\<id>`, and the normal ones are not touched. With several of them on, that combination has its own folder, `user\mods\<id>+<id>`. All other mods use the saves in play. The player's launcher settings and shader caches stay shared.
- A mod that cannot be used stays off, the game starts normally, and the reason is in the log and on the screen.
- The updater never touches the `mods` folder. The `Mods:` lines of the log go with a Bug Report.

## mod.json

```json
{
  "api": 1,
  "id": "example",
  "name": "Example",
  "version": "1.0.0",
  "author": "Somebody",
  "description": "Says hello.",
  "library": "example.dll",
  "builds": ["CUSA57767-1.00", "CUSA57767-1.01"],
  "stub_bytes": 0,
  "gameplay": false,
  "options": [
    {"key": "greeting", "type": "text", "label": "Greeting", "help": "What it says.", "default": "hello"}
  ]
}
```

| Field | Meaning |
| --- | --- |
| `api` | `SOS_MOD_API_VERSION` of the `src/sos_mod_api.h` it was built with |
| `id` | the folder's name: lower-case letters, digits, `-` and `_` |
| `library` | a file inside the mod's folder |
| `builds` | the game builds it supports |
| `stub_bytes` | the room for its hooks beside the game image, at most 1 MiB |
| `gameplay` | whether it changes how the game plays; `true` when left out. Say `false` only for a mod that gives no advantage, such as one for looks or sound: it plays online |
| `own_saves` | whether it needs saves of its own, for example because it changes the world or how a new game starts; the same as `gameplay` when left out |
| `options` | rows of the Mods page: `type` is `toggle` (`0` or `1`), `number` (with `min` and `max`), `choice` (with `choices`, each a `value` and a `label`), `text` or `password` |

Choices are saved in `user\mods.json`, passwords included, as plain text.

## The library

It exports one C function, `sos_mod_start`, described in [`src/sos_mod_api.h`](../src/sos_mod_api.h). [`tests/example_mod.c`](../tests/example_mod.c) is a complete mod:

```
clang -shared -static -I src tests/example_mod.c -o mods/example/example.dll
```

- It is called once, before any of the game's code runs. The image is writable only then, so all hooks go in at that moment.
- It runs after the port's own features have placed their hooks. Compare the code with what you expect before you change it, change everything or nothing, and return 0 when it does not match.
- The game calls functions the System V way. A hook's handler needs `__attribute__((sysv_abi))`, and so does every pointer to a game function. The stub must be in `host->stubs`, which a rel32 jump reaches; it can jump to the library through a 64-bit address. `src/sos_cheat_patch.h` has the detours the port itself uses.
- Call game functions only from the game's own thread, and do not wait in a hook: no files, network or locks.
- Do not let a C++ exception leave the library.

## For testing

`SOS_MODS=id,id` turns exactly these mods on for one run, whatever the launcher saved, and `SOS_MODS=none` turns all off. `SOS_MOD_SAVES=user` keeps the saves of such mods in the user folder, for a run that already has its own (`--user`). `tools\test_mods.ps1` checks the loader without the game.
