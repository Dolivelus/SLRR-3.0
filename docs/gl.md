# The hardware backend

The software rasteriser in `src/raster.cpp` is the reference renderer. It is
what decoded SLRR's material model in the first place — every rule about
layer-2 weights, alpha-as-surface, paint under alpha, illumination maps and
environment reflections was worked out by writing the fill loop and looking at
what came out. So the GL backend's job is **not** to be prettier. It is to
reproduce that output on a card. Where the two disagree, the software one is
right and the difference is a bug.

That claim only means something if it can be checked, which is what
`--view ... gl <out.png>` is for.

## What it is

`src/glrender.h` / `src/glrender.cpp`. OpenGL ES 3.0 through EGL, so one
backend covers desktop Mesa, a real desktop driver, ANGLE on Windows, and
Android. The context comes from EGL's surfaceless platform when there is no
window, which is how a headless container renders and compares.

The static city is uploaded **once**, at load: one VBO and one IBO per
`SceneBatch`, textures from the mip chains the host already built. After that
a frame uploads only the cars.

## Building both renderers from one piece of code

The thing that would quietly break this is two copies of the material
derivation drifting apart. So `SceneBatch`, `LookParams` and `materialFor()`
moved out of `main.cpp` into `src/scene.h`, and both paths call the same
`materialFor()`. The GL side turns that one `Material` into uniforms; the
software side feeds it to the fill loop.

## The shader

`raster.cpp`'s fill tail, in GLSL. The composition at the end is the part that
has to agree exactly:

```
lightSum = min(1, shade * tint * tintScale + lamp + spot)
paintK   = (paintMode == multiply) ? paint : 1
val      = texel * paintK * vertexColour * lightSum + glow + reflection
alpha    = texel.a * vertexColour.a * constantAlpha
```

The `min(1, …)` is not decoration. Fixed-function hardware summed ambient and
every light and clamped before modulating the texture; without the clamp eight
street lamps reach about 4.7 and every surface burns out.

Where each term is evaluated matches the software path exactly, and for the
same reasons:

| term | where | why |
|---|---|---|
| directional shade | vertex | one normal, one dot product |
| point lamps | vertex | a street lamp's falloff is smooth across a triangle |
| spots | **fragment** | a headlight pool falls across road triangles far too big for per-vertex, which would put the whole beam between three corners and interpolate it away |
| env reflection | fragment | the reflection vector turns with the surface normal per pixel |

The skydome is drawn first with its own matrix, because it rides with the
camera. Opaque batches then blended ones, depth writes off for the blended
pass — same order, same single-pass compromise, as the software path.

## Verifying it

```
slrr_vm <install> --view city.rpk soft.png street night size 640 360 \
                  gl hard.png
```

renders the still twice — once in `raster.cpp`, once on the card, from the
*same* recorded matrix, lights and `LookParams` — writes both, writes
`hard.png.diff.png` (per-pixel absolute difference, ×8 so anything structural
is obvious), and prints the numbers.

Results on this machine (Mesa 25.2.8, llvmpipe — a *software* GL driver):

| scene | mean \|d\| | within 4/255 | within 16/255 |
|---|---|---|---|
| city, street, night | 0.41 | 99.1% | 99.8% |
| city, overview, day | 0.18 | 99.7% | 99.9% |
| city, street, day | 1.74 | 81.5% | 98.4% |

The street-level daytime row is the interesting one, and it is not a shading
error. **The software path picks a mip level per TRIANGLE; GL picks one per
PIXEL.** A road is a handful of enormous triangles seen at a grazing angle, so
one level for the whole thing is wrong almost everywhere on it — and GL is the
one that is right.

`SLRR_GL_NOMIP=1` pins *both* paths to level 0 and settles it:

| scene | mean \|d\| | within 4/255 | within 16/255 |
|---|---|---|---|
| city, street, day, both at level 0 | **0.19** | **99.8%** | **99.9%** |

What is left after that is a handful of silhouette pixels and one kerb line —
a rasterisation fill-rule difference along a near-horizontal edge. The shader
reproduces the material model.

The glow pass is deliberately *not* identical. The software path tests
occlusion with one depth sample at the sprite's centre, which is what a
hardware occlusion query degenerates to for a point light; the GL path draws
camera-facing additive quads with the depth test on, so a lamp half behind a
pillar comes out half occluded instead of all or nothing. Run with
`glowgain 0` to take glows out of a comparison.

## Playing on it

```
slrr_vm <install> --play drive hw size 640 360
```

`hw` swaps the renderer. Everything that is not rasterising still happens in
the same place: the lights are gathered, the sky geometry is built, the glow
list is assembled, the cars are stamped. Only the triangles go elsewhere.

Culling survives the move, and this is the part worth copying if you ever port
this design somewhere else. The buffers never move — the city is uploaded once
and stays. What changes per frame is the index **range** each draw covers: a
batch remembers which triangles came from which placement (`SceneBatch::
ObjRange`), so a sphere test per placement picks the survivors, adjacent
survivors are merged into one run, and a street of visible buildings is one
`glDrawElements` rather than forty. Nothing is re-uploaded to cull.

Measured on llvmpipe at 640×360, 40 frames of `--play drive`:

| | triangles submitted | ms/frame |
|---|---|---|
| software rasteriser, 2 threads | 70,639 | 78.6 |
| GL, no culling | 1,521,722 | 190.5 |
| GL, object culling | 290,975 | **65.3** |

The middle row is the honest one to keep in view: **21.5× the geometry for
1.9× the time**, against a tuned multithreaded rasteriser, on a *software* GL
driver. Per triangle that is roughly 11× cheaper before any real GPU is
involved. The last row is the same thing with the culling put back.

The GL path submits ~4× more triangles than the software one even when culling
because it culls by object only — it skips the per-triangle size test, which
is a good trade when triangles are nearly free and a bad one when they are not.

## What is not done

- **No window surface yet.** `--play hw` renders to an FBO and reads the frame
  back into the software framebuffer, which is then blitted by the existing
  window code. That readback is ~0.1–0.2 ms here and is pure waste on real
  hardware: the fix is an EGL window surface and `eglSwapBuffers`, which is
  perhaps thirty lines in `GlRenderer::init`.
- Lens-flare rays and ghost discs are still not drawn by either renderer.
- Point lamps are capped at 8 and spots at 16, which is what the software path
  works to.
