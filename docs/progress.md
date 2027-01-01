# Progress

State as of 2026-11-21. The technical detail behind every item is in
[engine-physics-lift.md](engine-physics-lift.md).

## The approach

There were two ways to bring SLRR to 64-bit:

- **A**: keep a new host (its own script VM, renderer and physics) and
  borrow pieces of the original engine.
- **B**: translate the whole original engine and make the host only the
  platform under it.

B was chosen on 2026-11-21: the game behaves exactly as the original because
it *is* the original. Everything below is about B. The host's older
"script VM" path (`--play`, `--game`) is still in the tree; its own status is
in [host-vm-status.md](host-vm-status.md).

## Works

- **Boot to the main menu** from nothing: static constructors, resources,
  the engine's script VM on the shipped scripts, splash, menu over its 3D
  backdrop.
- **Career**: NEW CAREER, typing a name, character, the garage, the Car Lot,
  both car dealers, buying a car, sitting in it (HUD, dyno), the Track
  Selector.
- **Valo City** from the career (Track Selector → Valo City): the city
  loads with the car, the minimap and the "Welcome to ValoCity!" dialog.
- **DEMO** race in Valo City (bots, traffic, time of day from the clock).
- **Rendering** through OpenGL on the GPU. Fixed-function D3D9 is generated
  as GLSL, the human skinning shaders are translated from their bytecode,
  textures are uploaded compressed, and rendering is anisotropic.
- **Sound and music** through the engine's own DirectSound code.
- **Full screen** from the game's options, Alt+Enter, DPI-aware on Windows.
- **Windows x64** (cross-built), Linux.

## Fixed, and why it broke

| symptom | cause |
|---|---|
| stuck on the splash | the frame clock was hooked out; world time stayed 0 |
| white window | the window was not the back buffer's size |
| half-black textures, black sky | `LockRect` with a rectangle was ignored |
| always night | `GetLocalTime` was fixed at midnight |
| typing did nothing | keyboard translation calls were stubs |
| car dealer / new career crash | `GetLastError` always said 0, so the save folder was never created, and the error text then crashed |
| no full screen | the device's Windowed flag was ignored |
| slow loading (part) | Windows' 15.6 ms timer tick; DXT decoded on the CPU |
| blurry everything at display scaling > 100% | not DPI aware |
| Valo City crash (random place, about every other time) | the engine's loader and main threads are only safe on one core; engine threads now take turns |
| crash after a while in the city; memory climbing to GBs | the engine's `free` did nothing; there is now a heap that reuses freed blocks (about 105 MB in use after loading Valo City, steady) |
| 3-8 fps while loading and in the city | the threads handed the CPU over only at Win32 calls, so the main thread waited out long loader stretches; they now hand over every few ms like a real core's scheduler |
| loading held to 60 fps | the loader finishes at most 20 resources per frame; while it is busy there is no frame cap and no vsync |
| whole vertex buffers re-sent to the GPU on every small write | only the locked range is uploaded now |
| loading screens taking many frames | the resource manager finishes at most 20 loaded resources a frame (`[0x618D6C]`), and every loading frame also builds the whole scene. After a second of loading the limit is now 1000 (`SLRR_LOAD_BATCH`); short streaming bursts while driving keep 20. Valo City here: 35 s to 16 s on top of the fix below |
| the loader thread spinning after a few minutes of play (slow city loading, low city fps) | file handles counted up from 0x1000 and after a few thousand opens reached the range the semaphores used (0x5004...): closing a file closed one of the loader's semaphores, and waiting on a closed handle returns at once. The waitable objects now have their own range. City loading here went from 148 s to 44 s, the city frame from about 58 ms to 24 ms |

## Toward real x64 source

The engine today is a 64-bit program running the original's code
translated, with its data in a 4 GB space because its pointers are 32 bits.
The way to a source port with real pointers (2026-11-22):

1. **Move the big memory out of the 4 GB.** Done for texture levels and
   sound buffers: they live in host memory and are mapped into the 4 GB only
   while the engine has them locked. Vertex and index buffers have to stay:
   the engine keeps the pointer Lock gave it and reads its meshes through it
   later (moving them made Valo City vanish).
2. **Rewrite the engine as native C++, function by function**, each checked
   against its translation: `lift.py --native` routes calls to the rewrite
   and still builds the translation; with `SLRR_VERIFY=1` every call runs
   both from the same state and compares every store and register
   (`src/x86verify.h`, `src/native/`). The engine is 6,430 functions and
   603,000 instructions, part of it statically linked libraries (C runtime,
   D3DX, libjpeg, an MP3 decoder) that are replaced rather than rewritten.
   Rewritten and verified so far, 50 functions, about 50% of a Valo City
   frame's engine time while they were translated, all at 0 differences
   over a career to Valo City run (`SLRR_VERIFY=all`: 59.6 million calls;
   the progress page data is in `docs/progress-data/`, rebuilt by
   `tools/progress_csv.py`): vector and quaternion math, list helpers,
   constructors, physics body transforms and bounds (0x4A7190, 0x4986F0),
   the engine's timers (0x427160), and from the renderer a mesh's draw setup
   (0x529940), the scene walk
   into its draw queues (0x511940), the level-of-detail update (0x513CC0),
   the detail offer (0x543610), the render list flush (0x4EAA90), a
   container walk (0x514730), the target and world-matrix setters
   (0x4ED260, 0x4BA8E0), a material's pass count (0x4C4B10), the node
   search (0x544AC0), the vertex unpacker (0x4FF590), the detail-pass and
   stage-reset state blocks (0x4DFE40, 0x4E9460), the scene bounds
   (0x50A370), the volume-against-plane test (0x54BC80), pass begin/end
   and stage binding (0x4EABC0, 0x4EAC90, 0x4C0180, 0x4C0260), object
   placement (0x419860, 0x526610) and the resource tree's level-of-detail
   bookkeeping (0x537790, 0x53F090, 0x498B10, 0x4988A0, 0x5447D0).
   **The check replays nested calls**: a native called inside a check is
   recorded during the translation's run (its stores, result registers
   and x87 results) and replayed when the rewrite makes the same call, so
   callees that queue loads or allocate run once. While a check runs, the
   allocator hooks fill blocks through logged stores and the thread keeps
   the CPU. Engine functions that hand work to another thread (the load
   queue 0x537240 and 0x537D10, the script event queue 0x4265C0) have
   pass-through entries (`src/native/passthrough.cpp`, names `pass*`) that
   just run the translation, so they too are replayed.
   **Adding a rewrite rebuilds three files**: call sites always call
   `f_<addr>`; a rewritten function's translation is `t_<addr>` and
   `engine_natives.cpp` defines `f_<addr>` as a jump to the rewrite.
   Verification needs a build configured with `-DSLRR_VERIFY_BUILD=ON`
   (`build-verify`).
3. **Widen the structures** to real pointers once nothing translated touches
   them; when the last translated function goes, so does the 4 GB space.

## Decompiled rewrites (2026-11-22, in progress)

To rewrite faster than by hand: Ghidra 11.4.2 (headless, not in the repo)
decompiles every engine function, `tools/ghidra2native.py` turns its C
into native C++ that compiles against `src/native/gh/gh.h`, and
`tools/gh_batch.py` stages the hottest functions in bulk and keeps those
the check finds exact. What it took to make Ghidra's C trustworthy:

- **Prototypes from the machine code** (`tools/protos.py`): a function
  that reads ecx before writing it (directly, or by passing it to a method)
  is a method; `ret N` gives what it pops. 3,867 methods. Set in Ghidra
  with `tools/ghidra/SetProtos.java`; the C runtime's x87 helpers (`__ftol`,
  `_CIacos`...) get their FPU operands (`SetX87Protos.java`).
- **Call sites through pointers** (`SLRR_CALLSITES=FILE`): the translated
  game records, per indirect call site, what the callee popped and whether
  it returned a float; `SetCallSites.java` gives Ghidra those signatures,
  which keeps its stack tracking from drifting.
- **Calls at the original's depth**: `DumpAll.java` marks each call with
  its address and stack depth (`/*@ADDRESS:DEPTH*/`; where Ghidra does
  not know it, the converter follows the stack itself), the rewrite copies
  the original's prologue (saved registers in the same slots) and makes
  each call where the original does. Some later code (a GI patch entered
  from the script VM) reads stack it never initialised and depends on what
  the original left there, so decompiled rewrites are also checked on the
  stack below esp (`kStack`).
- **The check**: during the translation's run nested rewrites run their
  translations; a rewrite that crashes or differs is reverted to the
  translation's result; a call that would block is not checked;
  `SLRR_VERIFY=gh_*` checks them all; diagnostics `SLRR_VERIFY_STRICT`,
  `SLRR_VERIFY_FULL`, `SLRR_VERIFY_DEADSTACK`.
- **Callers that read ecx/edx after a call** (`tools/retlive.py`, 409
  functions) are listed for the check.

State (2026-12-02): 2,003 decompiled rewrites are in the game (2,072
natives in all; see the progress page).

The C runtime, written by hand (src/native/crt.cpp): strlen, strchr,
strrchr, strncpy, strncmp, memcpy (as memmove), the forward Memcpy D3DX
uses, __aulldiv, __aullrem, __frnd, _stricmp. Read from the machine code for
what they return (the comparisons -1/0/1, Memcpy's dword-then-byte forward
copy); no caller reads ecx or edx after them. Checked on the 12 scripts,
the races and the shop: no difference in 18 million calls (_stricmp alone
16 million), and the whole-state check passes.

Painting with the spray tool crashed in the allocator (found by playing the
coverage build). Rewrite 0x4291E0 (Engine_TickSimObject) calls a script
method through Engine_CallNamedMethod(obj, "control", 0, 3, (double)t, 0x4f):
a float through `...`, which the original pushes as an 8-byte double (fstp
qword). The rewrite runtime passed every double argument as a 4-byte float
(right for the x87 values Ghidra passes to float parameters), so the
arguments after it shifted and the script call asked for a huge block. The
converter now passes an argument Ghidra casts to (double) in a call into
engine code as 8 bytes (gh.h Dbl; not for the x87 helpers such as __ftol,
nor for casts); 0x4291E0 and 0x4431C0 regenerated. tools/explore/x_pt0.args
reproduces it.

The Race of Champions never started (2026-12-02): loading the first
opponent's car stopped at Part.load line 149, a method called on null. Not
the port: the data. SLRR 3.0's scripts give 21 part classes (OilPan,
Battery, Bumper, Headlights, Window, Mirror, ExhaustPipe, SteeringWheel, ...)
a movable position, so their load() reads a version int and, when it is
1, six floats. The eight ROC opponents' cars (cars/racers/ROC_cars) were
saved before that, without the int: the first such part read its parent's
next field as its version and every read after it shifted, until a part id
came out of the middle of a float (readResID 0, createFromFile null). The
original exe loads the same scripts and files and fails the same way. Found
with SLRR_CREATE_LOG (each GameRef.create and its result) and a parse of
the files; tools/carfile_check.py checks a saved car against the scripts
and --fix writes the missing ints (20 to 36 per car). With the eight files
repaired the ROC race loads and runs (tools/explore x_roc6, 4,000 frames,
no script error).

The HUD and text were blurred (2026-12-02): the D3DCAPS9 the port hands
the engine had its fields 4 and 8 bytes late, so MaxTextureWidth/Height
read as 255 and TextureCaps as POW2 | SQUAREONLY, and D3DX shrank every
texture square and small (the speedometer's 1024x600 osd.png became a
256x256, its digits mush). At the real offsets the textures load at their
own size; the shader versions stay at none, as the engine always saw them.
In the same round: StretchRect/UpdateSurface reach GL when a render target
is involved (the paint mode composites into render-target textures and
copies back: in memory only, the car showed uninitialised video memory),
and fixed-function vertex blending (WORLDMATRIX 1-15) for the shocks and
springs, whose two matrices the engine still hands identical (open).

More of the C runtime (2026-12-02): memset, strcmp, __alloca_probe and qsort.
qsort is Visual C++ 6's (the middle element as pivot, no median of three,
selection sort at eight or fewer, the smaller partition stacked), so the
comparator sees the same pairs in the same order and equal elements end where
the original leaves them; like the original it leaves its two stack pointers
in its own argument slots. 0 differences in about 150,000 calls over 36
checked runs. (__ftol and _CIpow were already host hooks.)

Twenty-fifth batch (2026-12-02): the 157 functions only the coverage play
session reached. 83 are in the engine range; 66 convert and compile; the 36
checked runs reach 14 of them; 5 kept, 9 differ. The 52 no scripted run
reaches went back to translated (uncalled.txt): they need a run that gets
there.

Valo City racers without rims (2026-12-02, game data). The club racers' cars
are built from a VehicleDescriptor each time (no car file), by
Chassis.addStockParts, which skips each rim with probability 1 - tear
(`if(random() > desc.tear) continue;` on the running-gear wheels list): meant for
the used car lot, but the day racers' models have tear 0.8-1 (Duhen 0x128 and
Focer 0x108 at night too), so about a third of them were missing a rim. Now only
a car with tear under 0.5 can lose rims; random() is still drawn first, so the
rest of each car comes out as before. Chassis.java/.class in
parts\scripts\bodypart, compiled with the engine's compiler (the unmodified
source compiles byte-identical), originals in backup\Chassis-original-2026-12-02.
Every racer model's rims and tyres resolve to existing parts, and the eight ROC
car saves carry four rims and four tyres each.

Twenty-seventh batch (2026-12-02): the converter's refusals. What
tools/ghidra2native.py could not translate, and now does:
- **Calls through a pointer** that is not a vtable entry and that no run
  recorded. The code before the call says what it is: ecx written since the
  last call is a method (its arguments the pushes since); `mov ecx, [reg]`
  right before `call [ecx+n]` is a COM call, ecx the vtable and the object
  among the pushed arguments; ecx left alone (since entry or the last call)
  is passed as the rewrite leaves it, which is the same value.
