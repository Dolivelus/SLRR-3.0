# The engine's physics, translated

Goal: cars drive exactly as in the original. The host's planar model was a
stand-in; the engine simulates a full rigid-body world. Its code is now
translated statically into C++ (as calcDyno was), and the translation is
checked bit for bit against the original under unicorn.

## Tools

- `tools/lift.py OUT.cpp --entry A,B --hook A=name --stop A,B`: the general
  translator. Every function reachable by direct calls from the entries is
  translated: x86 integer ops with lazy flags, x87 in double (the game's FPU
  runs at 53-bit precision), jump tables, tail calls, indirect calls through a
  dispatch table, patch detours into Slrr_GI's `.code` section. A hook routes
  the call to a host function `h_name(M&)`; a stop to `x86::stub`, which
  reports it once.
- `src/x86rt.h` is the machine. `src/x86host.{h,cpp}` provide the address
  space (4 GB reserved; the exe's sections at their virtual addresses, the heap
  from 0x10000000, stacks below 0x0FF00000) and the CRT hooks (malloc, ftol,
  rand with MSVC's LCG, atexit).
- `tests/x86check.cpp` and `tools/x86oracle.py` run the same script (memory
  writes, a call, memory reads) on the translation and on the original.
  `tools/x86cmp.py` compares the outputs float by float.
- `tools/sym87.py`: a symbolic decompiler for reading the code (x87 stack as
  expressions, blocks carry their entry state). `tools/funcs.py`,
  `tools/fext.py`, `tools/xidx.py`, `tools/natmap.py`, `tools/reach.py`,
  `tools/boundary.py`: function starts, extents, operand cross-references,
  native table, reachability, boundary calls.

**The target is Slrr_GI.exe**, not StreetLegal_Redline.exe. GI patches 189 sites
in the physics (tyre multipliers, wheel spring, collision) and adds `.code`
(RawEdit, physics multipliers). It is what the install runs.

## What the engine's physics is

- **World** (`G_617650`): `step(dt)` at 0x4A5190. The game loop (0x428450)
  feeds it the frame time in substeps no longer than `world+8`: the remainder
  if it is smaller, half the remainder if that is under two steps, otherwise
  one full step.
  1. per root body 0x4A3F90 (forces, derived state);
  2. force generators (list `+0x9C`, virtual `+0xC`);
  3. integrate every body 0x4A3BC0;
  4. up to 20 passes of collision detection and resolution (0x4A3900,
     0x4A2D10, the constraint list `+0x118` (virtual `+0x10`), 0x498DD0,
     0x4A2540, 0x4A35D0), re-integrating;
  5. 0x4A2B90, then 0x4A4ED0 per body.
- **Body** (methods at 0x4A6xxx-0x4A9xxx): two states of 0xD4 bytes at `+0x64`,
  the current one indexed by `+0x20C`. State: `+0` position, `+0xC` velocity,
  `+0x28` force accumulator, `+0x40` rotation 3x4, `+0x70` angular velocity,
  `+0x7C` angular momentum, `+0x88` torque accumulator, `+0x94` quaternion
  (x y z w), `+0xA4` inverse inertia in world 3x4. `+0x5C` points at the body's
  parameters (`+0x14` inverse mass, `+0x84` angular damping, `+0x9C` flags:
  2 particle, 4 static). `+0x58` flags (1 Euler, 4 attached to parent, 0x10
  compound, 0x80 disabled). `+0x20` parent, `+0x24` first child, `+0x28` next
  sibling.
  - 0x4A6520 add force at a local point; 0x4A6E10 add local torque;
    0x4A6FF0 velocity of a local point; 0x4A7190 local vector to world.
  - **Integrator 0x4A7C10**: RK4 (weights 1/6 1/3 1/3 1/6) with constant force
    and torque over the step, or explicit Euler when flag 1 is set; then the
    quaternion is normalised, angular damping applied, the inertia rebuilt,
    omega = I^-1 L clamped to 20 rad/s and velocity clamped to 150 m/s.
    **Translated and bit-identical with the original** (12 random states,
    both paths).
- **Constraints**: the wheel suspension is a spring constraint (class with
  vtable 0x5F0FC8; `setSpring` 0x491F80: rate, damping, rest length,
  min/max length, rebound, radius; `solve` 0x491100, patched by GI).
- **The car** ("car" in the object-type table at 0x60C848, factory 0x442500,
  0x2E98 bytes, vtable 0x5F0F18). The factory parses the descriptor
  (`%s %d %d`) and reads the chassis cfg through the cfg API (0x551240 load,
  0x4261F0 float field, 0x426100 field exists): camera_look_ahead,
  camera_go_behind, camera_go_above, camera_distance, camera_FOV,
  target_angle_weight. Vtable slot 12 (0x454500) is the per-step simulation:
  engine (torque table 0x43BE70, friction, starter, nitro, temperature,
  wear), clutch and gearbox coupling solved implicitly, wheel spin, brakes,
  the tyre (0x43BA80, Pacejka '94 longitudinal form, GI multipliers), wear of
  tyres and brakes, forces onto the chassis body. Slot 14 (0x458C00) is the
  command handler (render, setvel, setsteer, reset, repair, start, stop,
  suspend, wakeup, updatevariables, transmission, steerhelp, ...). Slot 17
  (0x457850) is the collision callback. Slot 13 (0x4518C0) renders and
  animates the driver.
- Other object types in the table: ground 0x4631F0, camera, object, part
  0x46B330, trigger, player, button, cursor, bot 0x42D310, road, walk,
  trlight, ped, building.

## The original as a live oracle

The real game runs here under Wine 9 (32-bit prefix `/home/claude/wine/slrr`,
virtual desktop 1024x768 set in the registry, 32-bit Mesa for llvmpipe). It
needs `libgl1:i386 libgl1-mesa-dri:i386`; without them D3D device creation
fails and the game faults at 0x4B897C. `tools/oracle_session.sh` keeps it
running on Xvfb :95; the main menu's DEMO button is at (460, 222).

Because Wine runs it as a Linux process, its memory is `/proc/PID/mem`
(`tools/procmem.py`: find, dump, snap), and gdb attaches to it
(`handle SIGSTOP nostop noprint pass`; never leave a breakpoint behind).
`tools/snap_worldstep.gdb` stops on the world step, snapshots every writable
mapping (2.4 GB), lets the step run, and snapshots again.

What that showed:
- The world is a static object at 0x6409C4. Its maximum step (`+8`) is 0.02 s
  and gravity (`+0x104`) is (0, -9.81, 0). Steps of 0.02 and 0.01 s were seen.
- **Every part is a body.** A car is a tree of bodies: a root (flags 0x89, or
  0x09 when active), the chassis attached to it (0x8D), and each part with its
  own mass under that, down to shape nodes (inverse mass 0). Disabled template
  cars (flag 0x80) hang under `world+0x88`, one per loaded car type.
- The vehicle class at 0x5F0F18 is the **car type**, shared per chassis cfg;
  `454500(this = type, instance, dt)` simulates one **instance**: `+0x13BC` the
  chassis body, `+0x13E4` the wheels (0x2B4 each), `+0x1FBC` the engine data,
  `+0x1E18` engine angular velocity (x 9.549 = rpm), `+0x1DF8` gear,
  `+0x1DB4` throttle. All 26 type templates are simulated every step too.
- The engine reads script values through the VM's field API (0x42A560,
  0x42A690, 0x42A800): Chassis's engine_inertia, ratios and so on, and the
  car type's camera_* values. That is the boundary the host's VM will answer.

## Replay: the translated world step against the original

`tests/x86replay.cpp` loads a snapshot into the address space, calls the
translated `4A5190(dt)` with the registers gdb recorded, and compares memory
with the after-snapshot. `tools/lift_world.sh` translates the world step and
everything reachable (the car type's virtuals, the constraint and contact
classes; 1,165 functions, 150,000 instructions), replays, and adds each
indirect call target the replay meets, until none is left (18 were added).
Win32 calls go through the import table to `x86::import` (QueryPerformance*,
semaphores, heap). CRT malloc/realloc/free, `_CIasin`, `_CIacos`, `_CIpow`,
rand and `_ftol` are host hooks; the script interpreter (0x412B10) is a stop.

**Result, one 0.02 s step of the DEMO race in Valo City:**
- the two racing cars' bodies (both states): identical to within 7e-6
  relative, every float (last-bit differences of x87 80-bit against double);
- both car instances (engine, clutch, gearbox, wheels, 8 KB each): within
  2.3e-7;
- the world object: identical.
- Over all 2.4 GB of writable memory, 39,630 dwords differ. Most are other
  threads (render and sound buffers between the two snapshots) and heap
  pointers to contact records allocated during the step (ours come from
  0x2000xxxx). A few dozen non-pointer differences in the game heap remain to
  be explained.
- 5.4 ms for the step at -O2, first touch included.

So the engine's physics - integration, collision with the city, the car's
engine, drivetrain, tyres and suspension - runs translated and matches the
original.

## Finishing the list: bots, traffic, more steps

**Running the original here.** This Wine build (9.0, Ubuntu) crashes at start
(free() of a stack pointer in libc, right after reading the prefix's
wineserver tag) unless `/run/user/0` exists; `oracle_session.sh` and
`boot_slrr.sh` now create it. The game leaks about 500 MB per section load,
so after two or three DEMOs it dies; restart it per experiment.
`tools/oracle_demo.sh` clicks DEMO and waits. `tools/snappair.sh FN DIR`
snapshots before and after one call of FN.

**A translator bug the long runs found.** MSVC sometimes places a chunk of a
function *below* its entry (474DB0 jumps back to 4748DE). The translation laid
code out by address and so started at the chunk instead of the entry: 13
functions began in the wrong place. Each now opens with a jump to its entry.
They had not been reached by the first replays; 1,500 consecutive steps
reached one.

**Pointer-aware comparison.** Our malloc never reuses memory and the original's
does, so new data the original wrote into a freed block shows up as a
"difference" at that address while ours sits in our heap (0x2000xxxx).
`REPLAY_DUMP` writes our post-state (regions that differ plus our heap) and
`tools/ptrdiff.py` follows each (ours, original) pointer pair and compares the
blocks; `tools/physdiff.py` filters a full diff down to what looks like
physics data.

**World step, a second situation** (night DEMO, other track position): no
physics value differs by more than 1e-3; 7,265 words differ in the last bits.
The step also runs 400 times in a row from the snapshot (8 s of simulation
with the controls held, 1.1 ms a step). Longer runs reach the renderer from
inside the physics - skid marks and particles lock D3D vertex buffers
(0x4EC5C0, 0x4EB7F0) - whose COM objects in a snapshot belong to Wine. That
is a boundary the host provides, not something to translate.

**Bots.** The bot type (`native bot`, vtable 0x5F0BC0) updates every bot at
10 Hz: slot 11 (0x42D6A0, `update(instance, 0.1)`) from the object update
loop. Slot 14 (0x42DF70) is the `AI_` command handler. Replayed on a
snapshot: the bot's instance is identical, and its two route buffers hold
the same 13 records (0x20 bytes each) to the last bit. The original swaps the
two buffers it already had, ours allocates fresh ones; the contents agree.

**Traffic.** Traffic is not part of the world step. The ground type's slot 13
(0x463AC0, `update(instance, 0.1)`) calls the traffic manager (0x580E70 ->
0x57ACB0), which updates each traffic controller (0x579D60, 0x57F5C0; the
controller classes have vtables at 0x5F44A0, 0x5F44DC, 0x5F4540 and
0x5F457C). Replayed: every traffic value matches except one group that is
offset by exactly 0.13 s in 315 places - a timer read from the wall clock,
which the replay answers with 0. Everything else that differs is heap blocks
the original freed.

## Booting the engine's core without the original

`tests/x86boot.cpp` boots the engine in a fresh address space from the game
folder, with no snapshot:
1. the static constructors (the `.CRT$XC` table at 0x607000 - with entry 0
   replaced by 0x551520, as the patched exe's entry stub does: GI runs its
   subsystem initialisation first);
2. the resource manager (0x535E70) and `system.rpk`;
3. the world (0x497FD0);
4. the game (0x427980): system resources, **the engine's own VM**, the native
   tables (ground, part, vehicle) and the world's root objects. The VM loads
   `system\scripts\lang\String.class`, `GameRef.class` and the rest from the
   game folder; `save\game\options`, `frontend.rpk` and `sl.rpk` are read.

It runs through: "game initialised". What it needed on the host side:
- `src/x86files.cpp`: Win32 file calls (CreateFile, ReadFile, SetFilePointer,
  FindFirstFile, GetFileTime, ...) resolved case-insensitively against the
  game folder.
- `src/x86threads.cpp`: real threads and waitable objects. CreateThread
  starts a host thread with its own machine and stack on the shared address
  space (the engine's loader thread, 0x554EA0, runs this way); semaphores,
  events, mutexes, critical sections, TLS and the Interlocked calls are real.
- Imports called through a register (`mov esi, [IAT]; call esi`) arrive as
  the IAT's unbound value; the translation's table maps those back to names.
- `tools/lift_engine.sh` translates the union of everything (world step, the
  car, bot, ground and traffic classes, the boot path; 1,200+ functions) into
  `src/gen/engine_*.cpp`, split in 16 files so a new function rebuilds one, then
  runs the boot test and every snapshot replay (`tools/replay_cases.txt`),
  adding the indirect call targets they meet.

## The engine runs the game (B, decided 2026-11-21)

Delo chose **B**: instead of the host borrowing the engine's simulation, the
translated engine runs the whole game - its own VM on the shipped scripts,
physics, bots, traffic, its renderer - and the host is only the platform under
it. As of 2026-11-21 it boots from nothing to the main menu, and a click on
DEMO plays the demo race in Valo City at night, drawn through GL:

    slrr_vm <install> --engine [size W H] [fullscreen] [fps N] [frames N]
                               [record DIR every K] [headless] [wav PATH]
                               [key FRAME DIK] [click FRAME X01 Y01]

`src/enginehost.cpp` is that platform. It runs the C runtime's static
constructors (`src/gen/boot_inits.inc`) and the engine's WinMain (0x58C700) on
the main thread; everything else comes to it through the engine's imports.

### What the platform answers

- **Files** (`x86files.cpp`), **threads and waitable objects**
  (`x86threads.cpp`; the loader thread is a real thread), **time** (real),
  **the window** (`x86win.cpp`).
- **Window messages.** `RegisterClassA` gives the engine's window procedure
  (0x4B8000). `PeekMessageA` hands out a host queue and `DispatchMessageA`
  calls the procedure, as the engine's own pump (0x5522A0) expects.
  `CreateWindowExA` queues what Windows would send a new window
  (WM_SHOWWINDOW, WM_ACTIVATEAPP, WM_MOVE, WM_SIZE): the procedure takes the
  screen size from WM_SIZE, and until it has one it divides the cursor by
  zero. The host posts WM_MOUSEMOVE and the button messages. With the
  `SysCursor` option on, which is this install's default, the cursor object
  (vtable 0x5F11E4, update 0x460140) copies the position WM_MOUSEMOVE stored
  (0x64959C, 0x649598). Without it, the cursor integrates DirectInput deltas
  through the controller axes 0x2A/0x2B.
- **DirectInput** (`x86com.cpp`, `InputProvider`): a device's kind comes from
  its data format (256 bytes keyboard, 16/20 mouse). The keyboard state is the
  window's held keys by DIK code. Buffered keyboard data (GetDeviceData, which
  `Input.lastKey` reads) is the transitions between polls.
- **Direct3D 9** (`d3d9gl.cpp`, below).
- **DirectSound** (`x86dsound.cpp`): every buffer the engine makes or
  duplicates is played from its own memory, with volume, pan, frequency and
  DirectSound3D distance and pan against the listener. The play cursor
  `GetCurrentPosition` reports is the mixer's own, because the engine streams
  by writing behind it. The mix goes to `audio.cpp`'s device
  (`audioSetExternalSource`).
- **setjmp/longjmp.** libjpeg's error exit longjmps, and the texture loader
  tries JPEG first and falls back on the error. `_setjmp3` (0x5D9964) is
  translated inline as a host `setjmp` in the caller's frame (lift.py), and
  `longjmp` (0x5D98E8) restores the registers from the engine's jmp_buf and
  host-longjmps there.

### Three things that kept it from getting past the splash

1. **The TIB.** `fs:[0]` has to be -1 (an empty SEH chain): `_setjmp3` reads
   the SEH head. `initMachine` now builds a thread information block.
2. **The frame clock.** 0x552310/0x552330 were hooked as "profiling" for the
   replays. They are QueryPerformanceCounter timers, and timer 7 is the main
   loop's frame time, so world time stayed at 0. Every `addTimer` is due at
   world time + delay, so SplashScreen's 3-second timer never fired. They run
   translated now.
3. **Entry points.** The translation only knows the functions it is told
   about. Every code address that appears as a pointer is now an entry: data
   relocations into .text, and isolated code relocations that do not point
   into a jump table (~3,300 entries). The rest are found at run time
   (`lift_engine.sh`, `X86_ICALL_FATAL`).

`tools/build_engine.sh` translates and compiles once. `TRACE=addr,addr`
makes those instructions count their executions (`x86::traceHit`;
`X86_TRACE_REGS=1` prints the registers too). That is how the VM's
wait/notify (0x408B20, 0x408CE0) and the cursor were read.

### Direct3D 9 on GL (`src/d3d9gl.cpp`)

It is an observer of every device, texture, surface and buffer call.
- It keeps the D3D state the runtime would: render states, texture stage
  and sampler states, transforms, material, lights, viewport, scissor,
  streams and FVF.
- On each draw it builds the GL draw:
  - **Fixed-function** transform, lighting (8 lights in one loop, their types
    in uniforms), texture-coordinate generation and transforms, the texture
    stage combiner with every D3DTOP the engine uses, fog and alpha test.
    These are generated as GLSL per state key and cached; the main menu needs
    ~90 programs.
  - **Textures** are converted to RGBA8 (DXT1-5, the 16- and 32-bit formats,
    L8/A8/A8L8) and re-uploaded only when the engine has locked them since
    (a generation count in `ComInfo`). A texture's surfaces share its level
    memory, which is how D3DX fills them.
  - **Render targets**: RT textures are GL textures behind FBOs. The device's
    own surfaces are recognised from GetBackBuffer, GetRenderTarget and
    GetDepthStencilSurface. SetRenderTarget resets the viewport, as D3D9
    does.
- **Conventions.** Every surface is stored top row first (clip y is negated),
  so a texture the engine rendered samples like one it uploaded, and D3D's
  y goes into viewports unchanged. D3D9's half-pixel centres are corrected
  in clip space; D3D's 0..w clip z becomes GL's -w..w.
- Desktop GL 3.3 (Windows, WGL) and GLES 3 (EGL) from the same source:
  `gl_api.h` loads the extra entry points on desktop.

Added since:
- **Vertex shaders.** The engine assembles four vs_1_1 skinning shaders, for
  1-4 bones with quadratic lighting from c6..c17, for humans: drivers and
  pedestrians. `genVSShader` translates the bytecode to GLSL: every vs_1/2
  arithmetic op, the matrix macros, `a0` relative addressing and
  `dcl`-mapped inputs. `tools/vsdis.py` disassembles them. Their vertices are
  FVF XYZB2/XYZB4 with LASTBETA_D3DCOLOR: the last beta is the bone indices.
- **Vertex declarations and multiple streams**, for when the engine uses them.
- **Occlusion queries.** Desktop GL counts samples; GLES only answers "any
  passed", so there a visible query reports an estimate.
- **LockRect with a rectangle.** The texture loader converts a JPEG (.ptx) to
  DXT1 in strips, each locking its own sub-rectangle. The rect was ignored, so
  every strip landed on the top rows: the loading picture, the sky, the lamp
  glows and every other strip-loaded texture were mostly black. This was the
  biggest visual bug.
- **GetLocalTime is the real clock.** The race's time of day comes from it.
  It was fixed at midnight, which is why every race was at night.
- **The window follows the back buffer.** The game's options chose
  2560x1440, the window was 800x600, and `Window::present` draws nothing on
  a size mismatch, so the window stayed white. GL now draws straight into the
  window (WGL/EGL window surface, `presentToDefault`), scaled to fit the
  desktop if it has to be.
- **Music** is the engine's own. It plays `Music\<set>\*.mp3` (Main_Menu,
  Garage_Shop, Roam_Ride, Race_Chase) with its own decoder, through
  DirectSound. Checked with a test tone: 440 Hz out exactly. This install has
  no Music folder, so it is silent, as the original would be.

