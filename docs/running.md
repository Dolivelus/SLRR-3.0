# Running SLRR 3.0

```
slrr_vm <game folder> --engine [options]
```

`<game folder>` is an SLRR install containing `Slrr_GI.exe`. The exe is
only read: its sections are mapped and the translated code runs against
them, so it has to be the exact build the translation was made from (the
Miran Wichur mod, build 606).

On Delo's machine, `PLAY-engine.bat` in the project folder runs
`bin\slrr_vm.exe "SLRR" --engine` and writes the log to `logs\engine.log`.

## The game's own settings

Resolution, colour depth, full screen, texture detail, shadows, view range
and the rest come from `save\game\options`, set in the in-game options. Two
of them are worth knowing:

- **video_windowed** (offset 8): 0 means full screen. The window then goes
  borderless over the whole monitor, and the frame is fitted in with black
  bars if the shapes differ.
- **texture_size** (offset 28): how many mip levels the loader drops. 0 is
  full resolution; 1 halves every texture. That's the "texture detail" slider.

## Options

| option | what it does |
|---|---|
| `windowed` | a window, even if the options say full screen |
| `fullscreen` | full screen, even if the options say windowed |
| `fps N` | cap presented frames per second (default 60, 0 = no cap) |
| `size W H` | the window's first size (the engine resizes it to its mode) |
| `headless` | no window: for recording or scripted runs |
| `frames N` | stop after N frames |
| `record DIR` / `every K` | write every K-th frame to DIR as PNG |
| `wav PATH` | record the sound to a WAV file instead of playing it |
| `key FRAME DIK` | press a key (DirectInput scan code) at a frame, for scripted runs |
| `hold FRAME DIK N` | hold a key for N script frames (driving) |
| `click FRAME X Y` | left click at a point given as fractions of the screen |
| `nodraw` | skip the drawing on the card (scripted runs that only need the frames that are recorded) |