- **Call depths past a call Ghidra could not follow** (the D3D device's
  methods, thunks with no known purge): the callee pops what was pushed for
  it unless an `add esp, n` follows; switch tables are followed too. Kept only
  when every path agrees, every ret is reached at depth 0 and every depth Ghidra
  knew matches.
- **"Returns nothing, but callers read eax"**: when every path's eax at ret is
  what its last call returned (no instruction after the call writes it), the
  rewrite leaves the same eax, and the check now compares eax for these.
- **Globals of unknown type, indexed** ((&DAT_x)[i]): the element size is the
  size of the function's own accesses at that address, when they agree.
- Ghidra's `**this` of a void * (an undefined4 used as a pointer).
Staged again: 172 compiled (of 1,575 refusals retried in all four ranges; the
JPEG library still waits). The 36 checked runs reach 44: 40 pass, 4 differ.
The whole-state check dropped five: 0x5378D0 crashes every run on its own,
0x408800, 0x5143E0 and 0x47CD40 change the scripted runs' state, 0x41E800 the
quick race's. 35 kept; the other 128 are reached by no scripted run.

Twenty-sixth batch (2026-12-02): the rewrites an earlier check found different,
converted again with today's converter. 129 restaged (three of them call into the
patched code section and go back to rejected, with that reason); the 36 checked
runs pass 9 (3 of them dead stack only), 116 still differ. The whole-state check
(24 scripted runs and 6 races against the translation, from the same build)
dropped two: 0x45DBC0 differs on the drive and the demo, 0x483750 crashes the
demo (as when it was dropped before). 7 kept.

To play with coverage logging: PLAY-coverage.bat (bin/slrr_vm_trace.exe,
traced at the 3,130 functions no scripted run reaches, listed in
tools/ghidra/never_run.txt); a log per session in logs/coverage/.

Twenty-fourth batch (2026-11-27): everything the tests run that is not a
rewrite yet, restaged. The coverage build listed 1,410 such functions; most
had failed in earlier batches, before the converter fixes since. 1,296
converted again, 678 compile, 471 were called in the check, 145 exact (190
kept with the dead-stack and effects ones). The whole-state check (now also
on the demo, the quick race, the ROC garage and the new car dealer) dropped
16 more, found by splitting in twelve and then one at a time, four rounds
(the first difference moved later each round: boot, the car bought at
frame 1400, the demo at 400, the tracks past 2100). 174 new rewrites; all 28
whole-state runs match the translation and the release build runs the 12
validation scripts (races, ROC, paint) without a crash.

Two things to know when redoing this. The whole-state baselines (the b_
runs) have to come from the same build: the COM changes of this session
(GetDevice, StretchRect) change memory at boot, and every run differed from
the old baselines at frame 100. And a run is compared against the baseline
of the same template (the harness or not): mixing them differs from the
start too.

What the 326 that still differ have in common, from the check's reports:
memory (most), the x87 stack left one deeper than the original's (44; a
function that loads a float Ghidra does not show, such as 0x53D470's
`fld` before `ret`), and registers only (31).

Twenty-third batch (2026-11-27): new scripted runs, and what they found.
The garage's every button, the main menu's every entry, the quick race, the
demo and the Race of Champions got scripts (tools/explore/, with a README).
Run as checks they turned up rewrites that were wrong where no earlier run
went:

- **Calls into functions that had no entry.** 0x47E260 (GameType.
  removeAllTimers) ends in `jmp 0x48B8C0`; its rewrite calls 0x48B8C0, which
  the lifter had only ever reached by that jump, so the call found nothing
  and was stubbed: timers outlived their objects and the quick race and the
  demo crashed loading. Four such targets are lifted now, and
  tools/call_targets.py lists any address a rewrite calls that has no entry
  (`--add` adds them to tools/lift_engine_extra.txt): one more turned up in
  this batch's staging (0x581480).
- **Arguments Ghidra lost.** 0x42D6A0 (the race camera) called
  GameRef_queueActiveCollision with none where the original pushes one; the
  callee read a stale stack slot. The converter refuses a call with fewer
  arguments than the callee takes (a thiscall's this passed on in ecx
  aside); 12 committed rewrites had one and are dropped, and 0x483750
  (GroundRef.findRoute), which crashed the demo's AI routing.
- **Whole-state differences only in races.** The whole-state check now also
  runs the demo, the quick race and the ROC garage. Ten committed
  rewrites (0x42F3F0 0x490930 0x4A7A80 0x501A70 0x509110 0x509510 0x50D040
  0x536900 on the demo and the ROC garage, 0x48C270 0x4A1DA0 on the quick
  race) changed the game's state there, found by splitting the list in
  twelve three times; they are dropped. A run with no rewrites repeats
  itself exactly, so these are real differences.

A coverage build over the 4,574 functions not rewritten yet, on the 12
scripts and the 40 new ones: the new scripts reach 99 functions no run had
reached (the demo 58, the quick race 45, painting 17, the ROC start 13; the
menus are mostly script on code the old runs already ran). 80 compile, 30
pass the check and the whole-state check.

Found on the way, in the translation itself (no rewrite involved):
painting the car in paint mode calls address 0 after a Direct3D call fails,
and starting the ROC race hits a script error loading an opponent's car
(`Part.load` line 149: a part type the engine cannot resolve), after which
Thread_evalName reads through a null; the thread has no SEH frame, so the
original would fault there too. The crash report prints the SEH chain now.
The `letmeroc` cheat is checked when the garage's fine-tune button is
pressed (Garage: CMD_TUNE runs `Input.flushKeys()` and then
`GameLogic.kismajomCheck`).

Twenty-second batch: the libraries (0x590000-0x5f0000: D3DX, the
DirectInput/DirectSound glue, the C runtime). Check runs draw nothing, and
D3DX runs only when something draws: runner mode checkdraw checks with a
frame drawn every EVERY frames (screenshots as hashes). A rewrite in the C
runtime looped forever at boot; the check now abandons a rewrite's run
after 2^28 memory reads (gh.h load() counts in a check build;
x86::verifyLoopGuard), like a crash. 971 compiled, 142 passed the check
(most of the rest are never called by the tests), 134 the whole-state check.

