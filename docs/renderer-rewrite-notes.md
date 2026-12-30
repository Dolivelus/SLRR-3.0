# Renderer rewrite, pass 1: state tracking (notes, 2026-12-30)

Base: `main`. Changed: `src/d3d9gl.cpp`. Added: `tests/d3d9gl_replay.cpp`, this file.

## What changed
- Each group of state (transforms, projection, viewport, material, lights, texture matrices,
  shader constants, misc) has a version number that moves only when a value really changes.
  A program remembers what it holds, so a draw computes and sends only what moved.
  Before, every draw rebuilt lights, matrices and an inverse, then compared them.
- The shader program is reused while the pipeline state, layout and cube stages are the same,
  without building its key.
- Removed per-draw waste: with a vertex shader bound, every draw formatted a warning string
  and took a lock in `warnOnce`; blended draws also allocated a vector for a log that was off.

**If you add a state setter:** call `dirty(group)` (uniforms) or bump `gPipeVer` (shader key)
when the value changes. Miss it and draws keep the old value.
`D3D9GL_NOUNICACHE=1` sends every uniform every draw, to rule this out when hunting a glitch.

## Tested
- Replay test, 2000 draws a frame, 20 frames, five state-change rates: old and new frame
  hashes identical.
- Compiles for Linux (GLES) and for Windows (MinGW, `SLRR_GL_DESKTOP`).
- State/uniform/bind time, median of 9 runs on software GL (Mesa, 1 core):

  | state changes per 1000 draws | old | new |
  |---|---|---|
  | 0 | 1.01 ms | 0.70 ms |
  | 20 | 3.96 ms | 2.62 ms |
  | 100 | 2.80 ms | 2.06 ms |

## Not tested
- **The game itself.** No full build or in-game run.
- Textures, samplers, render targets and buffer uploads are not in the replay (code unchanged).
- A real GPU driver or a phone.

Check in game: garage paint and reflections, headlights at night, skinned characters,
fog, mirrors, the HUD after a resolution change.

## What to expect
Probably **no visible fps gain on PC**: this work runs on the GL thread, which is not the
limit there (`docs/progress.md`). Phones, where the layer cost 15-40 ms, are the likelier
winner. Read the `[perf]` line before and after.

## Other rewrite candidates, biggest first
1. **City scene walk and drawing (engine side).** Your measurements: engine 37 -> 23.5 ms
   with the native city path. Finishing it is where PC fps is. See `docs/city-renderer-plan.md`.
2. **City streaming on Android.** Engine code 100-290 ms while streaming; file opens ~4 ms
   each on shared storage (`docs/progress.md`). Caching or packing files is worth measuring.
3. **Splitting `d3d9gl.cpp`** (about 2900 lines) into state, shaders, resources, recorder.
   No speed gain, but it makes the graphics work much easier. Do it before adding effects.
4. **Buffer uploads for `Draw*UP`**: a ring buffer in place of `glBufferData` per draw.
   Measure first; `progress.md` records one driver where the clever path was slower.

## Graphics, next pass
Your MethanolFuel repo's `SweetFX_settings.txt` enables SMAA, LumaSharpen, Bloom, HDR,
Tonemap, Vibrance, Curves and Vignette. Those are D3D9 injector effects, which this GL layer
does not load, so they need porting to a native post-process pass on the finished frame.
Suggested order:
1. Post pass with tonemap, vibrance, curves, vignette, sharpen (one shader).
2. SMAA or FXAA.
3. Bloom.

The HUD has to be drawn after the pass (or masked), or it gets bloomed and graded too.
The ENB effects (`effect.txt`) are a separate, larger job.

## Housekeeping
`tools/` has committed `__pycache__` files; add them to `.gitignore`.
