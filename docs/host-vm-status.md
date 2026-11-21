# Where this stands

Snapshot of `slrr_vm` at the time this archive was cut. Written for picking
the work up on another machine.

## What works end to end

- **The script layer.** All 1,685 shipped classes load and execute; 370 of 370
  declared natives implemented, none stubbed. `--validate` reaches no
  unimplemented native.
- **Quick race**, start to finish, through the menu's own `CMD_QUICKRACE`
  path — the shipped script picks the race, builds both cars, parks them on
  the grid. 12 of 12 seeds.
- **Playing it.** `--play [drive|quickrace|demo]` opens a window, drives the
  city, and runs the race. Input comes through the engine's own axis table
  using the player's own key bindings from `save/controls/active_control_set`.
- **The career, from boot.** `--game` runs java.game.Init and drives the
  shipped menus and states: splash, main menu over its 3D backdrop, NEW
  CAREER, name, character portrait, Garage (room, lift, props, status bar),
  Joe's used car dealer (lot, priced cars in their own paints), BUY, and
  back to the Garage with the bought car on the floor. Every scene is drawn
  from what the scripts build: GroundRef map sections, kind-14 props, cars,
  lights, java.render.Camera and engine (RID_CAMERA) cameras. Launcher:
  F-career.bat.
- **Rendering**, two ways: the software rasteriser in `src/raster.cpp` (the
  reference) and an OpenGL ES 3.0 backend verified against it to 99.8% of
  pixels within 4/255. See `docs/gl.md`.
- **Lighting**, map and cars, from the decoded lamp state mask — headlights,
  brake, reverse, tail, indicators — plus street lamps and lens-flare glows.
- **Collision**, car-to-car and car-to-world, with its own self-test
  (`--collide`).

## Regression state

27 harnesses green (`--damage` and `--damage all` are new). Two of the command-line entries return a usage message by
design rather than running (`--options` wants a path to a file the game writes
on first run; `--roads` wants a `.trc`). One known gap: `--diff4` reports FAIL
because this install does not ship the `orprobe`/`arrprobe` probes it diffs
against.

Quick sweep:

```
for t in validate smoke wheel pac94 tyrec hostdiff loop ground axes collide; do
  ./build/slrr_vm <install> --$t | tail -1
done
```

`--view` output is byte-identical across every refactor in this tree, which is
the check that matters most — it is the renderer's own regression test.

## Interpreter defects found and fixed (20 so far)

The four most recent, all in `src/vm.cpp`, are worth knowing because they
shape how the bytecode reads:

17. **`member N` is a node COUNT, not a flag.** `0x11`'s immediate is the
    number of nodes in the member chain it opens, so the group spans
    `[pc+1 .. pc+N]`. Every node after the group's first has a receiver on the
    stack and **must consume it** — including a static read through an
    instance, and including a nil receiver.
18. **The member range must be invalidated** the moment execution steps
    outside it, or a later `this.track` reads as `this`.
19. **A nil receiver still has to be popped.** Not popping it leaked one Nil
    per turn through a `do`/`while` and eventually threw `std::bad_alloc`.
20. **`~Sched::shutdown()` waited unboundedly.** The host finished its work
    and then hung at exit on a task wedged in `notify_one`. Now bounded waits
    and detach-what-will-not-return.

## Android

Builds for `arm64-v8a` as a NativeActivity: one shared library, no Java, no
Gradle. `android/build-apk.sh` goes source -> signed APK in four commands and
produces a 2.9 MB package. Target bench is a Redmi C61 (Unisoc Tiger T612,
Mali-G57 MP1, ES 3.2).

The APK carries a **launcher**: pick the game folder (with a browser that
ticks valid installs), choose free drive / quick race / attract demo / self
test and a render size, press Launch. The launcher writes `launch.cfg` and
the native side reads it; the run's output comes back to the launcher in
`last-run.log` as well as to logcat.

Verified without a device: the library links with `-Wl,--no-undefined` so it
will load; the APK is v2/v3-signed with the `.so` stored uncompressed and
page-aligned; both activities are in `classes.dex`; the launch.cfg parser is
unit-tested on the host; and every argument line the launcher can produce has
been run against the real install. `android/README.md` has
the three portability bugs the port found - the `sched.h` shadowing, ARM FMA
contraction changing triangle acceptance, and undefined symbols in a shared
library - and what the device still has to answer.

## Known open items

