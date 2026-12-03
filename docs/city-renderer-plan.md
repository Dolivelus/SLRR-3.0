# A native city renderer (plan, 2026-12-03)

Why: at the player's settings (view range 2050, object detail 0.01) the
engine spends ~36 ms a frame in Valo City, nearly all of it walking the scene.
`SLRR_COLLECT_STATS=1` counts a frame's collect walk:

| object detail | nodes visited | under the detail cut | occlusion candidates | draws |
|---|---|---|---|---|
| 0.01  | ~53,600 (30.7k type 1, 11.2k type 2, 11.6k type 3) | ~9,200 | ~7,900 | ~2,000 |
| 0.035 | ~20,500 | ~6,500 | ~1,200 | ~1,800 |

The engine walks the whole scene hierarchy (0x511180: five frustum planes per
node), sends type-3 nodes to the angular occlusion sweep (0x5121B0, queue at
0x65C3E0) and draws what survives. Most candidates end up occluded, so tens of
thousands of visits a frame buy about 2,000 draws.

OpenSLRR (EliasFD3S; Elias has agreed to its code being used here, his own
files only: check `git log` per file, and credit him) draws the same city in a
few milliseconds with nothing clever: per-placement world matrices cached once
(ground props are static), a cell grid, frustum test, LOD from the `lods`
thresholds (bounding radius / distance, with hysteresis), a far size cull
(props past 40 m under 4 px are dropped), persistent instanced batches.
`docs/rendering/performance.md` in that repository has the measurements.

## Stage 1 measured

`SLRR_COLLECT_STATS=2` counts the walk by subtree (two below the walk's root).
Four subtrees are 98% of it (62%, 20%, 10%, 7%); skipping them
(`SLRR_SKIP_BIG_SUBTREES=4`, screenshots: the trees, buildings and lamps
vanish, the terrain, roads, cars and HUD stay) takes the engine from 35 to
18 ms (deterministic run, 1024x768, the player's options). The biggest one
alone is 7 ms. So a native prop renderer can at best halve the engine frame at
those settings; the other 18 ms are simulation, resources, terrain, cars and
the rest of the render pass.

## Stages

1. **Which nodes are the map's static props.** Trace collect-walk nodes back
   to their owners (ground placements vs cars, traffic, walkers, triggers,
   movable props). Find a render-only switch that keeps the engine's walk out
   of the static props without touching their collision or physics. Measure
   the engine with them switched off (nothing drawn there yet): the ceiling
   of the gain.
2. **Draw them natively.** Placements from the map packs with the host's own
   readers (`src/map.cpp`, `src/objlib.cpp`, `src/scx.cpp`: 29,026 placements,
   99.5% resolved), cached world matrices, a grid, frustum + LOD + size cull,
   instanced GL draws on the GL thread inside the engine's frame, with the
   engine's camera, fog and sun taken from its D3D state.
3. **Look parity.** Materials (second layers, the lightmap slot, alpha, the
   reflection modes), night lamps, time of day, shadows; screenshots against
   the engine's own drawing with a switch to flip between them.

Movable props (lamps that fall, signs), traffic lights and anything a script
changes stay with the engine.

Risks: stage 3 is open-ended (the engine's look is fixed-function D3D9 with
per-object lights at night); the engine's occlusion sweep also hides traffic
and walkers behind buildings, which stays as it is.
