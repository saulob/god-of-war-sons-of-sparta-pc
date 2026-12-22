# Cheats

Eight cheats and two item actions for CUSA57767 1.00 and 1.01. Every cheat is Off by default, including after an upgrade of
the port: a missing key in the settings file means Off.

**Reveal Full Map** is a **Gameplay** option read at startup. Its visual changes are independent of the Cheats menu and
the cheat session flag. Dimmed campsite and temple previews are excluded from fast travel. See
[Reveal Full Map in the README](../README.md#reveal-full-map).

**Skip Dialogue** is a quality-of-life setting on the launcher's **Gameplay** page. It defaults to **Off** and
includes temporary 10× fast-forward for supported cinematic timelines. Its keyboard key and controller button are set
under **Controls > Port hotkeys** (**G** and **Y / Triangle** by default). See
[Skip Dialogue in the README](../README.md#skip-dialogue). Y/Triangle can also perform the game's own action of that
button during a dialogue; the port does not block that native input, so the same press may do both.

| Group | Row | Values | Saved key |
| --- | --- | --- | --- |
| PLAYER | God Mode | Off / On | `cheat_god_mode` |
| PLAYER | Infinite Spartan Spirit | Off / On | `cheat_infinite_spirit` |
| PLAYER | Infinite Magic | Off / On | `cheat_infinite_magic` |
| COMBAT | Super Armor | Off / On | `cheat_super_armor` |
| COMBAT | Damage Multiplier | Off, 2x, 4x, 6x, 10x | `cheat_damage_multiplier` (1, 2, 4, 6, 10) |
| MOVEMENT | Movement Speed | Off, 2x | `cheat_movement_speed` (1, 2) |
| MOVEMENT | Jump Height | Off, 2x, 4x, 6x | `cheat_jump_height` (1, 2, 4, 6) |
| MOVEMENT | Pass Through Gates | Off / On | `cheat_pass_through_gates` |
| ITEMS | Add 1000 Blood Orbs | Cheats menu action | none |
| ITEMS | Add 10 Upgrade Materials | Cheats menu action | none |

## Saved values and the session

The launcher's **Cheats** page (after Gameplay in the sidebar) stores the keys above in `user\sons_of_sparta.ini` like any
other setting; Reset puts them back to Off. They are the defaults of the next game. The item actions need the game running
and a player, so they are only in the Cheats menu; the page says so and stores nothing for them.

**F10** (or the key saved as **Cheats menu** under **Controls > Port hotkeys**) opens and closes the Cheats menu over the game,
in the top right corner, or just below the frame counter when that counter is shown there; the gap is half the menu's
margin, so both follow the font size, scale and resolution. Up/Down or W/S, the D-pad or the left stick move, Enter,
Space, A/Cross or a click change a row (a toggle flips, a multiplier moves to its next value, an action runs once), the
Cheats menu key, Escape or B/Circle close it. Keyboard, mouse and controller share one selection,
and a step scrolls the selected row into view. Controller buttons come from SDL gamepad events of every connected pad
(`sos::cheats::PadState`, `sos::menu::PadNav`): a press acts once however long it is held, a button already held when the
menu opens is ignored until released, and holding up or down repeats after 0.4 s every 0.12 s. A controller unplugged
during the release wait no longer counts as held. The window mode key still switches the window mode. While the menu is
open, and until every key and button pressed in it is released (one second at most), the game reads neutral input; buttons
still held after that stay hidden from the game until released (`runtime_pad.c`), so neither the Cheats menu key nor the
closing press reaches the game. The menu does not open over the start-up loading screen.

A change in the Cheats menu is a session override: the effective value is the override when there is one, else the saved
value (`sos::cheats::Session`). Changing a row back to its saved value drops the override. Nothing in the menu writes the
settings file, and the next game starts with no overrides.

The run log has one line when the session starts, `Cheats: off` or `Cheats: active God Mode, Damage Multiplier 2x`, one line
per menu change (`Cheats: Jump Height 4x (this session)`), and `Cheats: used this session` the first time a cheat really
turns On or an item is added. That flag (`runtime_cheats_used`) never goes back to false in the process. After each On,
`Cheats: God Mode hook executed` marks the first run of the cheat's game hook and `Cheats: God Mode effect applied` the
first run that changed the game; turning it Off logs the totals (`hook ran 812 times while On, effect applied 9 times`,
or `hook never ran while On`). The start line names the guest CPU
(`Cheats: hooks 9 of 9 ready for CUSA57767-1.00 (guest CPU native x86-64)`). Trophies are not
blocked; cheat use keeps Pit runs and new trophy unlocks off the Leaderboards and marks the progression that benefited
(docs/ONLINE.md, Save integrity).

## Architecture

| Part | File |
| --- | --- |
| The list, keys, labels, choices, saved-value parser, session layer and the rules each hook applies | `src/sos_cheats.h` |
| Gate/barrier name families and crossing geometry (pure rules) | `src/sos_gate_pass.h` |
| The Cheats menu model (rows, headings, selection) | `src/sos_cheat_menu.h` |
| One-instruction detours: verification, stubs, atomic install and restore | `src/sos_cheat_patch.c`, `.h` |
| The site tables of both builds, generated | `src/sos_cheat_sites.h` by `scripts/cheat_sites.py generate` |
| Runtime state, handlers and item actions | `src/runtime_cheats.cpp`, `.h` |
| Cheats menu | `gpu/shim/dcp_overlay_generic.cpp` |
| Launcher page and saved settings | `launcher/launcher.cpp`, `launcher/settings.cpp` |

The loader verifies every site and game function and builds the stubs before the image is made executable
(`runtime_cheats_install`), then applies the saved values just before the game's code runs (`runtime_cheats_start`).

## Patches

A cheat changes the game's code only while it is On. Each site is one game instruction (5 to 8 bytes) inside one aligned
16-byte block, so no thread can be executing in the middle of the bytes being replaced. Turning a cheat On replaces it with `jmp rel32` to its stub; Off writes the original bytes back. Each write is
a single locked `cmpxchg16b` of that block that also checks the block still holds the bytes of the other state, so another
thread executing the code sees either the original instruction or the jump, never a mix, and bytes that are neither ours nor
the game's are never overwritten. A thread inside a stub always returns to the instruction after the site, which is the
same in both states.

The stub skips the 128-byte red zone, saves the flags, every general register and ymm0 to ymm15, calls the handler with a
pointer to them, restores them (with the handler's changes), runs the original instruction (rip-relative operands and
`call rel32` are relocated) and jumps back. A handler can also skip the original instruction when it did that work itself.

A cheat's sites go in and out together; a site that cannot be written rolls the earlier ones back. A cheat whose restore
fails is reported **Failed**, never Off, and has no effect (its handlers check the cheat's state first); pressing it again
retries the restore. A site, method or function that does not match the analysed bytes makes that cheat **Unavailable** and
nothing is written for it.

### Identification

`scripts/cheat_sites.py` finds every site independently in each build, from the build's own boot image and IL2CPP metadata:
the method by type, name and full signature, the instruction by a byte pattern that must match exactly once in the method,
a linear sweep that proves it is one whole instruction no branch lands inside, the call targets it relies on, the 16-byte
alignment, and no relocation in the method. It also reads every field offset the handlers use back from the metadata
(`Vitals.maxHp` 0x38, `currentHp` 0x40, `currentGreyHp` 0x44, `SpartanSpirit` 0x20/0x24, `ManaState` 0x28/0x2c,
`HitEventData` 0x10/0x20/0x28/0x30, `DamageConfig.damage` 0x10 and `unmodifiableDamage` 0x35, `MoveStateAerialBase.context`
0x58, `PlayerWallet.walletCount` 0x20, `UnityEngine.Object.m_CachedPtr` 0x10) and refuses a build where one differs,
finds `il2cpp_string_new` by its export NID, and requires every item id in the asset files the build loads (1.01 keeps the
base's `resources.assets` and `sharedassets*`). The header holds, per build, each site's offset, original bytes and the
FNV-1a fingerprint of its whole method, and each called function's range and fingerprint; the image size must match too.
Nothing from the PS5 port's offsets was reused: the PS4 builds have a different code layout and different fields
(`PlayerMovement.fallingCollider` is 0x178 here, 0x168 on PS5).

| Site | Method | 1.00 | 1.01 | Instruction | Handler |
| --- | --- | --- | --- | --- | --- |
| God Mode HP | `Vitals::OffsetHp(float)` | `0x477f226` | `0x47836c6` | `vaddss xmm2, xmm0, [rbx+0x40]` (where every path adds the change) | player: HP = max, grey 0, a negative change 0 |
| God Mode grey | `Vitals::OffsetGreyHp(float)` | `0x477f8d7` | `0x4783d77` | `vaddss xmm0, xmm0, [rbx+0x44]` | player: HP = max, grey 0, a positive grey change 0 |
| Spirit | `SpartanSpirit::OffsetSpartanSpirit(float, bool)` | `0x4773e15` | `0x47782b5` | `vaddss xmm0, xmm1, [rbx+0x20]` | player: current = max, a loss 0 |
| Magic | `ManaState::OffsetMana(float, bool)` | `0x476327a` | `0x476771a` | `vmovss [rbx+0x28], xmm0` | keep current player mana on a loss |
| Magic | `EventModule_AffectMana::AffectMana` | `0x47fc290` | `0x48025c0` | `vmovss [r15+0x28], xmm0` | keep current player mana on a loss |
| Magic | `TickModule_OffsetManaPerSec::Tick` | `0x4a66bc4` | `0x4a6d3f4` | `vaddss xmm0, xmm0, [rbx+0x28]` | cancel negative player mana deltas |
| Damage | `EventModule_Damage::ApplyModule` | `0x4805e1a` | `0x480c14a` | `vmovss xmm0, [r13+0x10]` on the private cloned `DamageConfig` | scales the cloned config's damage before `TakeDamage`; no shared config mutation, no host frame during damage/death |
| Movement | `PlayerMovement::TickPseudoPhysics` | `0x490aca6` | `0x49114d6` | `call GetSlopeAlignedVersionOfMovementDelta` with `deltaFromMovementInputsThisFrame` | the player's input delta times 2 |
| Jump | `MoveStateJump.<DelayStartJumping>d__27::MoveNext` | `0x48feea3` | `0x49056d3` | the instruction after `call GetJumpAngleAsForwardDirectionVector` (no branch reaches it) | the player's upward direction times sqrt(factor) |
| Gate movement | `PlayerMovement::TickPseudoPhysics` | `0x490b0cb` | `0x49118fb` | `call CharacterMovement::MovePosition(delta)` | ticks the crossing, then calls MovePosition itself |
| Gate blocked | `BooleanEvaluator_CollisionBlockedAhead::EvaluateFilter` | `0x4fa2c18` | `0x4faad78` | the first `call RaycastHit2D.get_collider` | a compatible gate reads as no collider for the moving player |
| Gate lifecycle | `CharacterMovement::SetPhysicsLockState` | `0x48ea560` | `0x48f0d90` | `cmpq $0, 0x118(%rbx)` (one instruction; movement, lock and flag are in rbx/r14/r15d) | forgets gate IDs on `WorldTransitioning` |
| Item actions | `PlayerController::Update` (empty) | `0x40c5610` | `0x40c9ab0` | `ret` and its padding | runs a queued action on player 1's controller |
| Super Armor react | `HitReactor::OnHitReceived` | `0x475b014` | `0x475f4b4` | `cmp qword ptr [rbx+0x28], 0` | player: sets `HitEventData.hitAffectedBySuperArmor` (`+0x43`) to 1 |
| Super Armor impulse | `Hittable::ExecuteHitEvent` | `0x475ea57` | `0x4762ef7` | `vmulps xmm0, xmm0, [rbp-0xa0]` | player: zeros hit-impulse vector before `ApplyForce` |
| Super Armor trigger KB | `EventModule_ApplyKnockbackFromTrigger::ApplyKnockback` | `0x4801616` | `0x4807946` | `call [rax+0x238]` (`ApplyForce`) | player: skips trigger knockback impulse |
| Super Armor last impulse | `EventModule_ApplyImpulseFromLastReceivedHit::ApplyModule` | `0x4800c92` | `0x4806fc2` | `call ApplyForceToTarget` | player: skips last-hit impulse |

`HitBasedVitals::OffsetHp` ends in a jump to `Vitals::OffsetHp`, so the one site covers both.

## The cheats

**God Mode**: the green bar is current HP minus grey health. While the player's `Vitals` changes HP, the hook sets HP to its
maximum and grey health to 0, and a negative change becomes 0; healing and the game's other events still run, and the game
clamps HP to its maximum after. A grey-health increase becomes 0. Only a `Vitals` whose GameObject the game's own
`Utilities.PawnUtils.IsPlayer` reports as a player is changed; enemies take their damage.

**Infinite Spartan Spirit**: at `OffsetSpartanSpirit`'s add, the player's meter is set to its maximum and a loss becomes 0;
a gain still goes through (and the game clamps it).

**Infinite Magic**: protects the current balance from spending through the standalone and inlined mana updates. The
event checks its target GameObject, and the tick checks the target from which the game looked up the mana component in
its children. Restoration, the native cast eligibility check, and mana notifications still run.

**Super Armor**: independent of God Mode. Damage and lethal death run first in `Hittable.ExecuteHitEvent` through `damageModule.ApplyModule` and `Vitals.OffsetHp` / `MarkAsDead`, so the player still loses HP and can die when God Mode is Off. While Super Armor is On, four hooks suppress hit reactions and knockback impulses for objects reported as players by `Utilities.PawnUtils.IsPlayer`: `HitReactor.OnHitReceived` sets the game's native `HitEventData.hitAffectedBySuperArmor` flag (`+0x43`) so `HitReactionElement.CheckIfConditionsAreMet` skips normal hit stun, stagger, knockdown and attack-interrupting reactions while preserving any special reaction explicitly marked `allowedInSuperArmor`, and the three hit-impulse hooks zero or skip knockback impulses without touching gravity, jumps, dodges, attacks or enemy knockback. Works with God Mode On or Off and applies to any player pawn recognized by `PawnUtils.IsPlayer` (including local co-op, though live co-op gameplay requires manual verification).

**Damage Multiplier**: supports Off, 2x, 4x, 6x and 10x (older configs with `100` fall back to Off). Only a hit whose instigator GameObject is a player (`PawnUtils.IsPlayer`) and whose target is a live non-player, with a positive finite damage the game lets modifiers change (`unmodifiableDamage` false) and a finite product (no float overflow or NaN), is multiplied. The hook runs inside `EventModule_Damage.ApplyModule` on the freshly cloned private `DamageConfig` right before `TakeDamage` runs, so no shared config is mutated and no host frame sits on the stack during death callbacks or IL2CPP exception unwinding. All native damage preprocessors, invulnerabilities, `preventLethalHits` locks and boss phase rules remain intact; damage the player takes, environment damage and self damage are unchanged. Note: high multipliers such as 10x can still defeat non-protected enemies faster than normal; live gameplay verification is required for specific encounters.

**Movement Speed**: the hook wraps the slope alignment of the frame's input movement delta in
`PlayerMovement.TickPseudoPhysics`; gravity, knockback, scripted movement and root motion are added to the position after
it, so they are unchanged.

**Jump Height**: a jump's height grows with the square of its upward speed, so the jump direction returned by
`GetJumpAngleAsForwardDirectionVector` (whose product with the jump magnitude is the jump's impulse) has its upward
component scaled by the square root of the factor: 2x, 4x and 6x are about twice, four and six times as high. The PS4 jump
coroutine is the same as the PS5 one here (the same call, the same `forwardAdjustmentFactor` 0x9c and `context` 0x58 fields),
so the same rule applies. Downward impulses and other characters are unchanged; scripted launches do not go through the
coroutine.

**Pass Through Gates** is not a global NoClip. While it is On, the game's own `CollisionBlockedAhead` evaluation reads a
gate the player is pushing into as clear, and the player's two colliders (main and falling) ignore only the colliders of
that one named gate family; the normal movement code then walks the player through it. The gate's logical state is never
changed: it is not opened, its events do not run, no quest, key, puzzle, flag or save is touched, and the area is not marked
as discovered. Floors, walls, ceilings, platforms, ladders, terrain, enemies and every object that is not in a supported
family keep their collisions.

The PS4 gate prefab puts the visual gate under `Gate(Animated)` and the closed blocker's `BoxCollider2D` on
`GateBlocker_SP1`, a direct child of `Gate_SP1` (layer 0, no `Rigidbody2D`, next to the open variant
`GateBlocker_SP1_Open`). The scene object `AgogeGate` is the Agoge visual root, not the blocking collider.

The PS4 `LazyPlayerPhysicsContactMap` stores cached coverage floats, not a `PlayerPhysicsContactMap`; the port does not
read its edges. A crossing starts only from the collider the game's own `CollisionBlockedAhead` evaluated, which is the
same gate the player is pushing into. An empty or absent contact map is therefore harmless and never dereferenced.

Eligible names are decided by whole words on the collider's object and its ancestors, in the same order as the PS5 port:
`Gate`/`Gates`, then `Barrier`/`Barriers`, then `Block`/`Blocks`/`Blocking`/`*blocker`, then `Collider`/`Colliders` only on a
parent named nothing else. A collider word is not enough under a container such as `Sparta_colliders`; walls, ceilings,
floors, ramps, ground, hazards, volumes, anything with `dropthrough` or `collision` in the name, non-default layers, and
kinematic blocks/colliders (moving platforms) are refused. All solid, enabled colliders of the chosen root and its direct
children are part of the crossing, up to eight.

Each player-collider/member pair is recorded before it changes, so a pair the game already ignored stays ignored and a pair
that was solid is made solid again. The restore happens when the player's horizontal span is clearly past the gate, when
the player walks away from it, or when the tick gap, teleport, destroyed collider or `WorldTransitioning` physics lock says
the crossing is over. Objects are kept as instance IDs and resolved again through `RaycastHit2D.get_collider` at each use, so
a destroyed collider or a scene change never dereferences stale pointers; `WorldTransitioning` also clears the name
decisions, because instance IDs may name other objects in the next scene.

Turning the cheat Off during a crossing stops new crossings immediately but keeps the current one alive: the collisions are
released only when the player is no longer inside the gate, and the cheats row and the launcher state show **Pending** until
that happens. Turning it back On during that time resumes the crossing. A restore that fails is shown as **Failed**, never
Off. The restart, load, fast travel, teleport, death, respawn and main-menu paths either reach the physics-lock observer
(world transition), the stale-tick guard or the invalid-collider guard.

In co-op the same rule applies to every GameObject that the game's own `Utilities.PawnUtils.IsPlayer` reports as a player:
the primary player is followed, and a second player's crossing is independent (a different movement component waits for the
first crossing to go stale or end, as in the PS5 port). Enemies, NPCs and AI-controlled objects are never eligible.
Gameplay validation of both co-op players in every mode was not possible headlessly: Campaign, Erebus, Hermes and The Pit
use the same component and the same evaluator, but the co-op cases need a manual session.

Crossing gates out of the order the game expects can let the player reach areas before their normal progression. The cheat
does not modify progression flags, saves, trophies or discovered areas, but the game may react to the player entering such
an area; no guarantee is made that every skipped path behaves like the intended one. A closed gate whose object is not named
with one of the families above, or whose collider is a trigger, a kinematic body, on another layer, or part of a
`dropthrough`/`collision` hierarchy, is not supported.

**Add 1000 Blood Orbs** and **Add 10 Upgrade Materials**: a press queues the action and hooks the empty
`PlayerController.Update`; the game thread runs it on player 1's controller (`get_PlayerIndex` 0), then the hook is removed.
It finds the player's pawn and wallet (`Controller.GetPawnObject`, `PlayerRuntimeDataUtils.TryGetWallet(GameObject)`),
resolves every item by id (`PlayerInventory.GetItemDefinitionByItemId`) and checks every count before adding anything, then
adds through `PlayerWallet.AddToWallet`: +1000 of `loot_orb_red` (announced as a pickup) or +10 of each of
`loot_common_shield`, `loot_rare_shield`, `loot_epic_shield`, `loot_common_spear`, `loot_rare_spear`, `loot_epic_spear_grip`,
`loot_epic_spear_tail`, `loot_epic_spear_tip` and `loot_epic_spear_tip_status` (no notice). The `loot_boss_*` trophies are
never added. Totals are never written. The row shows `+1000` or `+10`, `Busy` while an action waits, and `Unavailable` when
no player took it within a second or an item or the wallet was missing; nothing is added then. The window thread never
calls a game function.

## Issue #7: not implemented

**Blood Orb Multiplier**: the wallet's one mutator, `PlayerWallet.OffsetWallet`, is called by 15 paths, among them the save
load (`AddWalletItemFromSerializedInstance`), entitlements, vendors, crafting and rewards, so a hook there would multiply
loaded saves. Orbs collected in the world take their own path, `OrbBehaviour.OnAttractEnd`, which switches on the orb type
and tail-calls `EventModule_WalletTransaction.AddAmountToGameObjectsWallet(owner, item, DynamicInt amount, ...)`. That call
is separate from load, spending and the HUD, but the amount is a `DynamicInt` whose layout was not proved, and Blood Orbs
also arrive through `OrbReward`, `WalletReward` and The Pit without it. Not implemented.

**Infinite Items**: Sons of Sparta has no consumable items with a count. The usable item is the healing tool, a meter
(`HealingToolState`, current at 0x30, max at 0x34). Its decrement path `OffsetCurrentAmount(float)` has one direct caller,
`EventModule_Heal.HealTarget`, which also serves healing orbs, and `EventModule_OffsetHealingTool` changes the meter on a path
that was not traced. Without a proved use-only decrement in both builds, nothing was implemented.

## Tests

`tools\test.ps1 -Filter cheats` runs `tools\test_cheats.ps1`: the model and rules, the menu model, the detour engine, and the
real handlers executed through real stubs on synthetic code that holds each site's own instruction bytes (God Mode on the
player and on an enemy, grey health, spirit, magic, every damage factor with enemy, environment, self, zero, NaN and
infinity hits and the restored config, movement, jump factors, the item actions with player 2, a missing player, a missing
item, a full count, Busy and a timeout), every register, the flags and the red zone kept across a hook, Failed restores,
refusals (changed byte, changed method, wrong RVA, other build, unknown build) with nothing written, and the settings file
untouched by the Cheats menu. Pass Through Gates is exercised through its three real stubs: a compatible gate moves the player
(synthetic name families, collider traversal and instance IDs), a kinematic block and a wall are refused, multiple gate
colliders and the original ignore state are recorded and restored, Off during a crossing stays pending while the player is
inside, past the gate restores, a destroyed part and a `WorldTransitioning` lock end the crossing, and Movement Speed and
Jump Height stay independent. On each real boot image every site and function verifies, a changed byte, a wrong RVA and the
other build's table are refused, and with every cheat On only the site bytes differ while every cheat Off is the image
byte for byte. `scripts/cheat_sites.py check` compares the header with both boot images; it and the test report `NO DATA`
for a build without a local image instead of failing. The menu tests place it below the frame counter at several scales,
drive every row with the D-pad, the left stick and A/Cross through the runtime (each press acts once, a held direction
repeats at the set rate), close it with B/Circle and check the release gate, also with a controller unplugged. 45 mutated
copies must fail. The build parity gate registers the tables.

## Not covered

What the game does around the hooks was read statically, not observed: whether every damage to the player goes through
`OffsetHp` (scripted kills, instant-death pits and resets may set HP directly), whether the movement states use the input
delta for everything the player steers (ledge, wall and aerial states), the feel of 6x jumps against ceilings and level
geometry, whether materials should include other `loot_*` items the PS4 vendors use, and whether the red-zone or CPU
compatibility passes leave every site in place on every host (if not, the log names the cheat as Unavailable). Pass Through
Gates was validated on synthetic Unity objects, not in a live scene: which real gates near the start of the campaign expose
one of the supported names, how a gate's colliders and its animation behave while the player is inside, whether The Pit's
local co-op lets both players cross at once, and how the game reacts to reaching an area out of order need the manual test.
These are what the real game test should watch.
