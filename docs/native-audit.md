# The native audit: what is declared, what is registered, what actually works

## The count (`--natives`, from the running VM)

```
declared by the scripts : 358 native methods across 1,685 loaded classes
registered in the host  : 370 (the 358 + 12 SLRR 3.0 additions)
declared, unregistered  : 0
```

Registration was never the gap. The gap was natives that are registered but
**do nothing** - return a constant, bump a counter, ignore their arguments.
`--natives` now records where every native was registered
(`VM::nativeOrigin`, file:line through `__builtin_FILE/LINE`), and
`SLRR_NATIVES_LIST=<file>` writes every declared native with its origin, so a
script can read each body and flag the ones that ignore their inputs. That
audit found 39 placeholders among the 358 (plus a few the body heuristic
missed: `plotRoute` counted calls, `getPos` answered 0,0,0, `install_OK`
answered an empty array, `hasCrime` 0).

## Done in this pass

| Native | Was | Now |
|---|---|---|
| `DynoData.calcDyno` | a labelled host curve | **the exe's own engine simulation** (below) |
| `Input.checkHotkeys` | nothing fired | every hotkey of the focused Osd and every global one: press/release edges, the event filter, `Hotkey.state`, `handler.handleEvent(Hotkey)`. Virtual axes through the control set's bindings, with the engine's own keys (Esc, Enter, arrows, SysRq) when nothing is bound. Esc now backs out of RaceSetup etc. |
| `Input.flushHotkeys` | deleted every hotkey | debounces (whatever is held counts as handled) |
| `Input.lastKey` | `while(lastKey());` never ended | capped per frame |
| `MouseCursor.getPos` | 0,0,0 | the cursor in Osd space (sliders, map scrolling) |
| `MouseCursor.getPickedPos` | null | the picked part point, or where the cursor's ray meets the plane of a click object; RaceSetup's map click (`navigator click-object`) now picks the finish |
| `RenderRef.plotRoute` | a counter | the last routed route as a line under its parent, scaled (1:100 on the map); scene lines are drawn as ribbons |
| `Viewport.unproject` | null | world point -> Osd coordinates through that viewport's camera |
| `Part.install_OK` | empty array | real slot mating from the part cfg's `attach` lines (host found under the car, its slot free), out-part set to the host |
| `Chassis.getWheelDamage` | "" | what `setWheelDamage` stored |
| `Vehicle.getHorn` | 0 | the horn key (AXIS_HORN or H), latched until City answers `sethorn 0` - honking challenges street racers. The horn sounds. |
| `Vehicle.hasCrime` | 0 (every speed an offence) | the police limit where the car is: 50 km/h on a street lane, none off the network |
| `System.exit` | printed | closes the game |
| `System.simTime` | wall clock | the game's own clock (scheduler time) |
| `GfxEngine.numDisplayModes/currDisplayMode/displayModeName` | 1 fixed mode | the options screen's 22 modes plus the running one |
| `RenderRef.setFlare` | ignored | stored; the city renderer draws the sun's glow and lens ghosts from it, by day, when the sun is unoccluded |
| `Thread.stop` on itself | flagged only | ends the task (fixed the end-of-race freeze) |

## calcDyno: the engine model, lifted

The model is a class in the exe (0x004B6600..0x004B7AD9, 1,201 instructions)
behind the native at 0x0046AA20: a crank-angle simulation of one cylinder
(valve lift curves from `in_min/in_max/out_min/out_max` and the four valve
times, spark advance between `time_spark_RPM0/1`, burn time, gas at 293.15 K
and 101,325 Pa, a turbo map, mixture heat), stepped about 231 times per cycle
and iterated per rpm until the cycle output settles (|1 - prev/new| < 0.05,
at most 10 cycles, relaxed 0.4/0.6). Table entry i is rpm i*step,
step = maxRPM / steps.

