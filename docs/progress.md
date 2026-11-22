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
3. **Widen the structures** to real pointers once nothing translated touches
   them; when the last translated function goes, so does the 4 GB space.

## Open

- **Loading times and frame rate**: the fixes above are new. The `[perf]`
  line in the log (every 5 s) splits each frame into engine code, the
  D3D-on-GL layer, waiting for the loader and presenting - that is the data
  for the next round.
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
- Android build of the engine route.
