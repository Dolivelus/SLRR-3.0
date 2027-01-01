# Game scripts changed by SLRR 3.0

Files here go over the game folder (`SLRR\`) at the same paths. Each `.class` is
compiled from the `.java` beside it with the host's compiler, which matches the
engine's own byte for byte (`slrr_vm <root> --compile <file.java>`; see
docs/progress.md, "The script compiler").

| file | from | change |
|---|---|---|
| `sl/Scripts/game/GameLogic.class` | the install's own `sl/Scripts/game/src/GameLogic.java`, which compiles to the shipped class byte for byte when compiled against the full install | options saved at every change of scene (`changeActiveSection`), the career after entering the map selector, the car lot or the main menu (not the garage or the city: `save()` moves the player's car out of the scene); `saveOptions()` |
| `sl/Scripts/game/OptionsDialog.class` | the install's own `src/OptionsDialog.java` (byte for byte, as above) | options saved when the dialog closes; "frame limit" in the video options (`save/game/frame_limit`) |
| `sl/Scripts/game/Painter.class` | the shipped class, patched by `tools/patch_painter.py` (no source is compiled: the 7 nodes of `osd.hideGroup(copyGroup)` in `changeMode` are copied with `paintGroup` and the jumps over them moved) | leaving Copy part paint hides the paint buttons too (they stayed over the mechanic's) |
| `sl/Scripts/game/Trigger.class` | `sl/Scripts/game/src/Trigger.java`, decompiled from the shipped class (the same in SLRR and SLRRM) | an 8-argument oriented-box constructor `Trigger(GameRef, GameRef, Vector3, Ypr, float, float, float, String)`, as the Steam 2.3.1 scripts have it: add-on maps made for 2.3.1 (Laguna Seca) build their start and sector triggers with it, and without it the trigger was null and the map crashed on load |
| `sl/Scripts/game/Valocity.class` | `sources/sl/Scripts/game/src/Valocity.java` of open-SL (SLRR 2.2.1 MWM), which compiles to the shipped class byte for byte | street racers streamed around the player instead of all built on entering the city |

## Valocity: street racers

The shipped `Valocity.enter` rolls each of the 60 street racers (out with a
chance of 0.8, about 48) and builds a car for every one of them at once, parked
10 km under the map and handed to the traffic, which brings each into play near
the player (`car_add`) and takes it away (`car_rem`). Every car exists, and is
simulated, the whole time: 8 ms a frame and 35 MB (deterministic drive, the
player's save).

Now the roll is the same, but only `STREET_SLOTS` (6) racers have a car at a
time, each put into traffic at a crossing 150–400 m from the player. A racer
whose car has not been in play near the player for `STREET_IDLE` (30) seconds
is removed (`remTrafficCar`, destroyed) and another racer of the day comes in,
one a second at most. A racer being raced, or out of the traffic, is never
removed. The new car loads through the engine's background loader.

Measured (deterministic drive, the player's save, frame time of the engine code):

| | frame 3600 | memory | frame 4500 |
|---|---|---|---|
| shipped | 37 ms | 631 MB | crashed at ~3750 (`Chassis_camBindBones`, see progress.md) |
| no racers at all | 29 ms | 596 MB | |
| streamed (this) | 30.5 ms | 606 MB | 42 ms, 662 MB |
| streamed + `SLRR_CITY=1` | | | 17.5 ms, 470 MB |

`System.log` lines (`[street] in/out`) show in the host's log with
`SLRR_SCRIPT_LOG=1`; the release build of the original exe drops them.

## Saving: options and the career between scenes

The game wrote `save/game/options` only from the Config object's finalizer, when
it ended through EXIT GAME; closing the window, Alt+F4 or a crash lost every
change made since the game started. And the career was saved only before
Track Select and when leaving the career.

`GameLogic.saveOptions()` writes the options now: `Config.saveConfig` writes
only Config's statics, so it is called on a Config made with
`loadConfigEnabled` at 0 (its constructor would otherwise read the old file
back over them; it then sets the default volumes, which are put back first).
`changeActiveSection` calls it and `autoSaveQuiet()` (the career, when one is
in progress) after every scene is entered, and before the game exits;
`OptionsDialog.hide` calls it when the options close. A scripted drive with the
player's save gives the same final frame with and without; the options file
written is byte for byte the one read.

Compiling: these classes only come out identical when compiled against the
whole install (resource ids are the packs' indexes, classes resolve against
every pack). `tools/slrr_vm_compile` on the PC (a static Linux build of the
host's compiler, run in the device's Linux VM) does that.