`tools/lift_dyno.py` translates those instructions mechanically into
`src/gen/dyno_lift.inc`: each instruction becomes one C++ statement on an
emulated register file, flags, an x87 stack (in double - the game's FPU runs
at MSVC's 53-bit precision, which `_CIpow` itself checks for, 0x27F) and a
flat 32-bit memory arena. `src/dyno_model.cpp` reproduces the native's field
reads and writes around it (stroke and bore halved, the intercooling and
nitrous passes, the clamp of table values at 0).

Checked against the original under unicorn (`tools`-side oracle, FPCW
0x27F): 16-entry default engine, every torque and power value within
3.5e-6 relative; 11 ms per call. Witnesses: step 437.5 rpm, 1608 cc,
CR 9.04, 138.8 Nm @ 1748, 75.3 hp @ 4370. The career's Duhen 1.8 DVC comes
out at 1796 cc, CR 9.77, 144.8 Nm @ 4750, 145.7 hp @ 6750.

Bugs the oracle caught in the lifter: `fnstsw` must copy the status at the
moment it runs (the compiler interleaves two compares and two `fnstsw`), and
objdump's `--stop-address` drops an instruction that runs past it, so the
`ret 4` at the end of three functions was lost and every call leaked 8 bytes
of stack.

**The city drives on it.** `VehicleSpec` takes the curve
(`setTorqueCurve`, getTorque's interpolation); the career car and a race
rival use their engines' tables. Before, every car had the same 300 Nm hump
(`peakTorque` was never set from anything).

## The rest of the list, done

| Native | Was | Now |
|---|---|---|
| `RawEdit.CentCur` | nothing | centres the mouse cursor in the game window. Decoded from `Slrr_GI.exe`, whose extra `.code` section (0x7C0000) implements RawEdit: 0x457E1A is `GetWindowRect` + `SetCursorPos` at the window centre. `Window::centerCursor` (X11 `XWarpPointer`, Win32 the same two calls). |
| `Chassis.getIndexedAddr` | 0 | an address handle (`0x40000000 + slot*0x10000 + offset`) that `RawEdit.getF/setF/getI/setI` read and write through the same address store the physics multipliers live in. In `Slrr_GI` it is the car's physics block plus the offset. |
| `Sound.nextTrack/prevTrack`, `changeMusicSet` | nothing | a music player: `Music\Main_Menu`, `Garage_Shop`, `Roam_Ride`, `Race_Chase` (sets 0-3, the folder names in the exe), .ogg (stb_vorbis), .mp3 (minimp3), .wav, decoded on a worker thread and played in order, next at the end of a track. The install ships no music, so drop files in those folders. |
| `Animation.<init>` and the rest of the class | state only, no clock, no clip | binds the animation resource (kind 19, `sourcefile` a .matrixdata) to the render object and its skeleton. The position runs on the script clock while playing; `loopPlay` wraps at the clip length, `play` stops at the end, `seek`, `pause`, `setSpeed` fold the elapsed time in first. `animationPose()` gives a renderer the skin matrices. |
| `RenderRef.getBoneId` | -1 | the bone's index in the .skl the render object's `skeleton` row names (case-insensitive), -1 for no such bone |
| `ParticleSystem.init` | nothing | stores its type entry, parent render object and name |

No shipped class calls `CentCur`, `getIndexedAddr` or `Animation` (xref 0);
they exist for mods.

### Skeletons, and the crowd walks

The formats are decoded in `src/skeleton.{h,cpp}`:

- `.skl` (and the identical `.bon`): text, 9 lines a bone - name, parent
  index, the 3x3 rotation as rows (row-vector convention), the translation in
  cm, 3 joint-limit lines. It is the bind pose the mesh was exported in, and
  equals the animation's first key exactly.
- `.matrixdata`: `u32 bones`, then per bone `u32 keys` and keys x 8 floats
  (time, quaternion xyzw, unit direction of the bone offset), then the bone
  names, `\n`-separated. The quaternion's matrix is the transpose of the .skl
  rows; the offset is the direction times the .skl translation's length.
  Keys 0.1 s apart, looping.
- SCX skinned vertices weight up to 4 bones through the mesh's bone palette.

All 16 rigs in `humans\` load and bind (6 walks, 6 idles, Betsy, three
drivers). Pedestrians in the city are now skinned every frame: each walks at
its own model's pace (measured from the walk itself - the planted foot's
speed, 0.72-0.99 m/s), the cycle locked to the distance covered so the feet
do not skate, each starting at a different point of the loop. Before, they
slid along in their bind pose. `SLRR_PED_NOSKIN=1` turns it off;
`SLRR_PED_RADIUS=<m>` keeps the crowd near the camera for a look.

## The "by design" 17, re-audited against the exe

An earlier pass filed 17 natives as "by design" without opening their
bodies in the exe. Each has now been read in `StreetLegal_Redline.exe` (the
registrar at 0x00416B00 pushes the function, the name and the signature, so
every native's code can be found).

| Native | What the exe does | Host now |
|---|---|---|
| `System.buildNumber` | `mov eax,0x25E; ret` | 606 - identical, never empty |
| `System.runFinalization` | `xor eax,eax; ret` | identical: the exe does nothing either |
| `Sound.enableDebugDump` | reads its argument, returns 0 | returns 0 (it returned 1) |
| `System.syncGameTime` | the engine's clock: int(t) mod 86400, plus a flag for "_uvw" night materials (20-01 h and 05-07 h); cars light up 21-06 h | **done**: `gHostClock`; the city takes its hour from it |
| `System.setMeasure` | metres per speed unit (1000 / 1600) for the native speedometer | **done**: the city HUD divides by it (it read `Config.metricSystem` itself) |
| `System.openLib` | opens a pack, returns its id | **done**: the pack's id (`0x3000 + index`, what `GameRef` resolves), opening it if needed; 0 if it cannot |
| `GfxEngine.forceRendering` | runs the frame loop 7 times on the spot (`LoadingDialog.show`, so the dialog shows before a blocking load) | **done**: on a script thread it yields one frame so the frame loop draws; on the main thread it draws and presents now |
| `GfxEngine.flush` | the same 7 frames, then a resource-list sweep and three cache flushes | **done** as above; the host keeps no cache across scenes for the sweep to free |
| `GfxEngine.openVideo` / `isPlayingVideo` | plays `Data\Fmv\Prime.avi` behind the menus | openVideo now answers 0: the file is not in this install (Data\Fmv holds Thumbs.db) and there is no AVI decoder. It answered 1, so isPlayingVideo claimed a video that never ran |
| `System.setLdPriority` | the background loader's slice per frame (0.1 s, or unlimited) | stored; the host has no background loader |
| `System.isLoading` / `isLoadingReset` | the background loader's busy flag (set while its queue has work, cleared after a 32-sample idle average passes a threshold) / restart that debounce | 0: nothing is ever pending in a synchronous loader, which is the truth |
| `System.gc`, `Object.enableGC/disableGC`, `String.finalize` | a collection of the script heap; move the object off / back onto the collected list; free the string buffer | **done**: a mark-and-sweep collector (`src/gc.cpp`); gc() collects and answers what it freed, disableGC pins, strings are swept by the collector |
| `System.compileAll` | runs the built-in script compiler over a folder (`DEBUG COMPILE ALL JAVAs`) | **done**: `src/compiler.cpp`, byte-identical to the engine's own output on all 126 shipped source/class pairs |

Both of the big ones are written up in `docs/script-compiler-and-collector.md`.
Nothing in the native list is a placeholder any more except the engine's own
no-ops (runFinalization, the loader flags of a host with no background
loader).

Note: `getPickedPos` and `unproject` are overridden inside `--game` (they need
the frame's cameras), so the static `--natives` report still names the
fallback registration.