- **`Object.wait()` off a task thread is a no-op**, so `Dialog.display()` —
  `if (!shown) show(); wait(); hide(); return result;` — reads as "yes" the
  instant it is shown. That is 71 call sites in the corpus, and it is the
  single biggest thing standing between this and a playable career mode.
- Indicators are decoded but nothing drives them.
- Lens-flare rays and ghost discs are not drawn.
- Collision is oriented boxes, not meshes. There IS a damage model now
  (`--damage`): the six cfg fields are read, impacts land on the parts near
  them by their own `damage` strength, `intdamage` is spent as a
  dissipated-energy budget, and the condition feeds camber, toe, grip,
  brake balance, spring rate and engine power. What is still missing is the
  VISIBLE half - `deformable` and `slotdeform` are parsed and nothing
  deforms, and a part whose mount has let go is listed but still drawn.
  **The install ships no world collision**: 115 physics meshes across 3,224
  `.scx` files, every one of them a car part — walls are read from the visible
  geometry around each car, per frame.
- Wheels do not move VERTICALLY with the suspension - the vehicle model is
  planar and has no per-corner travel, so a wheel does not rise over a kerb.
  They do turn, steer and carry the damage model's camber and toe now, and
  `camera 3` in `--play` looks straight at the front-left one.
- Traffic and pedestrians in `--play` used to be stamped ONCE into the static
  city batches, so the fleet was parked and the crowd were statues while
  their simulations ran only in their own harnesses. Both are now stepped and
  stamped every frame, with a distance cull. 200 traffic cars is 100k
  triangles; 400 pedestrians within 220 m is 115k, and a pedestrian is still
  1,100 triangles at every distance - the LOD is the next thing to do there.
- Nothing on Android has run on a device yet. Everything above is static
  verification and desktop equivalence.
- CPU-side vertex data (99 MB) is kept only because world collision reads the
  geometry around the car every frame. A positions-only copy would be a
  quarter of that, which matters on a phone.

## Numbers worth keeping

- Natives: 370 registered, 0 nil stubs, 0 declared-but-unregistered -
  `--natives` reports this from the running VM, and SLRR_STUB_TRACE=1 counts
  any stub a run actually hits (a full play session hits none). Audited
  against the two other SLRR reimplementations (EliasFD3S/openslrr,
  nedobylskiy/SLRR_rev): ours is the most complete registry of the three,
  our pacLegacy matches openslrr's binary-recovered Pacejka golden value to
  float precision, and the one thing they have that we lack is openslrr's
  decoded DynoData.calcDyno combustion model (ours is still the labelled
  stand-in in dyno.cpp; their src/physics/dyno_model.cpp is the reference).
  See claude/native-audit-vs-other-hosts.md.

- Install: 686 MB, 1,560 DDS, 624 PNG, 127 PTX.
- Car assembly: 2,327 pieces across 40 cars, 46 unresolved. It was 3,753
  until two bugs were found while counting pieces for the damage model -
  `addPart` repeating what a typed stock-parts array already named, and a
  part matching another copy of ITSELF better than the part it belongs on.
  38% of every car was being built twice, exactly on top of itself.
- City: 20,669 placements across 163 batches, 1.52M triangles.
- Host RSS plateaus at 794 MB — textures 92, vertices 99, indices 17, LOD 5,
  grid 1, raw meshes 4, the rest the class corpus and its heap.
- `--play drive`, 640×360, llvmpipe: 78.6 ms/frame software (2 threads,
  70,639 tris), 65.3 ms GL with object culling (290,975 tris).

## Layout

```
src/            34 translation units, C++17
  vm.cpp        the bytecode interpreter
  raster.cpp    the software rasteriser - the reference renderer
  glrender.cpp  the OpenGL ES 3.0 backend - EGL, surfaceless or windowed
  androidmain.cpp  the NativeActivity entry point and the touch layout
  vmsched.h     the task scheduler (NOT sched.h - see android/README.md)
  scene.h       SceneBatch + materialFor(), shared by both renderers
  window.cpp    X11, Win32 and Android window backends
  drive.cpp     vehicle integration and collision
  car.cpp       car assembly from .cfg, including the lamp records
docs/           play.md, quickrace.md, demo.md, gl.md
android/        manifest, APK build script, porting notes
tools/          Python side tools (format readers, fixups, harness drivers)
tyres/          tyre data, including the restructured compounds
dist/           a stale Windows binary - predates the renderer work
```