- **The career and the dealers** (2026-11-21). NEW CAREER crashed after the
  character was chosen. The engine opens `save\carrer\<name>\main` for
  writing, and when CreateFile fails it creates the folders only if
  GetLastError says 3 (ERROR_PATH_NOT_FOUND), then tries again
  (0x5588xx). GetLastError always said 0, so nothing was created; the write
  helper (0x559270) then failed, asked FormatMessageA to allocate the text,
  got no buffer back and printed `"Write: %s"` from a garbage pointer.
  `x86files.cpp` now keeps a last error the way Windows does (2, 3, 5, 80,
  183 from CreateFile and CreateDirectory) and FormatMessageA allocates. NEW
  CAREER → garage → Car Lot → both car dealers all run.
- **Full screen.** The game's options file sets `video_windowed` (offset 8).
  The engine passes it as `D3DPRESENT_PARAMETERS.Windowed`, which d3d9gl
  records at CreateDevice/Reset; the window then goes borderless over the
  whole monitor and the frame is letterboxed into it (the mouse is mapped
  through the same rectangle). `windowed` / `fullscreen` on the command line
  override it, Alt+Enter toggles.
- **Loading.**
  - `timeBeginPeriod(1)`, as the original asks: without it every Sleep and
    timed wait of the engine and its loader thread, and the frame pacing, was
    rounded up to Windows' 15.6 ms tick.
  - DXT textures go to the card compressed (S3TC) instead of being decoded
    on the CPU (`D3D9GL_NO_S3TC=1` for the old path).
  - On Windows, file paths are no longer matched case by case through the
    folders (the file system ignores case already).
  - D3DX asked `GetModuleHandleA("d3d9.dll")` every time it was used, got the
    exe back, and called LoadLibrary; it now gets 0.
