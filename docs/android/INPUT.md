# Android input

## Sources

| Source | Reaches the game as |
|---|---|
| Physical controller (Bluetooth or USB) | Player 1's PS4 pad, the same button layout as on the desktop |
| Second physical controller | Player 2's pad (local co-op in The Pit), as on the desktop |
| On-screen touch controller | Player 1's pad, beside any connected controller; **On** by default, **Off** hides it |
| Remote Pit guest | When Android hosts: the virtual second pad, as on the desktop host ([ONLINE.md](ONLINE.md)) |
| Keyboard | Text fields in the launcher only |

`android\native\runtime_pad_android.c` implements libScePad for Android and keeps the desktop rules of
`src\runtime_pad.c`: slot assignment, the remote pad on the second seat, the neutral pad while an overlay or the
guest's picture is shown, release of every button when a source disappears, rumble, and the controller kind used for
button prompts.

## Launcher

The launcher follows the phone in both orientations (`fullUser`) and is rebuilt without restarting the activity on
rotation, density and font size changes; the page and the settings stay. In portrait a bottom bar holds **Play**,
**Settings** (Display, Graphics, Gameplay, Controls), **Online** (Online, Leaderboards) and **More** (Cheats, Trophies,
Bug Report, About, Quit); a tab with several pages opens a sheet. In landscape the desktop sidebar returns. One layout
unit is one density-independent pixel and the text follows the system font size between 85 and 130 %; rows, buttons
and list entries are at least 48 dp high, pages scroll vertically and never sideways, and the window's safe area is
kept. Back, Escape, gamepad B and a tap outside close the open sheet or dialog before anything else; Back on the page
itself asks to quit as on the desktop. A controller moves between the sidebar and the page with the D-pad, enters the
page with A and leaves it with B.

## Touch controller

The layout, editing, opacity, size and show/hide icon are the ones of Dragon's Crown Pro PC (`TouchLayout`,
`TouchSettings`, `TouchControllerOverlay`). The mappings are the PS4 pad's:

| Control | PS4 input |
|---|---|
| Left/right stick | Left/right stick (L3/R3 as separate buttons) |
| D-pad, Cross, Circle, Square, Triangle | Same buttons |
| L1, R1, L2, R2 | Same buttons |
| Start | Options |
| The wide button left of Start | Touchpad (left half), the game's map/Back |

The round icon at the top centre opens the **Game menu**:

| Entry | Action |
|---|---|
| **Online menu** | Opens the online menu, as the desktop shortcut (F9 / L3 + R3) |
| **Cheats** | Opens the cheat menu, as F10 on the desktop; refused while Online Play is on, as on the desktop |
| **Touchpad right click** | Taps the right half of the touchpad |
| **On-screen Controller** | Off / On, also on the launcher's **Controls** page. The removed Auto (hidden while a controller was connected) reads as On and is saved as On once |
| Button pictures | Follow the launcher's **Controller prompts** (read again on resume and when the menu opens): Xbox shows A, B, X, Y, LB, RB, LT, RT, LS, RS, MENU and VIEW in their colours; Automatic and PlayStation keep the PlayStation shapes. Positions, sizes, hit areas and the buttons sent to the game do not change |
| **Show Settings Button** | Off / On (On by default), also on the launcher's **Controls** page. Off removes the round icon and its touch area; it does not depend on the on-screen controller, a physical controller or the screen's orientation |
| **Opacity**, **Size** | Appearance of the on-screen buttons |
| **Edit controller layout**, **Reset controller layout** | Move and resize the buttons |
| **Resume**, **Exit Game** | Close the menu, or end the game after any save in progress finishes |

A finger on the game picture that misses every control is a touchpad contact. While the on-screen controller is shown
a short tap there does not click the touchpad, so a finger that just misses a button (the gap between the face buttons,
for example) no longer opens the Map; the wide button left of Start does. With the controller Off, a short tap clicks
the touchpad as on the desktop touchscreen. The log's `Map input:` lines name the source of each Map press
([DIAGNOSTICS.md](DIAGNOSTICS.md)).

The system Back gesture or button opens the same menu. With **Show Settings Button** Off the whole screen is the
touchpad, Back is the way to the menu, and the launcher's **Controls** page turns the icon on again. A change in the game
menu applies at once; the launcher reads the file again whenever the game screen changed it.

The system bars stay hidden during the game (`GameActivity.immersive`, the platform's insets controller, no
permission): a swipe from the screen edge shows them for a moment. They are hidden again when the window gets focus, on
resume, when the surface or orientation changes, when a gamepad is added or removed, after any game dialog, and when a
bar is still visible 4 seconds after its insets arrive; that case and the navigation mode (gestures or buttons) are
written to the log (`game screen: ... system bars stayed visible`). The safe area and the display cutout mode are not
changed.

## Differences from the desktop

- **Skip Dialogue** takes one press per line of the button chosen in **Controls > Skip Dialogue button** (North,
  Triangle / Y, by default), on player 1's gamepad and on the on-screen controller. The launcher row is the desktop's: press it, then the new button; Back cancels. The choice is
  saved as `gamepad_skip_dialogue` in `sons_of_sparta.ini`, as on the desktop, and the game reads it at start
  (`runtime_pad_set_settings`). Every button the row can capture (face buttons, shoulders, stick clicks, Start, D-pad)
  exists on Android gamepads and on the on-screen controller. A saved name with no Android equivalent (Guide, a paddle) is reported in the log and North
  is used. Keyboard bindings for Skip Dialogue remain desktop-only. A press is ignored while a port menu is open. At the end
  of the game the log counts the presses by source (`Skip Dialogue: presses keyboard=... gamepad=... on-screen=...`).
- **Controller prompts**: the Android pad layer reports every connected controller as kind *other* (it does not
  identify the controller family), so **Automatic** keeps the game's own PlayStation prompts. Xbox prompts can be
  chosen in the launcher. Dragon's Crown Pro PC's Android port has no controller-family detection to reuse; adding one
  needs the vendor and product ids from Java and is left for a later release.
- The PS4 light bar has no Android equivalent and is ignored.
- Keyboard play (Keyboard Player) and mouse input are desktop-only.

## Conflicts checked

- The touch controller and a physical controller both drive player 1: the touch controller hides itself while a
  controller is connected unless set to **On**.
- While the Game menu, the cheat menu, the online menu or a launcher overlay is open, the game reads a neutral pad.
- The controller combination that opens the online menu (L3 + R3 by default) is kept from the game until both buttons are
  released, for each player's controller and for the on-screen controller, as on the desktop.
- In an online session the guest's controller is the host's second pad; the Android guest's local game reads a neutral
  pad while the host's picture is shown, as on the desktop.

These rules are implemented and statically checked (`android-native`; the button mapping in `launcher-tests`); none
has been tried on a device.