Twenty-first batch: past the engine's range. Staging had kept to
0x426000-0x553000 ("the script VM and the layers around it depend on
registers and uninitialised stack"); the check compares exactly those, so
gh_batch.py GH_RANGE=LO-HI now stages elsewhere. The script VM
(0x401000-0x426000) and the layer above the engine (0x553000-0x590000:
traffic, ground map, car containers, file and input, a JPEG library):
545 + 338 compiled, 274 passed the check, 269 the whole-state check.
A rewrite in the JPEG library (0x56xxxx) loops forever in the check (no
stores, so the runaway guard never fires): the JPEG functions wait; the
runner's time limit is 6 minutes now.

Twentieth batch: the ones that wrote different memory.
- **A float pointer's step was 8 bytes.** gh.h keeps a float in a double
  (gfloat), and P<gfloat> stepped by sizeof: p[1] read the element after
  next. Sz<gfloat> is 4 now. Six rewrites already in the game index floats
  (param_4[1], local_e4[1] = 0.0): wrong where those paths ran, which the
  tests evidently never reached; the whole-state check passes with them
  corrected.
- **"Load size is inaccurate", in general**: in a store through
  *(T *)X, a bare *X of an untyped pointer (void *this) on the right side
  reads a T (param_1 * *this, *this - *param_1), not 4 raw bytes.
40 more passed the check, 32 the whole-state check.

Nineteenth batch: register liveness. The check compares the eax, ecx and
edx a rewrite leaves only where some caller reads them (tools/retlive.py);
that list had two kinds of false "reads".
- `push ecx` making room on the stack (push ecx / fstp dword ptr [esp]: the
  compiler's way to pass a float) counted as reading ecx. A push whose slot
  is written whole before anything reads it is not a use (capstone calls an
  x87 store's operand a read: decided by mnemonic).
- A write of part of a register (xor dl, dl; fnstsw ax / test ah) counted as
  reading the whole. Liveness now runs per part: the low byte, the high
  byte, the upper 16 bits.
212 functions no longer need ecx compared, 127 edx, 57 eax (and 4 need one
they did not before: the old analysis missed `mov ax, ..` then a read of
eax). 33 more passed the check, 29 the whole-state check. The converter now
refuses a function whose pop size Ghidra does not know (a tail jump through
a pointer): gh_504d00 had been kept that way, its esp set from Ghidra's
"unknown", never checked because every call drew; taken out.

Eighteenth batch: the ones that differed. Restaged every check failure and
sorted the differences by kind; two causes stood out.
- **The check itself** (most of the "crashed" ones). A nested call is
  replayed from the translation's run only when it is the same call, and
  "the same" included ecx. A plain function's call finds whatever ecx the
  caller left, so the rewrite's call of, say, Engine_free never matched,
  was run again, and freed the block twice: reported as a crash. ecx now
  counts only for methods (src/verify_methods.inc, from protos.txt by
  tools/gen_methods.py). Passes in the same runs: 23 -> 81.
- **Float constants**: the original multiplies by a float in memory
  (fmul dword [..]: 1.1f, 1.10000002...), Ghidra prints 1.1 and C++ took the
  double. The converter reads the function's x87 memory operands and writes
  a literal that is one of its 4-byte constants as 1.1f. And
  `*(float *)this = -*this` ("Load size is inaccurate") negated the 4-byte
  integer: the right side now reads at the left's type.
84 more passed the check; 73 the whole-state check (one, 47b570, stops
nevada and topgear with "Missing mesh file").

Seventeenth batch: calls through pointers. Two converter gaps behind most
"call through a pointer left untranslated" rejections: Ghidra puts a method
call's arguments on the next line (1,197 places; the converter only looked
right after the parenthesis), and calls through a function pointer that is
not a vtable entry. For those, the call site's own record from the
translated game (callsites_sig.txt: a method with N stack arguments, or
plain cdecl) now decides: pcallThis(at, ecx, Site) with Ghidra's first
argument as ecx, or pcall(at, Site) (gh.h). Sites never seen at run time
stay refused. 176 restaged, 51 pass the check, 45 the whole-state check
(one, 4e7660, changes only the tracks' screenshots).

Sixteenth batch: a coverage build. The list of functions no test run calls
(src/native/gh/uncalled.txt) had gone stale: 1,733 names, most from before
the track scripts and the harness. A coverage build (lifted with --trace at
every one of them; x86::traceHit prints `[cover] ADDRESS` the first time,
tools/pc_build.sh kind trace, runner mode trace) ran all 12 scripts with
and without the harness: 828 of them run. Staged exactly those
(gh_batch.py GH_ONLY=FILE): 717 compile, 320 pass the check, 301 the
whole-state check (18 differ alone; one, 543000, only together with others,
found by halving). The harness grew too (round 4: the chassis's centre of
mass and mass, part slots, the dyno's torque, routes, file copy, move and
delete, objects and strings); in the original game GameRef.setPos(getPos())
and WheelRef.setBrake(getBrake()) crash when called from a script, so the
harness leaves them out.

The Ghidra decompile is reproducible: tools/ghidra/run_decomp.sh (Ghidra
11.4.2, about five minutes). The functions the translator knows have to be
made before the auto-analysis, or they come out with an unknown purge.

Fifteenth batch: two converter bugs behind most of the rewrites that
crashed in the check.
- **A __thiscall function whose first parameter Ghidra calls param_1**
  (the script natives, java_*: our prototypes make them __thiscall, and
  Ghidra then takes param_1 as ecx): the converter only treated a parameter
  named "this" as ecx, so it put every stack parameter one slot too high.
  122 functions; none had ever passed.
- **Two string labels on one line**, the first with dots in it
  (`s_java.game.parts.bodypart.Chassis_0060e6e0,s_getTorque_0060e6d4`): the
  first naming pass made it `s_0060e6e0`, and the second took
  `s_0060e6e0,s_getTorque_0060e6d4` for one label and lost an argument (the
  class name in every JVM_RegisterNative call).
Everything that had failed the check or the conversion restaged: 138 compile,
31 pass the check, all 31 clean in the whole-state check on the first round.

Fourteenth batch: the 181 earlier check failures that still convert,
restaged against today's converter and checked with the harness. 10 pass
now; the whole-state check (every scripted run with the harness and without,
tools/det_jobs.sh and det_diff.py on the PC) took out five (one crashes, four
diverge), 5 in. Of the rest, 63 differ because the translation's call left
through the engine's exception path (esp back near the top of the stack)
where the rewrite returns normally; 25 write different memory, 14 leave a
different ecx, 7 a different edx, 7 the x87 stack top.

Thirteenth batch: the harness grown (harnessMisc: vector and angle math,
Integer.toHexString, System.analyze and gc, the display modes, the input
axes, the road network's nearest crossing, pedestrian distance and traffic
halts, the car's speed and crime, and the harness file read back). The 847
still uncalled restaged: 24 called, 19 passed the check; the whole-state
check took out two (File.readResID crashes the game native though its 11
checked calls matched; GfxEngine.numDisplayModes makes the game diverge).
17 in, clean with and without the harness, release build included.
Vector3.normalize and distance, and Vehicle.hasCrime, differ in the low
bits of the x87 result (the original keeps 80-bit precision where the C
rounds to float). The whole-state check's parser now ignores a hash cut off
by another line written into the middle of it (the "differences" that
looked like a rare flake at one frame).

Twelfth batch: the test harness. 1,746 functions had never been called in
any scripted run. A patched GameLogic.class (tools/harness, carried by the
run template checks\tpl-harness, so it changes only those runs) calls the
script natives the scripted runs never reach when the garage or a track
opens (wheel and chassis getters and setters, the car's mass and torque,
the track's route and start, File writes) and writes save\harness_car.txt
and harness_track.txt as a sign it ran. The 890 uncalled ones that convert
were restaged and checked on all 12 scripts with the harness: 43 called,
27 passed, all clean in the whole-state check with and without the harness.
The harness also showed one already kept rewrite going wrong:
LodSlot_StartRead (5444a0, queues an async read) leaves the engine's memory
different for a while on the drive (frame 3600); dropped. 847 are still
never called: most need parts of the game no script reaches yet (dyno,
the parts shop, routes, particles).

Eleventh batch: a converter fix for byte and short returns (Ghidra says
`char`, but every return of the original sets all of eax: the rewrite now
zero-extends the value into eax when the instruction before each `ret` writes
all of it), and the earlier check failures restaged against it: 210, 10 now
pass, all clean in the whole-state check on the first round. Once, a release
run of the drive differed from the translation at frame 4100 and the same
run did not again (twice): something rare is not yet deterministic (two runs
at once sharing a file outside the save folder is the first suspect).

Tenth batch, the first on the new pipeline: the PC builds in WSL (under a
minute), its runner takes rounds from files, a 12-script check round takes
95 s and a 24-run whole-state round about a minute. Converter fixes: string
labels with punctuation in them, functions passed as values (callbacks to
Engine_arrayCtor), Win32 imports called through their slots (callImport),
Ghidra's NAN constant, switches on a float. 102 more compile; 23 passed the
check; the whole-state check took out three (two crash, and
GroundRef_addTrafficN only goes wrong next to the others). 20 in.

- Some of the new ones only match the translation together (a translated
  callee reads the stack its native caller left): leave-one-out runs (all but
  one native) found the one to drop where single runs did not.
- The PC's disk filled up (screenshots of two dozen runs a round): the runs
  now log a hash of each saved frame instead (SLRR_SHOT_HASH), and the
  runner writes done_ROUND.txt (done.txt could be held open from the VM).

Ninth batch: the rewrites that draw or call files. The per-call check cannot
see those (a draw call is not in memory), so they were dropped; the
whole-state check compares screenshots too. 155 restaged (`GH_RETRY_EFFECTS`),
70 reached with no other difference, and the whole-state check found 9 that
crash or change the game (a string overrun in File_DeletePath, File_copyPaths,
Part_allocPhysBlob, ...): 61 are in, 58 of them drawing or calling files
(`src/native/gh/effects.txt`). With all 784 native every script leaves the
same memory and draws the same screenshots as the translation.

- A run that dies now says so in its log and exits ("[engine] terminated: out
  of memory"): `std::terminate` and `abort` showed a modal "Application Error
  0x40000015" box and the windows sat there looking hung.
- A rewrite found different 64 times is no longer checked (the translation
  runs): one that crashed on every call wore the crash recovery down.
- Physics_Step (differs anyway) is out for good: checking it records every
  nested physics call, gigabytes a window.
- Check windows: four at a time. Each window commits a lot and a check adds
  hundreds of MB; past Windows' commit limit other programs die too.

Eighth batch: deterministic runs, and a check of the whole game's state.

- **Deterministic runs** (`SLRR_DETERMINISTIC=1`, the `det` field in
  `run_checks.bat`). The engine's threads shared one CPU, handed over by time
  slices and in whatever order the host woke them, so two runs of the same
  script drifted apart from frame ~900 (a pixel of camera at first, a
  different crash by frame 3100). Now the main thread leads: the loader runs
  only while the main thread waits (Present, a wait, a Sleep, a critical
  section), one thread at a time, the lowest id first, each until it blocks;
  a Sleep or timed wait of another thread ends at the next frame boundary.
  Each thread has its own virtual clock, GetSystemTime is on the frame clock
  and the sound cursors move by the frame. Two runs of any script now leave
  byte-identical memory and screenshots, and run faster (a 4,000-frame drive
  in 90 s).
- **The whole-state check** (`SLRR_STATE_HASH=100`, `tools/gh_detcheck.py`):
  a hash of the engine's memory (the exe's image and the heap, not the
  stacks) every 100 frames, and a screenshot every 200. A run with rewrites
  native has to match the translation's run at every one, on all twelve
  scripts; where it does not, groups of eleven find the rewrite in two or
  three rounds of a minute or two. It sees what the per-call check cannot:
  draws, files, the dead stack, registers it does not compare.
- **What it found in the game already**: Engine_tickTrafficCarSlot
  (gh_44c150, in the 567 release). Ghidra shows its call to the traffic car
  update without `this`; the rewrite passed whatever ecx held, and the check
  replayed the translation's result for that nested call because its stack
  looked the same. Nested calls now have to agree on ecx to be replayed.
- **The dead stack**: the per-call check compares 1 KB below esp, because
  some code reads stack it never wrote. Most rewrites that failed only there
  (compiler temporaries Ghidra's C does not make: a uint-to-double
  conversion slot, a float stored over a parameter) are harmless; the check
  now counts them apart (`dead stack only`) and the whole-state check decides.
  Of 109 such, 103 left the game's state unchanged and are in; 7 (among them
  Config_hasField, Phys_velAtLocalPoint, Chassis_setupWheelContact) changed
  it and are out.
- 369 earlier failures restaged (`GH_RETRY_DIFFER`) against the stricter
  check: 10 now exact, 103 dead-stack only and cleared. The store log of a
  check is capped at 2M entries (twelve check windows on 32 GB).

Seventh batch: the 1,016 converted functions no run had called yet, checked on
the PC in 12 windows (drive, garage and the ten track scripts, each window
checking all of them) under the fixed 120 ms frame clock. 126 were reached;
45 matched and were kept, 81 differed or drew. 890 are still not called by any
script. The kept 612 then ran natively, unchecked, through all twelve scripts
with no crash.

- **A check that runs out of memory.** The first round of 24 windows all died
  with `std::bad_alloc`: a translated function clearing a big buffer logs every
  store for the rewrite's replay. The store log is now capped at 8M entries in
  the translation's run too; past that the call is not checked (as for an
  effect) and the log is dropped. Twelve windows at a time on 32 GB.

Sixth batch and the first rounds on a 28-core Windows PC (`tools/run_checks.bat`,
`tools/gh_parallel.py`): the last 967 functions of the engine range, then the
1,630 no test had reached, run in 24 game windows at once on the GPU (60 fps
against 5 here; the same scripts reach more of the game). 191 more kept there.
What the batch turned up:

- **Sync calls are effects.** Waits, locks, events and handles live outside
  engine memory; a semaphore taken in both runs of a check was taken twice and
  the game hung (Engine_OwnedSemaphoreWait). The check now gives up on them in
  the translation's run and does not make them in the rewrite's.
- **A function Ghidra says returns nothing whose callers read eax** is refused
  (`tools/retlive.py` now finds eax too): DynArray_PushGrow returns the new
  element's index; the check had not compared eax for a "void" function.
- **A global Ghidra gave no type, indexed from its address**, is refused: the
  element size was a guess (File_SlotClose read the wrong file slot).
- **A call through a pointer the converter left as a plain call** went out
  without `this` in ecx (a destructor loop over virtual calls): refused.
- **Rewrites that only break together.** Run natively, unchecked (as in the
  normal build), the kept set crashed at startup, intermittently and from
  different places. Runs with one group left out at a time (`native` jobs in
  `run_checks.bat`, 24 at once, two minutes a round) narrowed it to six list
  and registration functions (IntrusiveListNode_ctor, Engine_SimObjectListHead
  and four more) that crash only together; they are out. Each batch now ends
  with the kept set run natively 20 times over on the PC.
- The Windows check build is linked statically (the first one wanted MinGW's
  DLLs).

Fifth batch: 1,500 more staged (the next hottest, and the ones no test reached
before, tried again now that the garage script exists), 1,421 compile; 129 that
call the device directly are left out before checking. 286 ran, 122 kept. The
check, again: an allocator call only the rewrite makes is a difference (a revert
put memory back but not the allocator's own state: a block stayed freed, and the
game crashed later, bisected to 0x4AB8D0); a rewrite storing past 64M stores
under check is stopped (a runaway one took the run out of memory); a crash under
check releases the host locks it held (a freeze inside a Direct3D call); a device
call only the rewrite makes is not made. And a last step before a batch goes in:
the kept rewrites run natively, unchecked, in the check build (`SLRR_NATIVE`, as
in the normal build) on the drive and garage scripts; 0x42C810 passed its one
checked call and crashed the game there (`GH_NATIVE=1 tools/gh_bisect.py`).

Fourth batch (2026-11-25): 472 more compiled, checked on the drive script and
the new garage script (`tools/garage_script.args`: the garage buttons, the
car taken apart). What it turned up in the check itself:

- **Effects outside engine memory.** A check runs the call twice and puts
  memory back, but a file read or write, or a call into the Direct3D device,
  happened twice: a file position moved twice, a frame was presented twice.
  `x86files.cpp` and `x86com.cpp` now tell the check (`verifyEffect`): in the
  translation's run the check stops being one and the translation's result
  stands; in the rewrite's run it counts as a difference. Giving up with a
  longjmp in the rewrite's run left a lock it had taken held: the game hung.
- **What the check cannot see.** Decompiled rewrites that draw through the
  device passed the check (memory matched) but passed the device wrong
  arguments: Ghidra's calls through the vtable carried one argument too
  many. That was the white boxes and the garbled text in the menus, there
  since the first batch. Found by bisecting with `SLRR_NATIVE` (a check
  build runs those rewrites natively, unchecked) on the garage screen; the
  11 rewrites that call the device directly are out, and `gh_batch.py keep`
  now drops any rewrite with calls that had effects
  (`[verify-total] ... with effects`, printed at exit).
- **Totals at exit.** The running reports only come at powers of two, so a
  rewrite that differed after its 256th call could pass; the totals are now
  printed at exit and `keep` reads them.

Kept 80 new; 12 earlier ones now differ on more calls and are out. Second batch: 351 compiled, 99 ran, 72 exact;
Engine_MainLoop (never returns) and ResourceEngine_GCSweep (Windows-side
effects before a blocking call) are left out. Third batch, checked on the
new drive script (`tools/drive_script.args`: driving, a crash into a fence,
reversing): 179 ran, 128 exact; 0x442F90 took the engine's fatal path and is
left out. Of the 400 hottest engine
functions not yet rewritten, 348 convert and compile, 126 ran in the test
drive and 55 matched exactly (`tools/gh_batch.py keep`). What fixed most
of the rest since the first try: call-site overrides for methods list
`this` explicitly (a function definition's __thiscall takes its first
parameter as this, so one argument was lost at every call through a
vtable); the converter drops Ghidra's listed ecx only when it lists one
argument more than the recorded call pops (COM calls list the object on
the stack); calls marked at the statement start are found; x87 intrinsics
(`fsin`, `fpatan`...) and absolute variables (`uRam0000000c`); callers that
read ecx/edx afterwards (`tools/retlive.py`) make the check compare them
(`kEcx`, `kEdx`). `tools/gh_bisect.py` finds the rewrite behind a crash in
the check build. 0x426800 (Engine_queueEvent, hands events to the script
thread) passes but crashes the check build later and is left out. The
script VM and the file/thread layer (below 0x426000, above 0x553000) are
left out for now.

## The IDA database (2026-11-22)

`tools/ida/` holds the function names (`names.txt`, 1,593) and comments
(`comments.txt`, 3,544) from an IDA database of the original
StreetLegal_Redline.exe, read out of the .i64 by `tools/idb_names.py`
(IDA 9's B-tree format; no IDA needed). Its addresses are the engine's, so
the translator puts them in the generated code: each function's IDA name on
its first line (`void f_428450(x86::M& m) {  // IDA: Engine_SimulateFrame`)
and each comment after its instruction. They only annotate;
`LIFT_NO_IDA=1` leaves them out. The progress page lists each rewrite's
IDA name next to the one it has here.

## Speed of the translated code (2026-11-22)

What the translator now does to make its output faster (`tools/lift.py`):

- **Dead flags.** An arithmetic instruction's flags are not stored when a
  later instruction in the same straight run sets them again before
  anything reads them, or a call or return comes first (compiled code never
  reads flags across either). About a third of the 88,000 flag-setting
  instructions.
- **Registers in locals.** Each function keeps the eight registers and the
  flags in C++ locals, so the compiler holds them in host registers, and
  hands them to the machine only around calls, returns and the helpers that
  work on the machine (string instructions, pushf/popf), and takes all
  eight back after each call: taking back only eax, ecx, edx, esp and ebp
  crashed, because the engine's exception epilog (__SEH_epilog) restores
  ebx, esi and edi for its caller.
- **Memory through a local base**, and no store logging outside builds for
  checking native rewrites (`-DSLRR_VERIFY_BUILD=ON`): a store used to
  cost a test and a reload of the base pointer.

Together with the COM path (a hash map for objects, no special-case table
for state setters, no clock reads around them): a sample hot function
compiles to 2,058 host instructions instead of 3,044; the city frame here
went from about 19 to 15 ms of engine time.

## Loading, controllers and Android (2026-12-02)

**Loading.** Measured with `[load]` lines in the log (first frame, every gap
over 0.25 s, each stretch of background loading, totals at exit):

- Behind a loading screen (`System.setLdPriority(1)`, which sets
  `[0x640920]`) the engine's main loop sleeps 10 ms every frame. That Sleep
  now returns as soon as the loader thread has nothing left to do
  (`SLRR_SLEEP_EARLY=0` turns it off): 4.4 s of a scripted run's sleeping
  became 36 ms.
- The resource manager finishes at most `[0x618d6c]` loads a frame (20). It
  was raised to 1000 only after a second of loading; now it is raised at
  once when a loading screen is up.
- The GL side of a frame behind a loading screen is drawn every 100 ms
  instead of every frame (`SLRR_LOAD_DRAW=1` draws them all).
- Per-call overhead: the COM dispatcher caches each method's kind instead
  of comparing names, the D3D layer caches which method a thunk is, and the
  checked lock does no bookkeeping outside checking builds.

On the default settings the city now loads in 4.8 s instead of 7.5 s, and the
whole scripted drive takes 14.3 s instead of 18.9 s. Menus and the garage
open with no visible wait. On the player's own settings (1024x768, full
detail) the city load had not finished after two minutes; now it takes
46 s. What is left there is the engine's own scene walk, which it repeats
every loading frame: at those settings it costs 45-85 ms of engine code a
frame. That is the same walk that holds the city to about 20 fps at those
settings, so it is the next thing to make faster.

None of this applies in a deterministic run, because those keep the frames
their baselines were made with. All 24 scripted runs give pixel-identical
screenshots against the baselines. The state hashes had already changed with
the Chassis.class rim fix (game data the engine loads), so the baselines
were made again; the old ones are in `checks/b_before_chassis_fix/`.

**DirectInput controllers.** Wheels, pedals, shifters and pads reach the
engine through the real DirectInput 8 (`src/x86dinput.cpp`). The engine's
own `EnumDevices`, `CreateDevice`, `EnumObjects`, `SetDataFormat`
(DIJOYSTATE or DIJOYSTATE2), `GetCapabilities`, `Set/GetProperty`
(ranges, dead zones), `Acquire`, `Poll` and `GetDeviceState` are answered
from the system's devices. The enumeration callbacks run outside the COM
lock, because the engine calls more methods from inside them. Controllers
are left out of scripted and deterministic runs. `SLRR_NO_JOYSTICK=1` turns
them off.

Force feedback goes through too. The engine (`Input_DiDevice_initEffects`,
when `Config.ForceFeedBack` is on, which it is by default) turns
autocentring off and makes three effects on a wheel with FF actuators:

- a **constant force**;
- a **spring**, whose centre and strength `Input_DiDevice_applyForceFeedback`
  moves every 20 ms with the steering forces (`SetParameters` with
  direction and type-specific parameters), scaled by `FFB_strength`;
- a **damper**.

Each `DIEFFECT` is the engine's 32-bit structure. `readEffect` unpacks it,
reading only what the call's `DIEP_*` flags name, and the provider rebuilds
it with DirectInput's own layout and arrays. The engine gets an
`IDirectInputEffect` object for each effect (Start, Stop, SetParameters,
GetEffectStatus, Download, Unload). The first effect takes the device
exclusively, which force feedback needs: in the background where the driver
allows it, otherwise while the window is in front. On the PC, with a PXN V10
Pro and the T500 RS shifter connected, the game found and opened both and
made all three effects on the PXN. The log lists each controller's axes
(with their type and range), the first reading, and then each axis, the POV
and the first button the first time they move, so a log says whether the game
sees the wheel. If the device cannot be had exclusively, it is read without
force feedback rather than not read.

The effects start for real only when the engine first changes one, which
means a car is being driven. The engine starts them when it opens the wheel,
with the spring centred at the full "FFB strength" (coefficient 10000), and
moves them only while driving. On a direct-drive wheel that held the wheel
in the middle throughout the menus, too stiff to turn far enough to bind it.

That was not the whole of it. The engine reads an axis as
`(0x8000 - raw) / 32768`, and its binding code (`Input_activeAxis`) takes an
axis as moved while it is at +0.25 or more, and binds only when exactly one
has moved. It expects released pedals to rest at the top of the range (raw
65535, -1), as the wheels of its day did. The PXN V10 reports its released
pedals and its unused axes at raw 0: five axes and a slider. The engine saw
that as six controls held down at once, so nothing on the wheel could be
bound. An axis whose first real reading is at the bottom of its range, and
which has not been at the top, is now turned over (`SLRR_JOY_NOFLIP=1` turns
this off).

Still no force from the wheel after that, though the log said the effects
started. The engine counts the axes marked as actuators, and the PXN marks
X and Y. With more than one, the engine makes its effects on both axes but
changes them every 20 ms with one direction only
(`Input_DiDevice_applyForceFeedback`: cAxes 1), which DirectInput refuses.
The spring kept the zero strength it was made with. On a wheel
(DI8DEVTYPE_DRIVING) only the steering axis is now offered as an actuator,
so the engine takes its single-axis wheel path. A refused change is logged.

**Particles at zero density.** `Slrr_GI.exe`, the game's exe, was patched by
someone before this project: fifteen stores in `Engine_ApplyConfigGfx` are
NOPs. They include `particle_density`, `skidmark_max`, the damage factors,
the memory caps, the load rate and `engine_inertia_factor`. So the particle
slider did nothing, and the density stayed at the 1.0 the exe starts with.
The value is now read again after that function runs and stored where
`StreetLegal_Redline.exe` stores it. The five float reads whose stores were
removed also left values on the x87 stack; that is put back too.

**Phones without S3TC** (Mali): DXT1 textures go up as RGB565, or RGB5A1
when they have transparent texels, instead of RGBA8. That is half the
memory. The log has a `[mem] resident` line every 5 s and a crash report.
The first phone run ended without a word during a load, which looks like the
system killing it for memory.

**On an emulator** (Android Studio, x86_64 image, Android 16, on the
player's PC): the full game runs. Taps work: Quick race was opened by a tap
on its menu item. A quick race loads and drives at about 15 fps with the
game's own resolution at 2560x1440 (the PC's options file). The app can go
to the background and come back to the same screen. The status bar was drawn
over the game; the game's activity is now fullscreen (theme, window flag and
the Android 11+ insets controller).

Note that the launcher's render size is only the window. The engine draws at
the resolution in the game's own video options, which on a phone should be
the lowest one.

Ctrl+C in the console now ends the run directly. Before, it went through the
C runtime's exit, and the sound thread still running there ended it in
`std::terminate`.

**Android.** The translated engine now builds for arm64 Android. The APK
is in `bin/android/`, and the launcher's first mode, "Full game", runs it.

- **Touch.** The screen is the mouse. A finger puts the pointer where it
  lands, and the button goes down two frames later, because the engine
  reads its cursor from the mouse's movement. Every press is counted, so a
  quick tap still clicks. A second finger is the right button and a pinch
  is the wheel. Three fingers switch to the driving zones and back. Four
  bring up the on-screen keyboard. Back is Escape. A pad and a keyboard
  work too.
- **Sound** goes through AAudio (minimum Android 8). It is silent while the
  app is in the background.
- **Backgrounding.** The app can go to the background and come back: the GL
  context is kept and only the window surface is made again
  (`GlRenderer::rebindWindow`).
- **Stack.** The game thread and the engine's threads get 64 MB and 16 MB
  of stack instead of bionic's 1 MB.
- **Clang.** The engine is now built with clang too, which found an
  ambiguous `P + Ref` overload in the decompiled rewrites' header. It is
  fixed with the same result as gcc's choice.
- **Two threads.** Android's events (touches, keys, the window coming and
  going) are answered at once on android_main's thread and queued. The game
  runs on its own thread and takes them when it pumps. Before, one thread
  did both, and a loading frame longer than five seconds got the app called
  "not responding". When the window goes, the game is asked to let go of its
  surface and waited for (2.5 s at most).
- **The log** can be shared (as text), copied, or saved to Downloads from
  the launcher, because Android 11+ hides `Android/data` from file managers.
- **x86_64** is packed beside arm64, for emulators on a PC
  (`ABIS="arm64-v8a x86_64" android/build-apk.sh`).
- **First run on a phone:** it starts and runs; the frame rate is very low.
- **Game controllers** are a DirectInput pad for the engine (`src/androidpad.inc`), as a wheel
  or pad is on Windows, so the game's control setup binds them: sticks as X/Y and Z/Rz, the
  triggers as Rx/Ry (resting at the top of the range, like pedals), the D-pad as POV 0 and
  buttons 12-15, A B X Y L1 R1 L2 R2 Select Start and the stick clicks as buttons 0-11. Their
  buttons are no longer sent as keyboard keys. The pads connected are asked from Android
  (InputDevice) each time the game looks; it looks when it starts, so a pad is connected first.
- **Touch, one finger:** a tap clicks; moving the finger turns the camera (the right button held
  while it moves, the game's own camera drag); held still for 0.35 s and then moved, it drags with
  the left button (sliders).
- **The on-screen keyboard** (four fingers) comes from a small text view in GameActivity that
  turns typed text into key events: NativeActivity's own view gave the keyboard nothing to type
  into, so `ANativeActivity_showSoftInput` showed nothing on current Android. The game's window no longer
  resizes when it opens (`adjustNothing`; it squashed the frame). Typed text goes in one key per
  character, and key changes are applied one per key per frame: the engine reads the keyboard
  once a frame and an on-screen key went down and up between two readings, so the name box
  stayed empty. Checked on the emulator: "b a b Backspace c" gives "bac". F12 on a hardware
  keyboard also toggles it (for testing); the log says when it opens and the first keys.
- **The picture:** the launcher's render size became "Correct aspect ratio" or "Stretched". The
  window is the screen's own size (at most 1080 high) and the frame is put in it with bars at the
  sides or over all of it (`stretch` on the engine's command line, on the PC too).
- **Where a phone's frame goes (2026-12-03).** With the render thread the GL work is 8-35 ms
  on the GL thread; the engine's own code is 7-14 ms a frame in menus, 23-60 ms driving in the city
  and 100-290 ms while the city streams in. A profile of the same city run on the PC: the main
  thread's biggest single item is `FilePool_OpenRead` (9%, and 92% of the loader thread), then the
  resource manager (queue pump, GC sweep, lookups ~10%) and the scene walk spread over many
  functions. Into the city the engine opens files 6,302 times (3,440 different ones: loose .scx
  meshes, script classes, cfgs, DDS textures; part.rpk alone ~400 times); on the phone's shared
  storage an open costs ~4 ms (0.1 ms in the app's own folder on the emulator). So: game files
  the engine closes are kept open for its next open of the same file (48 of them), "is it there"
  comes from the cached folder listings, the launcher can copy the game into the app folder, and
  `[perf]` gives the file calls per frame.
- **Buffer updates and the GL thread's parts.** The engine's buffer locks carry D3DLOCK_DISCARD
  and NOOVERWRITE; they are kept now (`lockOr`/`lockAnd` in ComInfo). A discarded buffer gets
  fresh storage before its update, so the GPU never has to finish with the old contents first.
  NOOVERWRITE updates can go through an unsynchronised mapping (`D3D9GL_BUF=map`); on the PC's
  driver that cost 2.9 ms a frame where plain updates cost nothing, so it is off by default.
  `[perf]` splits the GL thread into draws (state of it), buffer uploads, textures and presenting
  (which includes waiting for the display). The launcher's Advanced field passes such switches
  (`env=NAME=VALUE` in launch.cfg).
- **Shader programs kept between runs.** The demo's camera cuts were the big spikes: a frame
  with 32 draws spent 184 ms in "state", which is where a draw's program is compiled the first
  time it is needed, and the Mali compiler is slow. Programs are now stored as binaries
  (`glProgramBinary`, `SLRR_SHADER_CACHE`, on Android the app's private `files/shaders`) keyed
  by their two sources and the driver, and loaded in about a millisecond the next time. The
  emulator's translator does not take its binaries back (counted as "rejected"); Mali's does.
  `[perf]` gives new programs per span: compiled, from the cache, rejected, and their time.
- **Loading from a folder picked with Browse** went through Android's slow shared storage: a
  folder listing for every part of every path the engine opened or probed made frames of 30-60 s.
  Listings are cached now (see x86files.cpp); the menu loads in 5 s instead of 55.

## The renderer: a GL state cache and a render thread (2026-12-03)

How much of a frame is the renderer? Measured in the city at the player's
settings (PC, ~2200 draws a frame, 20 fps): the D3D9-on-GL layer took about
7 ms of the frame's ~48 ms, the GL driver itself about 3% of samples, and
the engine's own scene code (translated, or rewritten natively) the rest.
On the phone the layer was 15-40 ms a frame, so there it matters most.

- **State cache.** The layer sent every piece of GL state on every draw.
  It now remembers what it last gave GL and sends only what changed:
  program, VAO, textures per unit, sampler parameters, blend, depth,
  stencil, cull and offset blocks, colour mask, viewport, scissor, depth
  range, enabled attributes. It also remembers each program's last uniform
  values. Layouts are cached per FVF and declaration. `glForget()` drops
  the cache wherever state changes behind it (clears, blits, presenting).
  A desktop driver already filters repeated calls, so the PC gained
  nothing; the cache is for phones. `D3D9GL_NOGLCACHE` and
  `D3D9GL_NOUNICACHE` turn it off.
- **Render thread.** Each D3D call is now handled in two steps.
  *Recording*, on the engine's thread, reads what the call needs from the
  engine's memory and object table: argument blocks, UP-draw vertices, and
  textures and buffers changed since GL last had them (by their generation,
  or the span locked since). It turns them into a command. *Executing* does
  the GL work from the command alone. Without a render thread the two run
  back to back. With one (the default), a thread that owns the GL context
  executes a frame behind the engine, so the engine's next frame overlaps
  GL's work on this one. The host's presenting is queued behind the frame's
  draws. Calls whose answer the engine reads wait for GL (`syncCall`):
  creating or resetting the device, StretchRect and UpdateSurface (their
  readback), and occlusion results in deterministic runs. Elsewhere,
  `GetData` answers from the results GL has finished and says "not yet"
  (`S_FALSE`) otherwise. The engine's flare code asks again next frame, as
  it did with D3D9 drivers. The window coming and going on Android, and
  reading a frame back, run on the GL thread between batches.
  `SLRR_GL_THREAD=0`, a debugging trace (`D3D9GL_TRACE`, `D3D9GL_PICK`) or
  `SLRR_ENGINE_SMP` keep everything on the engine's thread.
- **Checked:** all 24 scripted runs have the same frame and state hashes
  with the render thread as without, and release screenshots are
  byte-identical. One mistake found that way: x86com keeps every object, so
  a surface released while still the render target must stay described.
- **Speed.** PC, Valo City at 800x600, every frame drawn: 79 fps in place,
  115 fps with the render thread. The engine thread's share of the GL work
  fell from 4-5 ms to 0.3 ms a frame. Menu (~800 draws): 210 fps → 346 fps.
  On the x86_64 emulator, the main thread's GL work in the same scene fell
  from 14.5 ms to 8.7 ms. The emulator's engine code is far slower than the
  PC's, so it says little about a phone.
- `[perf]` with the render thread gives the engine's code, recording ("D3D",
  with how many answers were waited for), handing the frame over, the GL
  thread's busy time and draws, and all waiting for GL.

## Valo City at the player's settings (2026-12-03, later)

- The benchmark now runs with the player's own options (`checks/save-user`:
  view range 2050, shadows 2 at 1024, particles 2.0, object detail amp 4,
  traffic 0.2; 1024x768 so the scripted clicks land): 25 fps, engine 39 ms,
  about 2,000 draws. The earlier benchmark (default options, 700 draws) had
  hidden this.
- The Windows host profile records call stacks (`SLRR_HOSTPROF_STACKS=1`;
  `tools/hostprof.py --incl`, `--under NAME`). A frame: rendering 71% (the
  occlusion sweep 14%, collecting objects 15%, building and submitting draws
  18%, bounds and LOD 8%), simulation about 20% (traffic 8%).
- **Decompiled rewrites need `-fwrapv -fno-strict-aliasing`.** Making the gh
  rewrites' memory access cheaper (no thread-local machine) changed how the
  compiler optimised them, and Valo City crashed while loading, every time,
  in a deterministic run too: the decompiled C has signed overflow that the
  optimiser may assume away. With the flags the deterministic run matches the
  old build frame for frame. All native sources get them.
- COM calls: a one-exchange lock instead of MinGW's std::mutex (about 4% of
  the engine thread), and a 16,384-entry object cache.
- First hand rewrite in the visibility pass: `occPopVisible` (0x518BF0, the
  occlusion buffer's heap pop and span test). 4.6 million calls checked, 0
  differences. Only 27% faster than the translation: the loop waits on
  memory (each heap entry's key is a cache miss), so translation overhead was
  not its cost.
- `checks/release_flags.txt` passes cmake options to the PC release build.
  Without the per-block crash ring (`-DSLRR_ENGINE_TRACE_PC=OFF`) the engine
  is about 1 ms a frame faster; kept on for crash reports.
- Engine time 39.4 → 36.5 ms at those settings.
- **The view range is the multiplier**: 2050 → 1000 takes the engine from
  36.5 to 22.3 ms (44 fps) with about the same number of draws. The growth is
  spread over everything (rendering +9 ms, traffic, animation events, the
  resource GC): the view range is the radius of the world the engine keeps
  alive and walks every frame.

## The engine thread's own time (2026-12-03)

The engine profile (`SLRR_PROFILE`) puts a sample on the last translated
block, so time in natives, the script VM, imports and the D3D layer lands on
whichever translated function called them: its top entries were mostly not
theirs. The host profile on Windows (`SLRR_HOSTPROF`, the unstripped exe from
`checks/getsym.sh`, RVAs plus 0x140000000 for `tools/hostprof.py`) shows the
engine thread by host function, translated ones included.

- **Engine timers.** Valo City keeps about 9,500 one-shot timers (parts
  falling off, object behaviours, scripts' `addTimer`), a handful due a tick,
  and `Engine_TickTimers` (a native) walked all of them: 11% of the engine
  thread, nearly all of it a cache miss a timer. The walk now compares in
  floats (the x87 sequence only for the compare whose register, condition
  codes and ax stay visible) and fetches the timers the last tick met
  sixteen ahead: 2.2%. `SLRR_TIMER_STATS=1` prints the list per 600 ticks.
  Checked: 19,672 calls at 0 differences (`SLRR_VERIFY`), and all 24
  scripted runs hash as before.
- **The renderer's collect walk** fetches the objects of the last frame's
  walk eight ahead (4.4% → 3%).
- **COM calls**: a small cache in front of the object table; the check's
  thread-local read is gone from builds that cannot check.
- **Win32 calls** (about 1,700 a frame, mostly the performance counter):
  each import slot goes straight to the handler that answered it first.
  `SLRR_IMPORTPROF=1` gives calls and time per import at exit; the `[perf]`
  line counts them.
- Tried and dropped: warming the resource GC's lists. Its time is the work
  done per unused resource (a virtual call each), not the cache.
- PC, Valo City, every frame drawn: engine 7.6-8.3 ms → 7.1-7.5 ms.
- **Android**: the engine thread goes to the fastest cores (highest top
  clock), the GL thread to the two fastest kinds (`SLRR_AFFINITY=0`: left
  to the scheduler). The engine thread is profiled all the time (a signal a
  millisecond); every 30 s the log gets `[hostprof]` lines, offsets into
  `libslrr_vm.so` mapped with the unstripped library of the same build
  (`SLRR_HOSTPROF=0`: off).

## A crash, force feedback and loading (2026-12-09)

- **The crash in play** (in `TouchResNode`, on a node already freed, through
  the chassis camera binding 0x448F20) follows a change of the object detail
  slider while driving. Writing the new value mid-game (`SLRR_POKE`) crashes
  every time, deterministic or not, with the rewrites turned off and with
  freed memory never reused: the original engine does this. A detail change
  in the options now takes effect at the next loading screen (the log says
  `[config] object detail X from the next loading screen`).
- **Force feedback**: an effect update that names no axes now keeps the
  axes the effect was made with (DirectInput refused it with E_INVALIDARG,
  so nothing was felt). A refusal is logged with the effect's name, flags,
  axes, directions and envelope: `[input] force feedback change refused`.
  Untested on a wheel yet.
- **The emulated force feedback slider** is the game's self-centring for
  devices without force feedback: it bends the steering axis value itself
  (Input_Device_tickAxes 0x54DBE0, strength × 1e-6). With a real wheel it
  fights the wheel's own effects; keep it at 0 there.
- **Loading**: Valo City at the player's settings spends about 36 s in
  background loading in every build of the last two weeks; the loader
  already gets 8 ms slices to the main thread's 4 while a loading screen is
  up. Not slower than before; the view range (2050) decides how much loads.

## Mods, a crash at object detail 0.02, rumble (2026-12-09, later)

- **Progressive JPEGs crashed the texture loader.** D3DX's libjpeg is built
  with a register convention inside: `smoothing_ok` (0x5C2D40) takes the
  cinfo in ebx from its caller. The decompiled native of its caller,
  `start_output_pass` (gh_5c34f0), never set ebx, so the first progressive
  JPEG (a mod's rim texture, `Aixam_rims/Textures/Chrome.jpg`; no stock
  texture is progressive) read address 0xE0 and the game died, on the phone
  and on the PC alike. Sixteen decompiled natives called a function that reads
  a register its caller sets (`unaff_EBX`, `unaff_ESI`, `unaff_EDI`,
  `unaff_EBP` in Ghidra's output); all sixteen run translated again and
  `tools/ghidra2native.py` refuses such a function from now on.
- **Mods with "missing" dependencies (corrected 2026-12-10).** A car's
  `.rpk` lists dependency packs, but the list is not a requirement. An earlier
  version of this entry said the Lancer and the R34 cannot work without their
  listed packs. That was wrong and untested; the cars work in the original
  game. The Lancer lists 17 engine packs, but its script uses only the stock
  `Einvagen_Duhen_Ishima_Focer`. The R34 checks
  `File.exists("parts\\engines\\nissan_engine_pack.rpk")` and falls back to
  the stock `Baiern_Emer`. A mod car that fails in the port is a port
  defect.
- **A crash in the original game at object detail 0.02**: Valo City,
  deterministic run, frame ~4150, the old exe and the plain translation
  alike: a script's `GameRef.getInfo` (0x47DDF0) on a part whose resource has
  been freed (vtable 0) calls through it. `src/native/guards.cpp` checks the
  part's resources are objects (a pointer past 64 KB, a vtable in the exe's
  image) and answers 0 otherwise, as for a part not loaded; the log says
  `[guard] GameRef.getInfo: ...`. The run now goes to the end.
- **Native `Renderer::release` (0x511E60) and `Light::touches` (0x509110)**:
  2.9 million and 2.1 million calls checked, 0 differences; Valo City hashes
  the same frame for frame.
- **Rumble on Android**: a pad that can vibrate is offered with force feedback
  on X, so the engine makes its effects; every 20 ms its spring update (offset:
  the steering force, coefficient: its size times FFB strength) becomes the
  strong motor (load above a third) and the weak one (quick changes). Through
  `InputDevice`'s `VibratorManager` (Android 12 and later) or its `Vibrator`.
  `SLRR_RUMBLE` scales it (0 off).

## The city's props drawn by the host (2026-12-10)

`SLRR_CITY=1` takes Valo City's static props out of the engine's scene walk:
trees, benches, bins, signs, billboards and buildings' facades, plus the
street lamps by day. The host draws them on the GL thread with its own
readers. It is off by default.

- **What is built.** `src/cityprops.cpp` reads a map pack's placements
  (`src/map.cpp`), their object definitions and meshes (`src/objlib.cpp`,
  `src/scx.cpp`) on a background thread, in about 1 s for both packs:
  - city2.rpk: 15,653 placements -> 19,787 instances of 123 meshes;
  - city.rpk: 10,168 -> 13,883 of 121.

  Instances go into a 64 m grid and are drawn instanced
  (`glDrawElementsInstanced`). They use the engine's camera, fog, sun and
  alpha reference, and are culled by the frustum and the engine's own detail
  formula (0x513CC0).
- **Where it goes in.** `GfxCamera_SetupFrame` (0x50E9E0, which walks the
  scene) and `GfxCamera_DrawScene` (0x50EBA0) run behind pass entries.
  - Only the frame's first camera is the world's. The minimap draws the same
    city at a hundredth of the size, with the same renderer, and keeps the
    engine's props.
  - The props go in before the scene's first blended or screen-space draw
    into the back buffer.
- **Which props are the host's: by map node, exactly.**
  - `map.cpp` ties every placement to the map node whose body holds its RSD
    text (25,821 of 25,821). The engine's scene node for it has the same id,
    with the pack's own index in the high half.
  - A node can hold several placements (a traffic-light pole and its lens, a
    bin and its lid), and skipping a node skips the nodes under it. So a node
    is the host's only as far as every placement in it and under it is.
  - A placement is the host's if its object is static meshes only.
  - Street lamps carry a light (a render slot with no mesh). They are the
    host's by day and the engine's at night, when their lights and glows are
    on. Night follows the schedule's fog colour (luminance below 0.30, 19:00
    to 08:00); the sun stays too bright at night.
  - Traffic-light lenses (the traffic logic lights them), objects without a
    definition the host reads (gametype 000204d3, the parked cars) and nodes
    holding no placement (the map's own geometry) stay with the engine whole.
- **Defects found on the way.** These were found with `SLRR_CITY_OVERLAY=1`
  (the host's props tinted red over the engine's) and `D3D9GL_CITYLOOK`:
  1. The engine hands D3D its world in **units of 10 cm**. The view matrix's
     translation is exactly ten times the eye in metres (6577 against 657.7),
     and 0x510FC0 sets the eye as `r+0x2C4 * 0.1`. The props, built in
     metres, came out shrunk towards the camera. That was the "trees too
     small" of the first screenshots.
  2. The first city draw of a frame went into the 1024x1024 shadow render
     target: the draw that triggered it had not bound the back buffer yet.
  3. The interface's cameras re-armed the draw, so the props also went into
     the minimap.
  4. Matching the engine's nodes to the host's props by position failed for
     about a quarter of them. A scene node's position is not its parts'
     position (bushes came out 0.1–0.5 m off). Hence the node ids.
  5. Some of the scene's draws switch fog off, so fog (and with it night) is
     taken per frame.
- **Measured** (`city_script`, the player's settings, deterministic, same
  build):
  - engine 37 ms -> 23.5 ms a frame (26 -> 41 fps), GL thread 1.7 ms;
  - 2,100 props and 345 k triangles drawn a frame;
  - about 300 MB less engine memory in the city, because the skipped props'
    resources are never loaded.
  - (An earlier 11.6 ms came from also skipping the map's own geometry nodes.
    That was wrong.)
- **Not the same as the engine yet**:
  - only the highest level of detail is drawn;
  - the lottery (which variant of a sign or facade stands where) uses the
    host's own seed, so some signs differ;
  - no occlusion: distant buildings behind others are drawn;
  - a prop knocked over is not handled (untested): the host would keep
    drawing it where it stood;
  - the engine's game state is no longer frame-identical to a run without
    it, since resources load in a different order.

## Street racers streamed around the player (2026-12-10)

`game/sl/Scripts/game/Valocity.class` (over `SLRR\sl\Scripts\game\`; the
original is in `backup\Valocity_original.class`). Source and numbers in
`game/README.md`.

- open-SL's `sources/sl/Scripts/game/src/Valocity.java` (SLRR 2.2.1 MWM)
  compiles to the shipped class **byte for byte** with the host compiler,
  once the packs its resource literals name exist. So the change is made to
  the authors' own source, not to a decompilation.
- The shipped `Valocity.enter` rolls each of the 60 street racers with
  `Math.random() > 0.2`, so about 48 are out. It builds a car for every one
  at once (`create_native`, parked 10 km under the map) and hands it to the
  traffic. The traffic brings it into play near the player (`car_add`) and
  takes it away (`car_rem`), but every car exists, and is simulated, the
  whole time: 8 ms a frame and 35 MB.
- Now the roll is the same, but at most 6 racers have a car. Each joins the
  traffic at a crossing 150–400 m from the player. One unseen for 30 s is
  removed and another racer of the day comes in, at most one a second. A
  racer being raced, or out of the traffic, is never removed. Its car loads
  through the engine's background loader: no stall.
- Measured over the 4,800-frame drive with the player's save:
  - the shipped script crashes at frame ~3750;
  - the streamed racers run to the end, at 42 ms a frame late in the drive;
  - with `SLRR_CITY=1` as well: 17.5 ms and 470 MB.
- **Lead on the random crash.** The shipped run's crash is the one already
  reproduced (`dr0`): `Chassis_camBindBones` binding to a stale render
  reference. City's `car_add` handler gives each racer's car a driver figure
  through a `RenderRef` held only in a local (`"botfigura-corpse"`, then
  `corpse 0 <id>`), so nothing keeps it alive while the car still points at
  it. Not proven: with fewer racers in play the timing simply changes. Next
  step: keep that RenderRef on the Bot, in City.java, which compiles from
  open-SL the same way.
- `SLRR_SCRIPT_LOG=1` prints the scripts' `System.log`. The release exe's log
  stream (0x54BED0) only takes and gives back its semaphore, so the scripts'
  own diagnostics never reached any file.

## A wheel's steering axis turned over while binding it; the missing pointer (2026-12-10, evening)

- **Steering did nothing after binding (PXN V10 Pro).** The host turns over
  axes that rest at the bottom of their range, because the engine expects
  released pedals at the top (`x86dinput.cpp`, `flipAxes`). It waited for an
  axis to reach either end before judging it. A steering axis rests in the
  middle, so it was judged the first time it was turned fully left (while
  the player bound it) and turned over. The log said so:
  `axis X moves (32767 -> 31733)`, then
  `axis X rests at the bottom of its range: turned over`. Now each axis is
  judged once, at its first value other than DirectInput's 32767
  placeholder: at the bottom it is a pedal and is turned over; anywhere else
  it is left alone for good. Bindings made with the old build should be made
  again.
- **The PXN refused every spring change** (`E_INVALIDARG`, 80070057). The
  engine sends offset, coefficients and direction together, and this wheel
  takes no direction on a spring. A refused change now goes again without
  it (a one-axis condition's direction means nothing), and the effect keeps
  to that.
- **No pointer anywhere** (menus too, windowed too, while clicks landed). The
  engine leaves the pointer to Windows: its `SysCursor` option, which the
  game's Config always has on and never saves, means it draws no cursor of
  its own and only calls `ShowCursor`/`SetCursor` (stubs here). The host
  window used the class arrow, so the cause is not known. The window now
  sets the arrow over the picture itself (WM_SETCURSOR) and brings the
  display count back to 0 when it opens, is activated and every 1800 frames.
  The log says what Windows reports: `[window] pointer (...)`, with the
  display count, showing or not, and whether Windows suppresses it after
  touch or pen input.
- **Still no pointer in full screen.** The log then showed Windows reporting
  the pointer shown (display count 0, the arrow) while the player saw none,
  and only in full screen. Our full screen is a borderless window covering
  the monitor, and the GL driver then puts the picture over the arrow. Now
  the host draws the pointer itself in full screen
  (`d3d9gl::drawPointer`: Windows' 12x19 arrow, scaled with the screen,
  drawn with scissored clears after the frame is blitted) at the mouse as it
  is when the frame goes out, and blanks Windows' arrow there. Both follow
  the game's own `ShowCursor`, which the host now counts instead of
  ignoring: the game hides its pointer while driving, so the arrow goes
  away in a window too.
- **"No FFB, just centering"** after the spring changes went through. The
  engine's FFB is a spring and nothing else: its centre follows the car's
  direction of travel, and its strength is clamped to on/off
  (`claude/force-feedback.md`). A wheel that ignores a spring's offset
  would be left with pure centring. The host now logs the spring the engine
  asks for every 2 s while driving (`[input] spring: pulled to ...`), to
  tell the two apart.

## Steering for a wheel: the car's own ratio, a soft lock, force from the tyres (2026-12-10, night)

Delo asked for the steering to be rewritten for wheels, in the engine:
real steering ratio, soft lock, force feedback from the tyres (and steering
help, see below). docs/steering.md has the whole of it.

- The original maps the player's whole wheel travel linearly onto the car's
  lock (0.65 rad of road wheel on every stock car), and plays force feedback
  as a DirectInput spring whose stiffness cannot exceed full force over the
  wheel's half-travel: on a 900 deg wheel, full lock at 450 deg and a weak pull
  near the centre. That is the "just centering" Delo felt.
- `tools/lift.py` gained instruction patches (`tools/lift_patches.txt`, read by
  lift.py itself: `x86::patchHit` runs before the instruction with the
  registers as they are). The one patch, 0x44E75B, is where the car step
  stores the steering input: for the player's car the host puts in the wheel's
  angle divided by the car's cockpit half-angle ([type+0xA10]), read from the
  device, clamped to the lock.
- `Input_setLogicalAxisForce` (0x54D7F0) is wrapped (`steerAxisForce`, then the
  decompiled one): it gives the centre and the unclamped strength each step and
  says which car is the player's.
- x86dinput plays a constant force at every reading of the wheel, from the
  front slip (where the wheel is now against the engine's centre) times the
  clamped strength, plus the soft lock past the car's lock; the engine's spring
  is sent at nothing and its damper set from steering.cfg. A runaway guard
  turns the force over if it ever drives the wheel on past the lock.
- Deterministic runs (keyboard) are untouched: the host maps the wheel only
  after learning, while driving, that the engine's input follows the wheel.
- Steering help is left as Delo decided in the steering-help work (every
  device, its own slider; claude/steering-help.md): with a wheel, 0 gives a
  true 1:1.
- Not felt on a wheel yet; the direction of the constant force is the
  device's own convention (logged, `ffb_invert`).
- First drives (PXN V10): no force at all, because the PXN calls itself a
  joystick (fixed: the wheel is the device the game owns for force feedback,
  and the host makes its own constant force and damper on X alone). Then the
  force pushed away from the centre: the engine's strength is the negative of
  the spring stiffness it plays (strength -1.3, spring +10000), now used as
  -strength; and the automatic flip undid Delo's `ffb_invert 1` when he turned
  through the soft lock, so it only warns now. (I first concluded the PXN follows DirectInput's
  convention; the menu measurement below shows it does the opposite, which is
  what Delo had set by hand: `ffb_invert 1`.)
- Then "incredibly aggressive oscillations": the force was updated only when
  the engine read the wheel (once a frame), too slow for a stiff spring made in
  software; and `ffb_invert` was back at 1 (pushing away). A thread of its own
  now reads the wheel and updates the force every 2 ms; defaults softened
  (full force at 8 deg of front slip, damper 0.3). The spring log now says what
  is sent (zero while the host's force plays), not only what the engine asks.
- `ffb_invert auto` (the default): the force's direction measured with two
  small nudges in the menus, where nothing else pulls on the wheel (Delo
  preferred the menus to the start of a drive: the same conditions every time).
  First run on the PXN V10: a positive magnitude turned the wheel the other way
  from DirectInput's convention (moves +0.035 / -0.015), so it plays turned
  over; the force thread reads the wheel ~380 times a second.

## Pre-release fixes from Delo's list (2026-12-16)

- **Exit gives the display back.** Exit game (and every other way out) left the
  desktop darker until the graphics driver was reset (HDR, full screen): the
  process ended with the GL context alive. `releaseForExit` (enginehost.cpp,
  called from `engineExitDump`) now deletes the context on the GL thread (2 s
  limit), hides the window and resets the display mode; the wheel's forces are
  stopped and reset (`JoyProvider::shutdown`).
- **No console window.** The Windows exe is a GUI program (`-mwindows`).
  Started with no arguments it plays the game in its own folder (or ..\SLRR),
  with SLRR_CITY on, and writes its own log (`slrr3.log` beside it, or
  `logs\engine.log` in the project) when nothing redirects its output
  (`src/winlaunch.cpp`). The runner's redirected runs are unchanged.
- **Alt+F4** closes the game (WM_SYSKEYDOWN went to the game; Windows never
  saw it).
- **Options and career saved.** The options were written only by Config's
  finalizer at EXIT GAME; the career only before Track Select. Game scripts now
  save both at every scene change and the options when the dialog closes
  (`game/README.md`).
- **GPS grey squares.** The install's frontend.rpk asks for Player_icon.png,
  Police_icon.png, Status_back.png, GPS_Dialog.png, GPS_FrameRaceSetup.png,
  symbol_damage.png and OpeningPic.dds, and ships only their .ptx; the engine
  bound its 4x4 half-grey default texture (0x4B978A, material setup 0x4C02C0).
  A missing .png/.dds with a .ptx beside it is now served from a stand-in
  decoded from the .ptx (`%TEMP%\slrr3-textures`). The GPS shows the car and
  police icons; the status bar has its texture.

- **Shocks, springs, the driver and the walkers (#2, #6, #7): bone names cut
  short.** The mesh loader (0x501DC0, `.bon`) and the skeleton loader
  (0x531E90, `.skl`) strip each bone name line's CR LF by cutting two
  characters. Every `.bon` and `.skl` in this install ends its lines in LF
  alone, so each name lost its last letter (`bone00`/`bone01` -> `bone0`,
  `Bip01 Spine` -> `Bip01 Spin`), no bone found its node (0x541FE0 matches
  them by name), and 0x528FE0 filled the palette with the root's matrix or the
  identity: both ends of a shock on the body, the driver's bones without his
  position (drawn at the map's origin on PC, T-posed on the phone), the walkers'
  legs still. Found by tracing the palette from `meshPrepare` back to the name
  match (`SLRR_PALETTE_TRACE`, `D3D9GL_TRACE_VS`). The host serves such a file
  with CRLF from a cached copy (`crlfStandIn`, x86files.cpp); shock ends now
  get different matrices and the driver's bones carry his position. Confirmed
  on the phone (Delo, 0.20): the animations work.
- **Repaint (#8)**: works on the phone with 0.20 (decals still to be tested).
- **The wrong Slrr_GI.exe** is now said in the log (size and FNV-1a hash of the
  one the code was translated from), for players patching their own copy.
- **Android had no cache folder.** The made files (textures from a `.ptx`, the
  CRLF bone files) went to `/tmp`, which Android does not have: none were made
  there. `TMPDIR` is now the app's own folder (0.20).
- **Valo house (#1), PC only**: the host's city props are the suspect (the
  phone never draws them). Off when the exe starts itself; `PLAY-city.bat`
  keeps them for comparing.
- **Catalog hit boxes (#9), phone**: reproduced as fine on PC at the phone's
  848x480; the phone's taps land about 5% right of the finger, consistent with
  the window starting 64 px in (camera cut-out) while touches are measured from
  the panel. 0.20 lays the window over the cut-out from the start and logs
  `[touch]` lines. Confirmed on the phone (Delo, 0.20): the window is now the
  whole 1600x720 panel (content rect 64..1518 inside it, the cut-out and the
  navigation side), touches and picture measured from the same edge, the
  catalog hits where the finger is.

## Open

- **Frame rate**: the `[perf]` line in the log (every 5 s) splits each
  frame into engine code, the D3D-on-GL layer, waiting for the loader and
  presenting. `SLRR_PROFILE` (engine functions) and `SLRR_HOSTPROF` (host
  functions, Linux) show where the engine time goes; the profile is now
  flat, the top function at about 5%.
- **The 4 GB limit**: the engine is 32-bit code; its pointers are 32 bits
  wide, so its own data lives in one 4 GB space (the original had 2 GB). The
  x64 host cannot widen that without changing every structure the engine
  uses. What it does give: GPU resources, the host's buffers and the sound
  mixer live outside those 4 GB, and the whole 4 GB is the engine's (no
  Windows DLLs inside it).
- **The dark arc on the ground** at the car dealer (likely the projected car
  shadow): BORDER texture addressing is now done properly; to be checked.
- D3D9 calls not yet seen in use: StretchRect, UpdateSurface, ColorFill, the
  hardware cursor, `def` constants in shaders.
- Android: frame rate and memory of the engine route on a real phone.
- Force feedback: felt on the wheel while driving (updates no longer refused; untested on a wheel).

## 2026-12-16 — No car in the garage, the catalog car, the car dealer

The career autosave added to `GameLogic.changeActiveSection` (bug #13) ran after
the new scene's `enter`. `GameLogic.save` does `carlot.lockPlayerCar()` (the car
into the car lot: `setParent(carlot.map)`, moved to its slot) and
`releasePlayerCar()` (back out, `setParent(player)`, a queued `start`), so the
car the garage had just placed left the scene: the garage showed none (camera
on an empty lift), a car bought in the catalog did not appear, and the car
dealer was entered without the car. The game itself only autosaves where the
car is in no scene (garage → car lot / main menu), and City re-parents the car
after its own autosaves. Now the career is saved only after entering the map
selector, the car lot or the main menu; options still at every change.
Saving between `exit` and `enter` instead crashed in `Vehicle.save` on loading a
career (main menu → garage). Checked with the user's Delo career (tpl-rich):
their Einvagen shows in the garage, a SunStrip chassis bought in the catalog
shows, the car dealer loads with the car (S541, S542).

## 2026-12-16 — City loading: 16.8 s -> 4.8 s

The Windows host profiler now samples the engine's other threads too (`FILE.workers`).
Measured on the city entry (profL flow, `tpl-rich`): 760 frames of background loading,
16.8 s. Experiments: letting the workers run until they block at each frame (no change),
pumping the resource queue again within the frame (no change), all engine threads at once
(`SLRR_ENGINE_SMP=1`, unsafe: 330 frames, 8.7 s), and the main thread's time slice while
loading. The last one is it: the main thread kept the CPU for 4 ms slices building frames
under the loading screen, and the file reader / loader, whose work is a chain of short
steps, got in only a few times a frame. With the loading screen up (busy flag and
[0x640920]) the main thread now yields to a waiting worker after 0.1 ms:

| main slice | frames | city load |
|---|---|---|
| 4 ms (before) | 760 | 16.8 s |
| 1 ms | > 400 | (not finished by frame 2400) |
| 0.3 ms | 136 | 6.7 s |
| 0.1 ms (now) | 86 | 4.8-5.5 s |

Streaming while driving keeps the old slices (frames stay smooth).

## 2026-12-16 — Paint: only the first stroke took

Delo: after painting a part, another colour on it did nothing (scrolling the can list
sometimes helped). The paint mode makes a new 256x256 render-target texture for every
stroke (StretchRect part -> target, a TFACTOR quad, StretchRect back). Framebuffers are
cached by the GL texture name; a released texture's name is handed to the next texture GL
makes, and the cached framebuffer still held the deleted texture, so from the second stroke
on the quad went into a texture nobody read. Releasing a texture now deletes its cached
framebuffers. Checked: the chassis painted white, then black, then grey (S578). Decals go
through the same render targets. (Test note: in a scripted run only recorded frames draw;
paint needs `SLRR_DRAW_ALL=1`, or the stroke's draw is skipped.) New diagnostics:
`D3D9GL_RTDRAWLOG` (a draw into a texture, its GL state and the pixel it left),
`D3D9GL_TRACE_RTTEX`, `X86_COM_TRACE_ARM` (the COM trace from the first StretchRect).

## 2026-12-16 — Decals: fixed

Symptom: a decal showed under the cursor and the sticker count went down, but nothing was
left once the cursor left the part. Three host faults, found one behind the other:
- `GetLevelDesc` said every texture was D3DPOOL_MANAGED. The stamp (0x4F2800, renderer vtbl
  +0x1F4, from 0x5294C0) only draws into a default-pool texture (its render-target copy of
  the part's skin) and returned at once. Textures now keep the usage and pool they were made
  with; a texture surface's `GetDesc` reports its texture's.
- With the pools right, D3DX copied the skin into the render target by locking both
  surfaces: a lock Direct3D 9 refuses for a default-pool texture that is not dynamic, and
  here it wrote memory GL never reads (the door went black under the decal). Such a lock now
  fails as in Direct3D, and D3DX takes UpdateSurface, which reaches GL.
- The way back is a StretchRect from the render target into a plain lockable surface, then a
  lock and a copy into the skin; GL never copied into a plain surface. It now reads the
  pixels back into that surface's memory.
Checked on the Delo career copy (S598): a Holley sticker on each door stays after the cursor
leaves; whole-part paint, the catalog's car view and the city still right (S599).
Resolution: the skins are the car's own 256x256 textures and the paint mode works at that
size (the saved skin JPEGs are 256 too); sharper decals need bigger skins, a separate job.

(The search notes below were written before the fix.)

## 2026-12-16 — Decals: open (where the search stands)

Symptom (PC, Delo career copy, a Holley set from the catalog): the decal shows under the
cursor and the sticker count goes down on a click, but once the cursor leaves the part
nothing is left. What is known:
- `Painter.doPaint` (0x482960) picks the part and queues `bigdecal ...` to the vehicle;
  GameRef_voidEvent_parse (0x458c00) passes `decal ...` to the vehicle and every part;
  0x46dac0 builds the projection and queues a job with FUN_004fd820 on the GfxEngine
  ([0x6187b0]+0x7c). The render function (0x50ed20) runs the jobs: 0x4fd990 (preview,
  per frame) and 0x4fda60 (permanent, then the job is deleted), through vtbl +0x20 / +0x1c
  of the mesh's painter object.
- On entering a part the engine makes one 256x256 render-target texture per car texture
  (CreateTexture usage 1, pool 0) and StretchRects each part texture into it; while the
  cursor is on the car the car is drawn with these copies; on leaving, each copy is
  StretchRected back into its part texture.
- In none of the runs did a draw go into those copies (D3D9GL_RTLOG=2: every
  SetRenderTarget was the 1024x1024 shadow target 0x10372ae0; no LockRect, no
  GetRenderTargetData, no warning). Dumped at the copy back (D3D9GL_RTDUMP) they hold the
  original paint: the stamp never reaches them, and the copy back restores the car
  without it.
- The renderer's texture-paint methods are vtbl entries of 0x5f1550: +0x178 0x4bd910,
  +0x17c 0x4bd9b0 (current target -> texture, StretchRect without rectangles),
  +0x180 0x4bda50 (a texture as a screen quad), +0x184 0x4be050 (a 4-tap filter with a
  pixel shader: the host ignores pixel shaders), +0x190 0x4be2b0 (fill: whole-part paint,
  works), +0x194 0x4be540, +0x198 0x4be780 / +0x19c 0x4be7b0 (set / restore the target).
  Next: which painter vtbl +0x1c the permanent job calls, and why it does not reach
  +0x198 on the copy (a condition in the translated path, or the stamp drawn another way).
- Scripted tests need `SLRR_DRAW_ALL=1` (otherwise unrecorded frames do not draw), and a
  `move` onto the part before the click (the hover is what starts the stamp).

## 2026-12-17 — Paint mode: three more

- **A line of the old colour along two edges** (seen in Copy part paint): the whole-part
  fill (0x4BE2B0) is a pre-transformed quad from (0,0) to (w-1,h-1); by the fill rule the
  last column and row are not covered. Such a quad over a texture target is now drawn to
  (w,h) (d3d9gl drawUP).
- **The paint buttons stayed over the mechanic's** after Copy part paint: MWM's
  `Painter.changeMode` shows `paintGroup` on entering MODE_COPY and hides only `copyGroup`
  on leaving it. `tools/patch_painter.py` inserts the missing `osd.hideGroup(paintGroup)`
  into the shipped class (7 tree nodes, the jumps across them moved);
  `game/sl/Scripts/game/Painter.class` is the result. Checked: Copy -> Install/Remove parts
  leaves only the mechanic's buttons (S605).
- **A grey square for "Paint whole parts"**: frontend.rpk names the icon
  `paint_spraypart_icon.pyx` (shipped typo; the file is .ptx and the loader goes by the
  extension). frontend.rpk is served from a cached copy with the name put right (S608).
- The brush (spray) paints in the scripted test on the doors (S602) since the decal fixes:
  it goes through the same stamp.

## 2026-12-17 — Paint resolution 1024

A part's paint is a texture of its own, saved with the career as a 256x256 JPEG beside the car
(`PlayerCar0.1`, `.2`, ...) and loaded back at that size. The engine takes the paint size from
that texture everywhere — the whole-part fill, the decal projection, the work copy, the JPEG it
saves — so the resolution is the skin's own. Checked by hand first (the template's skins made
1024: fills full size, decals in the same places and sharper, saved back at 1024), then in the
host: a skin read from the save folder, square, a power of two and smaller than
`SLRR_PAINT_RES` (default 1024; 512, 2048, or 0 for off) is served scaled up (bilinear) as a PNG
from a copy in the cache folder (x86files `skinStandIn`). Once the game saves, the skins are
1024 JPEGs of its own. The first garage after it costs about a second (14 skins made once).

Not changed: a part never painted before starts from its data texture's size until the career
is saved and loaded again. The MWM / Steam 2.3.1 scripts (Paint Booth Enhancement) set no
resolution; it is the engine's.

`X86_COM_TRACE_STACK=N` was added on the way (code addresses on the stack of a traced call); the
translated code keeps none there, so it shows nothing yet.

## 2026-12-17 — Sound: 64 voices, music, OGG/MP3/WAV

- **4 sounds at once.** The engine plays at most (free 3D hardware buffers, if it uses 3D
  hardware) + (free mixing hardware buffers, if it uses that), and 4 when both are 0
  (`Sfx_HwVoiceBudget` 0x559DD0, from DSCAPS at 0x77C980). Every card since Vista reports 0,
  and the host's GetCaps did too. It now reports `SLRR_SOUND_VOICES` (default 64, the size of
  the engine's voice table) mixing buffers and no 3D hardware, so positional sound stays the
  engine's own. Measured at the car dealer: 7 at once with 64, capped at 4 with 4.
- **The mixer** interpolates between frames (it took the nearest: pitched engine samples were
  gritty).
- **Music never played.** The player (0x559ED0) streams a `.wav` with mmio and a `.mp3`
  through a decoder of its own, both refilled by a 50 ms `timeSetEvent` callback (fptc,
  0x55AD10). mmioOpenA said no and the timer was never called. Now: mmio (open, descend,
  ascend, read, seek, get/advance/set info) on the host's files, and each timer a host
  thread that calls the callback holding the CPU. Checked with a dump of the mix: the menu
  plays the test song from 2 s until the scene changes.
- **The music volume**: the player sets its buffer's volume from a stray value (0x646F6D20)
  that DirectSound refuses (above 0); taken as given it was far over full scale. Volume, pan
  and frequency out of range are refused now, as DirectSound does.
- **Formats**: a sound file the engine opens that is OGG or MP3, or a WAV it cannot read
  (24/32-bit, float, extensible, more channels), is served as 16-bit PCM WAV from the cache
  (`audioToWav16`); a missing `.wav` is taken from an `.ogg`/`.mp3` of that name; a music
  folder lists `.ogg`/`.mp3` as `name.ogg.wav`. Checked: menu click sound as OGG, MP3 and
  32-bit float WAV; menu music as OGG, MP3 and 24-bit WAV, each at its level.
- `--engine` options from an `@file`: `wav`, `fps`, `frames`, `record`, `every` read their
  value from argv instead of the options (a crash at start).

## 2026-12-31 — Renderer pass 1, surface leak, city textures: checked on the PC

Four patches from the renderer chat (state tracking in d3d9gl, the icall fast path, one surface
object per texture level, the city's DXT blocks uploaded as they are) applied together on 0.23 and
run on the PC (RTX 3060, the runner), against the 0.23 exe on the same drive (`drive_script.args`,
a new career into Valo City, every frame drawn):

- The drive runs to the end, no crash.
- GL thread state work per frame: 0.3-0.4 ms -> 0.1 ms; the GL thread busy 0.5-0.9 -> 0.5-0.7 ms.
  Frames per second the same: on the PC the engine code is the limit (as expected).
- The city's textures on the card: 180 + 150 textures in 10.6 + 9.0 MB (they were uploaded as
  RGBA8, about 104 MB).
- The frame before driving: 2.2 % of pixels differ (by more than 8 of 255); later frames differ
  because the car is somewhere else.
- Paint (whole part) and decals (catalog, two doors): the same pictures as 0.23 (decal shot: no
  pixel more than 3 apart).

Not checked here: headlights at night, mirrors, fog, the HUD after a change of resolution, a long
session (the leak's effect), and phones. `tools/tufa_decompile.py` (the decompiler) came with it;
`&=` and `^=` are selectors 44 and 45 (none of `game/`'s scripts use them). `src/vm.cpp` (the
host VM, not the engine) still reads compound assignment as 55 - operator, which these two and
`|=` do not follow.

## 2026-12-31 — Where the engine's time goes now, and thread-local off the engine's path

Profile (`SLRR_HOSTPROF_STACKS=1`, RTX 3060 PC, the player's options in `checks/save-user`, every
frame drawn, `SLRR_CITY=1`): 33-78 fps, engine code 12-29 ms a frame, the GL thread about 2 ms.
Shares including callees: presenting the frame (0x4FCA30) 52 %, of it the scene walk 21 %, building
and submitting draws 16 %; the simulated frame (0x428450) 21 %, of it physics 14 %; animation and
queued events (0x426FD0) 13 %; the resource manager (0x537B40, part of presenting) 12 %, of it its garbage sweep
(0x537ED0) 4.6 %; traffic (0x463AC0) 10 %; scripts (0x420FF0) 7 %. `rendererRelease` is 6 %, nearly
all of it visits to nodes that hold nothing.

- **`__emutls_get_address` was 5 %**: the gh rewrites kept the running machine in two thread_local
  variables, and MinGW (like Android below 10) makes a function call of each access. Only the
  thread holding the CPU lock runs engine code, so they are plain globals now, saved and restored
  where the lock changes hands (x86threads.cpp). `SLRR_ENGINE_SMP` is gone with it.
- Checked: deterministic drives of 4,800 frames, `SLRR_CITY=0`: the engine's memory hashes the same
  at every 100th frame, old build and new. With `SLRR_CITY=1` a deterministic run does not repeat
  itself, the old build either (from the city's loading on: the native city is built on a thread of
  its own), so equivalence checks need `SLRR_CITY=0`.
- Speed, two runs each: the drive's first part in the city takes 4-10 % less time (22.8 s -> 20.5 and
  21.8 s). Later parts depend on which cars are out.

## 2026-12-31 — Less work a frame

- **The object budget.** The engine keeps at most 1,000 object instances loaded
  (`cfg_mem_instance_max`, 0x618D5C); above it the resource sweep (0x537ED0) unloads old ones, up to
  17 a frame. Valo City at a long view range needs 20,000 to 50,000, so the sweep went through all of
  them every frame for good, unloading objects that were then loaded again. Now 60,000 (freed down to
  45,000), 20,000 on Android; `SLRR_OBJECT_BUDGET=N`, 0 for the game's own.
- **The sweep** runs every 8th frame while every kind of resource is under its budget (it acts on
  ages of 8 and 32 frames), every frame over it or when forced.
- **`rendererRelease`**: the children of an object released less than 16 frames ago, and holding no
  record, are not visited again (99.6 % of the visits found nothing).
- Measured (three pairs of deterministic runs, the player's options, frames 2500-4600, engine thread
  samples): 22.1 s -> 20.1 s, 9 %; background loading 25.8 -> 19.7 s. Memory in use at the end 424 ->
  513 MB, then flat (about 530 MB) over a 12,000-frame drive.
- The last two alone (budget unchanged): twelve screenshots of a deterministic drive without a
  differing pixel. With `SLRR_EVERY_FRAME=1 SLRR_OBJECT_BUDGET=0` the engine's memory hashes the
  same as before the change.

## 2027-01-01 — The visible list, and a frame limit in the options

- **The visible list** (`src/native/scene.cpp`, `Branch`). Valo City at a long view range made the scene
  walk visit 10,000 to 39,000 objects a frame, and only 400 to 1,900 of them came to anything (objects
  behind houses, tried again every frame). A branch of the map's tree with 6 to 600 visits now keeps
  the objects that still want a look, and only those are visited; the branch is walked whole again
  every 7th frame, or at once when it was released or cut by the frustum, or when an object in its list
  was destroyed or hangs elsewhere. Seven, because the sweep (0x537ED0) calls an object old after 8
  frames without a touch. An object that comes into range can be up to 6 frames late.
  `SLRR_VISIBLE_LIST=0`, or `SLRR_EVERY_FRAME=1`: the whole walk, as the original.
- Every scene object holds its parent at **+0x14** (3,000,000 of 3,000,000 looked at).
- **A crash found on the way**: a moving car's render parts hang right under the map's ground nodes.
  Listed there, a part was queued from its old branch and its new one in the same frame, got two draw
  objects, and the one never released was drawn after the car had gone (0x525A63, 9,450 frames into a
  drive). So a list keeps each object's parent. `SLRR_COLLECT_STATS=1` counts objects queued twice; the
  original has none, and neither has this in two drives of 14,500 frames.
- Measured (four pairs of deterministic drives, the player's options, frames 2500-4700, engine thread
  samples): 23,604 -> 22,170 on average, 6 % (1 to 12 % by pair). Visits 39,000 -> 12,000 and 26,600 ->
  8,600 a frame.
- With the lists off the engine's memory hashes as before the change (`SLRR_CITY=0`, same-round runs; the
  first run of a round can differ from the rest, the old build's too). With them on, screenshots differ
  only where traffic went another way.
- **Frame limit** (video options, "frame limit": 30, 60, 75, 90, 120, 144, 165, 240, MONITOR, OFF).
  The program held the game at 60 with no setting for it. Kept in `save/game/frame_limit` (the options
  file has no room for another field), read by the program at the start and when the dialog writes it;
  without the file it is 60 as before. 30, 60 and MONITOR are drawn with vsync, the others without.
  Measured in the menu: 30, 90 and 144 held exactly; MONITOR 180 on a 180 Hz screen.

## 2027-01-01 — Night in the city three times faster: lamps and material groups

`src/native/vis.cpp`, in front of 0x512010 (bounds and lights of a material group, each frame).

- **Lamps.** At night the city has 2,100 to 2,400 lamps and every street lamp reaches 500 m. The
  original tested each on each of some 1,850 groups through a call, 4 million times a frame: 74 % of the
  engine's time. It uses only the first four of each sort that touch a group, and how many touch
  it (more than the last time: the group's objects are lit again). Now they are counted four at a time
  and 0x50A5D0 gets a list of only those it would use. A group with +0x6D0 still gets them all
  (0x50ADE0 goes through the lists).
- **Groups left as they are.** 1,850 groups hold 1,950 objects at the player's view range: nearly every
  group is one object standing still. One is skipped when its object, the suns, the lamps it uses
  and what was written into it the last time are unchanged, and nothing was added (+0x6C4, +0x6C8).
- `SLRR_GROUP_CACHE=0`, or `SLRR_EVERY_FRAME=1`: as the original.
- Measured (deterministic drives, the player's options, frames 2500-4700, engine thread samples): night
  71,817 -> 23,814 (a third); day 22,971 and 22,737 -> 21,777 and 21,836, and 22,799 -> 20,732 in a
  third pair with the final version (4 to 9 %).
- Checked: a build that ran this and then the original on every group of a night drive and compared what
  they wrote: 9.5 million groups, no difference, none skipped that the original would have lit again.
  By day 22 screenshots pixel-identical. At night the drives drift apart by fractions of a pixel from
  frame 3000 (the original's long lists are gone, so the engine's memory is laid out differently).
- To drive at night in a test: a `Valocity.class` in the template with `GameLogic.setTime( 22*3600 )` at
  the start of `enter` (`checks/tpl-night2`); a career started at night finds the dealer closed.

## 2027-01-01 — The nearest lamps, and the first work on more cores

- **The four nearest lamps** (`src/native/vis.cpp`, `pickLamps`). A material group gets four lamps; the
  original took the first four of its list that reach it, and with a reach of 500 m those were anywhere
  in the city, so a street was lit by lamps 300 m off and not by its own. Now the four nearest: the
  street's lamps are all alike, so they are the brightest, and where one takes another's place both are
  as bright. The map's surfaces have their light in their vertices (0x4BB7F0): they are lit again when
  their lamps are others, no longer for each lamp that comes in somewhere. `SLRR_NEAREST_LAMPS=0`: as
  the original.
- **`src/workers.h`**: `parallelFor(n, fn)` on threads that stand by (the cores less two, at most 6;
  `SLRR_WORKERS=N`, 0 for none). The work may read and write the engine's memory but not run engine
  code. The system's semaphore wakes them: with a condition variable (MinGW's) a run hung after about
  1,800 frames, the likely cause; not since.
- **The scene walk's branches** (`src/native/scene.cpp`, `LightWalk`). A branch of the visible list that is
  walked whole is done without engine code: what a visit does to objects that need nothing, and the
  names of those that need more (a record, loading, drawing), which get the engine's own visit. The
  branches due in a frame are walked at once by all the threads before the engine's walk starts, about
  two thirds of those walked. Branches with everything shown have a list too, and a moving car in a
  branch no longer keeps it from having one.
- Objects visited a frame, a day drive: 8,600 to 12,000 before, 3,000 to 5,200 now. The walk's share of the
  engine thread, same spot: 20.0 -> 16.3 %. Frame rates were measured on a busy PC (three other runs at
  times) and vary by 10 to 15 %: standing at night about 60 -> 77 fps, by day about 58 -> 65.
- Checked: two drives of 14,500 frames, day and night; screenshots from the same spot differ only in the
  traffic.
- **What a test run does not show**: in a deterministic run the engine waits once a frame for the lens
  flare's answer from GL (5.7 % of its time by day); in play it does not wait.
- Next for the walk: 0x511180 itself (the part at the edge of the view) is still translated.

## 2027-01-01 — Far traffic and pedestrians moved less often

- `src/native/crowd.cpp`. The original moves every traffic car and every pedestrian on every tick, wherever
  they are. Now those far from the camera, or outside the picture, wait: cars 100 m off are moved 30 times a
  second, 200 m off 20 times, and out of the picture (more than 50 m off) 12 times; pedestrians the same
  with 60, 120 and 30 m. Nearer ones are untouched. The idea is OpenSLRR's (#620, #647), the code is ours.
- It loses no distance: a car (0x577FA0) goes on by the time since its own last move (+0xE8); a pedestrian
  (0x587820) gets the time it waited, and its step made as long. The lanes, signals and who walks around whom
  are still worked out on every tick. Each has its own moment, so they do not all move in one frame.
- Times are the engine's seconds, not frames: at a low frame rate there is less to skip.
- Standing in the city by day: half of the moves are skipped; traffic cars 11.4 -> 6.0 % of the engine
  thread, traffic and pedestrians together 19.0 -> 12.7 %.
- Checked: drives of 14,500 frames by day and at night with a 16 ms clock (`SLRR_FRAME_MS=16`; the
  deterministic runs' clock makes such long steps that nothing is ever skipped). No traffic far off was in
  their pictures: how it looks in motion is still to be seen in play.
- `SLRR_FAR_CROWD=0`: as the original. `SLRR_CROWD_STATS=1`: how many moved and waited.
- Next there: who walks around whom (0x586CD0, 0x5860A0), about 4 %, still translated.

## 2027-01-01 — Paint at 2048, from the first stroke

- **The gap**: 0.23 made only skins that came back from a save bigger. A part never painted has one of the
  game's base colours (`cars/textures/default_*.png`, `factory_colors/*`), all 256x256, and was painted at that
  size until the career was saved and loaded again: every newly bought car.
- **`src/native/paint.cpp`**: the engine makes the copy it paints in at the size of the skin it finds (0x4F6360).
  While the paint mode is at work (`Painter.doPaint`, `paintPart`) the skin is made `SLRR_PAINT_RES` a side
  there first, where it stands (`comGrowTexture`), so it holds for any part, a mod's too. A crash draws its
  dents with the same function and is left alone.
- **Default 2048** on the PC (1024 on Android); 4096 can be asked for, but saving a car and each new part under the
  brush then take seconds. Skins of 1024 and more get mip levels (GL's), or decals would glitter from far.
- **A leak, in 0.23 too**: the surface each stroke comes back through was never given back (4 MB of the engine's
  4 GB a stroke at 1024). It is now.
- **Faster**: a skin big enough already was decoded just to learn its size; and skins are written by a JPEG writer
  of our own (`src/jpegwrite.cpp`, same size and error as libjpeg, 17 ms for 2048x2048). A career with 15 skins of
  2048: entering the garage 5.9 -> 1.9 s, each of the two writes on leaving it 1.2 -> 0.4 s.
- Checked: a new car's parts go 256 -> 2048 on the first stroke; decals on two doors, saved, loaded again: the same.
- `X86_TEX_STACK=1`: the host's stack at every texture made.

## 2027-01-01 — A chase camera of our own

- **The gap**: the engine's chase camera (0x438B60) is a body pulled after the car by springs. It cannot be turned,
  swings by itself when the car stands, and goes through buildings.
- **`src/native/camera.cpp`** sets its place after the frame's simulation (0x428450), for the chase view only; the
  views in the car, by the track and the script's shots stay the engine's. It stands behind the tail, or part of
  the way behind where the car is going (a slide shows the car's side), farther and wider with speed, and is a place
  relative to the car, so nothing lags at high speed.
- **Around the car**: right mouse button held, the wheel for the distance, or a pad's right stick. It swings back once
  the car drives.
- **It fits the car**: distances are in car sizes, the radius of the whole car's body (SunStrip: 2.47 m).
- **Walls**: the engine's own ray (0x49E3D0) from the car to the eye. Map and fixed bodies (bit 4 of their parameters'
  flags) bring it nearer, cars and loose things are looked through; with no room behind the car it goes over the roof.
- **`camera.cfg`** in the game folder, written at the first start and read again when saved. The one-file idea is
  OpenSLRR's (Elias); the code is ours.
- Checked with scripted input in the city: round the car, from above, while driving, backing into a garage, F1-F5.
  Not checked: a real pad, walls on race tracks, trucks. No touch control on phones yet.
- `SLRR_CAMERA=engine`: the original. `SLRR_CAMERA_LOG=1` (2: every frame). `SLRR_CAMERA_SPIN=45`: turns by itself.
  The test option `look FRAME X0 Y0 X1 Y1 FRAMES` is a drag with the right button.

## 2027-01-01 — Out of ids: crashes with a lot of traffic

- **The crash**: with the traffic density at 100 % or more the city stopped the game within a minute or two
  (0.23 as well), most often in `GameRef.getInfo` or the camera's update, reading nonsense.
- **The cause**: live objects have ids of 16 bits (0xFFFF on top). Valo City at a long view distance takes about 50,000,
  a street car 300 to 500; the engine's counter (+0xDAC) ran past 65,535 and handed out ids in use, so a car's id stood
  for a piece of scenery. An ordinary drive at 20 % traffic already comes to 59,500.
- **The fix** (`src/native/ids.cpp`): when they are out, more come from 0xFFFE0000 down to 0xFFF00000 (983,000), and the
  49 places that ask whether an id is a live object's take these too (`tools/live_ids.txt`, `tools/live_ids.py`, to be
  run after a new lift; the same in the functions written again). With fewer than 65,280 out nothing changes.
- `GameRef.getInfo`'s guard read through the bad address itself; it asks first whether it can be one.
- Checked: demo and career city at 100 and 150 % traffic, 3,000 to 6,000 frames each, up to 32,000 ids of the second
  range out; and a career drive with the first range cut to 2,000 (`SLRR_ID_LIMIT=2000`), 56,000 from the second.
- `SLRR_ID_LOG=1`: how many are out. The test runner's games are silent now (`SLRR_MUTE=0` for sound).

## 2027-01-01 — Racers that know who is around them

- **What was wrong** (the engine's driver, "native bot", read for the first time): every car is 2.8 m wide to him; others are
  taken to stand still; he only steers and never brakes for anything; he eases off to half his courage once 33 m ahead of his rival;
  the scripts' `AI_level` changes nothing between 0.5 and 1. (GameLogic gives new careers 0.51 to 1, a loaded one
  place / number of racers, so the lower half of a loaded career's list does drive with less throttle.)
- **`src/native/racer.cpp`, `plan()`**: when somebody is on his line he tries that line and up to 15 others over the
  width of the road for the next seconds, along the road itself (bends and his grip counted), against where every car
  will be by then, with his car's real size, and takes the cheapest; a change of mind costs. What is left in the way sets his speed, by the
  braking he has measured on his own car (4.4 to 9 m/s2). Fixed things are believed only when a ray meets them: the engine
  knows them by boxes, and a bent barrier's box has half the lane in it. Stuck: backs out, then pushes through.
- With his line free the engine's driver goes on as before. (Tried first: planning always, and the engine's own solver
  with predicted places; both were worse than the original.)
- **Character**: skill is the level; nerve (gaps, margins, pushing) and steadiness (how his corners differ) come from the same number, so
  each racer keeps his own. A leader waits for his rival 60 to 90 % less than he did.
- **Measured** in the demo's races (two racers, police behind them in traffic), original -> new:
  - 20 % traffic, 9 km each: 84 -> 96 km/h; hard knocks (over 5 m/s) 0.1 -> 0 a km, speed lost in knocks 2 -> 1 m/s a km.
  - 100 % traffic, 7 and 4 km: hard knocks 1.1 -> 0.3 a km, speed lost 14 -> 6; but 79 -> 51 km/h, much of it standing in jams the
    original pushes through (72 s). Still to be done better.
  One race differs a lot from the next.
- Not checked: races against the player in a career, track races (a recorded line, mode 3, plans too), night races, phones.
- `SLRR_RACER=engine`: the original. `SLRR_RACER_LOG=1`: what each did and weighed.