- **Texture detail is the game's option.** `texture_size` (options offset 28,
  engine global 0x6188B4) is the number of mip levels the loader drops
  (0x50713B, 0x5078B2): 1 halves every texture. Anisotropic filtering is now
  on (16x, `SLRR_ANISO=n`), which is what makes floors and roads sharp at
  shallow angles.
- **Crash report.** An unhandled exception prints its address and a stack
  scan as offsets into the exe, to map against the unstripped build.

- **One CPU for engine code** (2026-11-21, the Valo City crash). Driving
  out to Valo City crashed about every second time, each time somewhere else
  (a text parser 0x53AF40 reading address 0, a pack directory walk 0x544010,
  strlen on garbage), always under the resource manager's per-frame update
  (0x5378D0) while the loader thread was filling the same lists - and on
  Delo's machine as the engine's own fatal "unload: Undefined GameType
  Destructor". The engine's threads share those lists with no locking
  beyond what one core's time slicing made safe (pinning SLRR to one core is
  the old community fix for its random crashes). `x86threads.cpp` now has a
  ticket lock that every engine thread holds while it runs engine code. It is
  handed over, in arrival order, where a thread blocks (Wait*, Sleep, a
  contended critical section), while the main thread is in Present and its
  frame pacing, and at Win32 calls after a 2 ms slice when another thread
  waits. (`SLRR_ENGINE_SMP=1` turned it off; gone since 2026-12-31.) Making every arena access an
  acquire/release (`X86_TSO`) was tried first and did not help; it is off.