Script frames (`key`, `click`) count only frames that are not loading, so a
script lands on the same screens however long loading takes.
`tools/drive_script.args` continues it: the welcome dialog closed, then driving with the arrow keys (forward into a fence, reverse, steer, forward again) for damage, collisions, effects and more of the city; run it for 4,800 frames.
`tools/garage_script.args` stops in the garage instead: the car on the lift, the garage buttons and their dialogs, the car taken apart (body, then wheels and suspension), a part clicked; run it for 3,300 frames.
`tools/city_script.args` is a new career from the main menu to Valo City
(name, character, buying the Duhen at Joe's, the track selector, Valo City):

```
slrr_vm <root> --engine headless nodraw frames 4500 record out every 250 $(cat tools/city_script.args)
```

Keys while playing: everything is the game's own controls.
**Alt+Enter** toggles full screen; it is handled by the platform.

## Environment switches

| variable | effect |
|---|---|
| `SLRR_ANISO=n` | anisotropic filtering level (default 16, 1 = off) |
| `SLRR_ENGINE_SMP=1` | let engine threads run in parallel (unsafe; see progress.md) |
| `SLRR_PROFILE=FILE` | sample the engine threads; map with `tools/profmap.py` |
| `SLRR_PROFILE_FRAMES=A-B` | only sample frames A to B |
| `SLRR_HOSTPROF=FILE` | sample the engine thread by host function (Windows, Linux); `SLRR_HOSTPROF_FROM=N` from frame N. Android: on unless `=0`, `[hostprof]` lines in the log every 30 s |
| `SLRR_IMPORTPROF=1` | calls and time per Win32 import, at exit |
| `SLRR_TIMER_STATS=1` | the engine's timer list, every 600 ticks |
| `SLRR_POKE=FRAME:ADDR:FLOAT,...` | write a float into engine memory at a frame (testing settings changed mid-game; e.g. `3000:65C424:0.02` is the object detail) |
| `SLRR_HEAP_QUARANTINE_MB=N` | hold freed engine memory back N MB before reusing it (finding use-after-free) |
| `SLRR_HEAP_NOREUSE=1` | never reuse freed engine memory (same purpose; the run grows without limit) |
| `SLRR_SCRIPT_LOG=1` / `2` | the scripts' `System.log` lines (compiled out of the release exe) as `[script]` lines; `2` adds the VirtualMachine log |
| `SLRR_CITY=1` | the map's static props (trees, lamps, benches, bins, signs) are drawn by the host instead of the engine's scene walk; see progress.md "The city's props drawn by the host" |
| `SLRR_CITY_OVERLAY=1` | with `SLRR_CITY=1`: the engine keeps its props and the host's are drawn over them tinted red, to compare the two |
| `SLRR_CITY_LOG=1` | with `SLRR_CITY=1`: the meshes and object definitions placed most, and the lottery variants |
| `SLRR_CITY_NEAR=FRAME,R` | with `SLRR_CITY=1`: at that frame, the engine's placements within R metres of the eye next to the host's instances there (`[citycmp]` lines) |
| `D3D9GL_CITYLOOK=FRAME` | the cameras a frame's draws use and the one the city props borrow (`-2`: every frame that is drawn) |
| `SLRR_WHEEL_DEG=n`, `SLRR_FFB=engine`, `SLRR_FFB_GAIN=x`, `SLRR_FFB_INVERT=1` | override `steering.cfg` (the wheel's angle for the real steering ratio, the original spring instead of the tyres' force, its strength, its direction); see docs/steering.md |
| `SLRR_RUMBLE=0` / `0.5` / `2` | Android: a game controller's rumble off, halved, doubled |
| `SLRR_AFFINITY=0` | Android: leave the engine and GL threads to the scheduler (otherwise on the fastest cores) |
| `SLRR_VERIFY=1` or `=name,name` | run native rewrites against their translations and report differences (needs a build configured with `-DSLRR_VERIFY_BUILD=ON`) |
| `X86_SEM_STATS=1`, `X86_WAIT_TRACE=N` | semaphore use at exit; the first N waits |
| `SLRR_ENGINE_READBACK=1` | draw offscreen and copy frames to the window |
| `SLRR_GL_THREAD=0` | keep GL on the engine's thread (no render thread) |
| `D3D9GL_BUF=plain\|orphan\|map` | partial vertex/index buffer updates: always glBufferSubData; fresh storage when the engine discarded the buffer (default); also NOOVERWRITE updates through an unsynchronised mapping |
| `D3D9GL_NO_S3TC=1` | decode DXT textures on the CPU instead of uploading them compressed |
| `D3D9GL_TEXDUMP=DIR` | write every uploaded texture as PNG |
| `X86_FILE_TRACE=1` | log every file the engine opens |
| `SLRR_ENGINE_KEY_TRACE=1`, `SLRR_ENGINE_MOUSE_TRACE=1` | input as the engine sees it |

## The log

The interesting lines:

```
[engine] GL: 3.3.0 NVIDIA ... (drawing into the window)
[d3d9gl] device 2560x1440 full screen         the mode the game asked for
[engine] full screen 2560x1440 for a 2560x1440 back buffer
[d3d9gl] DXT textures uploaded compressed
[engine] MessageBox: ...                       an error the engine itself reported
[engine] CRASH: ...                            see below
```

Every 5 seconds a `[perf]` line: frames per second, then per frame the
engine's own code, the D3D-on-GL layer (texture uploads separately), time
spent waiting for the loader thread, presenting, and the frame cap - and
whether the engine was loading meanwhile. With the render thread (the default) the D3D part
is only the recording; the line adds the time handing frames over, the GL
thread's own busy time, and all the waiting for it.

A crash prints the exception, the crashed engine thread's registers, the
last engine code blocks it ran (`ring:` - addresses in Slrr_GI.exe) and a
stack scan as offsets into slrr_vm.exe. The ring alone usually says which
engine function failed.

## Parallel check runs on Windows

A PC with many cores runs a batch's checks as many game windows at once, each with
a share of the staged rewrites: `python3 tools/gh_parallel.py jobs OUT N` writes
`OUT/jobs.txt`, one list per share and the save template; copy `OUT` to the project
folder as `checks\`, put a check build (`-DSLRR_VERIFY_BUILD=ON`) in `bin\` as
`slrr_vm_check.exe` and start `run_checks.bat` (from `tools/`) in the project
folder. Each run reads `SLRR_VERIFY=@checks\NAME.list`, writes its saves under
`SLRR_WRITE_ROOT=checks\NAME` (the save folder only ever comes from there) and its
log to `checks\NAME.log`; then `tools/gh_batch.py keep` on all the logs.
Scripts can be given as `@FILE` (`@tools/drive_script.args`).

Deterministic runs: `SLRR_DETERMINISTIC=1` schedules the engine's threads the
same way every run (with `SLRR_FRAME_MS`, as `run_checks.bat` sets it), so a
scripted run is repeatable to the byte; `SLRR_STATE_HASH=N` prints a hash of
the engine's memory every N frames. `tools/gh_detcheck.py pairs|groups`
writes the jobs (a sixth field `det` in `checks\jobs.txt`) and `diff`
compares the runs' hashes and screenshots with the translation's.

The PC's test runner: `run_watch.bat` (with `watch.ps1` next to it, in the
project folder) stays open and runs rounds by itself: a new name in
`checks\go.txt` starts the jobs in `checks\jobs.txt`, `checks\slots.txt` at
a time (4 by default; a dozen for deterministic runs, 4 for check runs, which
take more memory), and `checks\done.txt` gets the name when all have ended.
A run past `checks\timeout.txt` minutes (20) is killed. Runs are windowed,
small and draw only the frames they save (`windowed size 400 300 nodraw`),
and a run on the frame clock (`SLRR_FRAME_MS`) is not held to 60 fps or vsync:
a 4,800-frame drive takes 45 s, Nevada 22 s.

Builds on the PC: `tools/pc_build.sh` compiles both Windows exes in WSL (as
root, with `mingw-w64`, `cmake` and `git` installed there), from a git bundle
dropped in the project folder, into `/root/slrr-src` and `/root/slrr-build-*`
on the WSL disk, and strips them into `bin\`. The runner starts it as a job
`NAME wsl` (`checks\NAME.sh`). With the PC's cores a full build of both takes
under two minutes (a quarter of an hour on the cloud machine), and the exes
it makes leave the same memory as the cloud's.

