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

## Open

- **Loading times** are still too long. Profiling is underway.
- **Memory**: the engine's `free` is a no-op (nothing is ever reused), so
  memory grows by tens of MB a minute in the city. A real allocator is next.
- **The dark arc on the ground** at the car dealer (likely the projected car
  shadow): BORDER texture addressing is now done properly; to be checked.
- D3D9 calls not yet seen in use: StretchRect, UpdateSurface, ColorFill, the
  hardware cursor, `def` constants in shaders.
- Android build of the engine route.