- **Crash reports** now also print the crashed engine thread's registers and
  the last engine blocks it entered: the engine library is built with
  `X86_TRACE_PC` (`SLRR_ENGINE_TRACE_PC`, on by default). On Linux a SIGSEGV
  handler prints the same with a host backtrace.
- **DPI awareness** (Windows): without it, any display scale above 100% had
  Windows bitmap-stretch the window, which blurred the HUD and everything
  else. Fullscreen also stays over the monitor now; it used to fall back to a
  window resized to the work area.
- **BORDER texture addressing** is GL's CLAMP_TO_BORDER with the sampler's
  border colour, for the projected car shadows.

- **The engine's heap.** malloc/free/realloc and HeapAlloc/HeapFree were a
  bump allocator whose free did nothing; Delo's city run reached 2.7 GB of the
  4 GB space and crashed. `Space::heapAlloc` now has size classes (powers of
  two to 64 KB, then 4 KB steps) with free lists, a 16-byte header (capacity,
  tag, in use) so a foreign or doubly freed pointer is ignored, and
  MapViewOfFile views come from it and go back at UnmapViewOfFile. 105 MB in
  use after loading Valo City, flat while driving.
- **Preemption.** The one-CPU lock handed over only at Win32 calls and
  blocking calls; the loader can run for hundreds of ms without one (JPEG to
  DXT conversion), so the frame waited (3-8 fps on Delo's RTX 3060). Every
  translated block now checks `gCpuWanted` (`X86_PREEMPT` in the `X86_PC`
  macro) and hands over once its slice is used: the main thread 4 ms, workers
  1 ms while playing and 8 ms while the engine loads.
- **Loading is per frame.** The resource manager's step (0x5378D0) finishes
  at most `[0x618D6C]` = 20 loaded jobs per frame, and LoadingScreen waits on
  the busy flag at `[0x618D48]+0x106ED4` (debounced over 32 frames). While it
  is set the host drops the frame cap and vsync (`wglSwapIntervalEXT(0)`).
- **Vertex/index buffers** upload only the range locked since the last draw
  (`ComInfo::dirtyLo/dirtyHi`, glBufferSubData); the engine appends small
  pieces to large dynamic buffers.
- **`[perf]`** in the log every 5 s: fps, then per frame the engine's own
  code, D3D-on-GL (textures separately), waiting for the loader thread,
  presenting and the frame cap, and whether the engine was loading.

### Toward real x64 source (2026-11-22)

- **Lockable memory out of the 4 GB.** Texture levels (`ComInfo::hostLevels`)
  and DirectSound buffers (`x86dsound` `Buf::mem`) live in host memory. A
  lock copies the locked rows into a window from the engine heap and returns
  that; the unlock copies them back and frees the window; d3d9gl and the
  mixer read the host copy. Vertex and index buffers were moved the same way
  and Valo City vanished: the engine keeps the pointer from a buffer Lock and
  reads its meshes through it after the Unlock. They stay in the engine heap.
- **Native rewrites.** `lift.py --native A=name` sends every call of A to
  `h_name` (src/native/) and still translates A; `x86::translated(A)` returns
  the translation. `x86verify.cpp`: with `SLRR_VERIFY=1` (or a list of
  names) each call runs the translation with every store logged
  (`M::wlog`, `WriteRec`), records the result, undoes the stores, runs the
  rewrite from the same state, and compares the bytes either one wrote and
  eax/esp/ebx/esi/edi/ebp and the x87 top (the stack below the final esp is
  scratch). First batch - vector length, 2D dot, scale, 3x4 matrix times
  vector, two list unlinks, a list push, three constructors - over a career
  to Valo City run: 0 differences in 13 million calls.
- **Scale**: 6,430 functions, 603,021 instructions (the lifter's count),
  including the statically linked C runtime, D3DX, libjpeg and an MP3
  decoder.

Still to do: StretchRect/UpdateSurface, the D3D hardware cursor, and local
constants (`def`) in shaders.

### Speed and the loader (2026-11-22, later)

- **Handle collision.** File handles (`x86files.cpp`) counted up from
  0x1000; the waitable objects (`x86threads.cpp`) started at 0x5000. After a
  few thousand file opens, around the trip to Valo City, closing a file
  closed one of the loader's semaphores: the loader then waited on a handle
  that was gone (answered at once) and spun for the rest of the session on
  the engine's one CPU. Waitable objects now start at 0x70000000. Valo City
  loading here: 148 s to 44 s. `X86_SEM_STATS=1` prints every semaphore's
  creates, closes, releases and waits at exit.
- **Translator output** (`lift.py`): dead flag stores dropped (flags set
  again in the same straight run, or a call/return first); registers and
  flags in locals (`X86_LOCALS`, synced around calls, returns and machine
  helpers; after a call all eight registers are taken back, since
  `_EH_prolog`/`_SEH_prolog`/`_chkstk` return with esp/ebp moved and
  `__SEH_epilog` restores ebx/esi/edi for its caller); memory
  through a local base; store logging only with `-DSLRR_VERIFY_BUILD=ON`.
  `LIFT_NO_LOCALREGS=1` / `LIFT_NO_DEADFLAGS=1` turn the first two off.
- **Host profiler.** `SLRR_HOSTPROF=FILE` (Linux) samples the host program
  counter by CPU time; `tools/hostprof.py FILE slrr_vm` maps it.
  `SLRR_HOSTPROF_FROM=N` starts at frame N.
- **Native rewrites: 50** (2026-11-22), about half of a city frame's
  engine time while they were translated, all at 0 differences over the
  career-to-Valo-City run (`SLRR_VERIFY=all` in a `-DSLRR_VERIFY_BUILD=ON`
  build, about 60 million calls): besides the first batch, the renderer's
  scene walk into its draw queues, mesh draw setup, LOD update and detail
  offer, render list flush, world/target setters, material pass count,
  node search, vertex unpacker, state blocks, scene bounds, volume test,
  pass begin/end and stage binding, quaternion math, physics body bounds,
  the engine's timers, object placement and the resource tree's LOD
  bookkeeping (`src/native/*.cpp`; calling helpers in `calls.h`). Natives
  call engine functions through `m.icall` and the device through its COM
  thunks, pushing arguments as the original does.
- **The check replays nested calls.** A native called inside a check is
  recorded during the translation's run (stores, result registers, x87
  results) and replayed when the rewrite makes the same call, so callees
  that queue loads or allocate run once. During a check the allocator
  hooks fill blocks through logged stores and the thread keeps the CPU;
  engine functions that hand work to another thread have pass-through
  entries (`src/native/passthrough.cpp`) so they are replayed too.
- **Adding a rewrite rebuilds three files.** Call sites always call
  `f_<addr>`; a rewritten function's translation is `t_<addr>` and
  `engine_natives.cpp` defines `f_<addr>` as a jump to the rewrite (before,
  every generated file declared every rewrite, so each one rebuilt all 64).
- **IDA names.** `tools/idb_names.py` reads names and comments out of an
  IDA 9 .i64 without IDA (B-tree v2 in the id0 section). `tools/ida/` holds
  those of Delo's database of StreetLegal_Redline.exe for code addresses
  (1,593 names, 3,544 comments). `lift.py` puts them into the generated code
  as comments (`void f_428450(x86::M& m) {  // IDA: Engine_SimulateFrame`);
  `LIFT_NO_IDA=1` leaves them out. Examples: 0x554EA0
  FileAsync_WorkerThread (the loader thread), 0x559830
  Engine_WaitSemaphore, 0x537790 ResNode_relinkLodSlot, 0x498B10
  ResNode_drainSpatial.
- **Scripted city run.** `tools/city_script.args`: new career, buy the
  Duhen at Joe's, track selector, Valo City. With `nodraw` it gets from boot
  to driving in about 80 s here.

### Superseded plan (A)

The first plan was to keep the host's VM and renderer and borrow the engine's
simulation object by object: build cars in the engine's layout, feed it the
city's collision, then replace `VehicleState`. B makes all of that
unnecessary, because the engine builds its own objects from its own scripts.
