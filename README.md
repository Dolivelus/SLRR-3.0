# slrr_vm — an x64 host for SLRR's script layer

Loads the shipped `.class` corpus and executes its bytecode on x86-64, with no
dependency on the 32-bit engine. This is the component the x64 port needs that
could not be bought with a recompile: SLRR's game logic lives in 1,685
classes of a custom bytecode, and something has to run it.

## Run it

```
slrr_vm <your SLRR directory> --validate
slrr_vm <your SLRR directory> --smoke
slrr_vm <your SLRR directory> <class> <method> [numeric args...]
```

Or play it:

```
slrr_vm <your SLRR directory> --play quickrace size 640 360
```

`--play` opens a window and drives the city the host already knew how to
render: `drive` for free driving, `quickrace` for the menu's own quick-race
path (the shipped script picks the race, builds both cars and parks them on
the grid) and `demo` for attract mode. Arrows or WASD to drive, space for the
handbrake, C for the camera, R to get back on the road, Esc to quit. The
window is Win32 on Windows and X11 elsewhere; with neither — a headless box, a
scheduled run — it records PNG frames instead, so the same loop serves both.
`docs/play.md` has the details.

It can also draw the frame on the card: `--play drive hw` renders through an
OpenGL ES 3.0 backend instead of the software rasteriser, and
`--view city.rpk soft.png street gl hard.png` renders the same still both ways
and prints how far apart they are. The software rasteriser stays the
reference — `docs/gl.md` has the numbers and the reasoning.

It also builds for **Android**, arm64 - `android/build-apk.sh` produces a
signed 3 MB APK with a launcher that finds your game folder and picks what to
run. No Gradle, no Android Studio project. `android/README.md` covers it.

**Building**, on Linux, Windows (MSVC, MSYS2) or WSL: see `BUILDING.md`. The
short version is `cmake -B build && cmake --build build --config Release`;
zlib is the only hard dependency, and X11/Win32 and EGL are optional
capabilities the build reports on.

## Validated against the real engine, not just the sources

`--validate` proves the host reproduces what the published `.java` **says**.
That is not the same as reproducing what the **engine does**. That gap is now
closed.

The game runs under Wine, so the same calls were executed by the real 32-bit
engine and the results written out with `java.io.File`:

```
71 records compared, 0 bad
PASS - the x64 host matches the real 32-bit engine
```

### The RNG, recovered exactly

`Math.setrandseed` makes SLRR's generator reproducible, so it can be fitted
rather than guessed. Seeding the running engine and sampling gives, exactly:

```
state = state*214013 + 2531011      (mod 2^32)
rand  = (state >> 16) & 0x7FFF       <- the MSVC CRT generator
random() = (float)rand / 32767.0f
```

12 samples across two seeds, all exact. The raw sequence for seed 1 is
41, 18467, 6334, 26500 — canonical MSVC `rand()`.

**The divisor is `RAND_MAX`, not `RAND_MAX + 1`.** So `random()` can return
exactly 1.0, which makes `arr[(int)(random()*n)]` an out-of-bounds read about
once in 32,768 calls. No shipped script indexes that way — they all scale
values, where 1.0 is harmless — but a mod might, and the port has to reproduce
it either way.

This host was using `std::rand()`, whose sequence *and* range differ (glibc
`RAND_MAX` is 2^31-1), so nothing random matched the game at all. Anything
depending on it — opponent generation, the `Math.random()*100` rolls in
`GameLogic` — diverged from the first call.

### java.lang is not vanilla Java

The base classes were condensed by Invictus, and assuming Java shapes produced
wrong implementations. Measured against the engine:

| call | engine | the vanilla-Java guess |
| --- | --- | --- |
| `"abc".append(42)` | `"abc*"` — appends the **character** with that code | `"abc42"` |
| `Integer.toHexString(48879)` | `"0x0000beef"` — `0x` prefix, zero-padded to 8 | `"beef"` |
| `Float.toString` | only `(F, String)` exists | a one-arg form |
| `"notanumber".floatValue()` | `0.0`, no throw | an exception |
| `"3.25xyz".floatValue()` | `3.25` — parses the prefix | an exception |
| `"  -17  ".intValue()` | `-17` — tolerates whitespace | — |

Confirmed genuinely vanilla: `Vector3.length`, `distance`, `normalize`,
`Integer.toString`, and both `Vector3.rotate` overloads (which follow the same
-Z-forward convention as the Ypr constructors).

### Ypr.mul: composition order, solved from measurement

`Ypr.mul` mutates `this` and is non-commutative, so the order had to be
determined. The first attempt used 90-degree angles - **exactly where Euler
forms go degenerate**, and it could not distinguish any ordering. Re-probing
with non-degenerate angles and solving over every axis assignment and
multiplication order gave a unique answer:

```
R(ypr)   = Ry(yaw) * Rx(pitch) * Rz(roll)     yaw->Y, pitch->X, roll->Z
a.mul(b) = R_b * R_a                          i.e. "apply a, then b"
```

Checked against four cases - `A.mul(B)` and `B.mul(A)` (which differ, so the
order is pinned), `A.mul(identity) = A`, and `yaw .3 . yaw .4 = yaw .7`. All
twelve components match the engine to six decimals, roll included.

Extraction back to Euler, from the product `M`:

```
pitch = asin(-M[1][2])
yaw   = atan2(M[0][2], M[2][2])
roll  = atan2(M[1][0], M[1][1])
```

### RawEdit holds raw words, not floats

`getI` and `getF` read the **same four bytes** in the engine - they
reinterpret, they do not convert. This host stored floats and cast in `getI`,
which made `cfg_mem_texture_max` read as **0** instead of 1048576000, so the
Catalog memory fix would have read nothing.

That distinction is not academic: `0x3E800000` is both `0.25f` and
`1048576000`, and it is precisely what made an earlier config map record the
memory caps as a float `0.25`. `--sys` now asserts both readings of the same
address.

Fixing it also briefly broke the RawEdit-to-physics link, which is the whole
point of the store - `setF` has to resync the live multipliers, and `setI`
has to resync through the **bit pattern** rather than the integer value.
`--sys` checks that a `setF` on `WheelSilictionMult` actually reaches
`gSlictionMult`.

Confirmed from inside the running game, which settles the memory question
empirically rather than by reading the binary:

```
cfg_mem_texture_max       1048576000  = 1000.0 MiB
cfg_mem_vertex_max        1048576000  = 1000.0 MiB
cfg_mem_texture_current      4787271  =    4.6 MiB   <- 0.46% of the cap
cfg_mem_vertex_current       2357272  =    2.2 MiB
```

Runtime counters like these are tagged engine-only in the dump: observed and
printed, never compared, because the host has no equivalent and pretending
otherwise would mean inventing a value to match.

### A metric bug worth recording

Pure relative error is meaningless near zero. The engine returns `cos(pi/2)` as
`4.371e-08` where this host returns `-0.0`: identical for any purpose, but 100%
relative error. The comparison now passes on **absolute difference <= 1e-6 OR**
relative error < 1e-6, which is the usual combined tolerance.

### It found five real bugs in this host

That is the point of it. All five were invisible to `--validate`, which only
proves the host matches a transcription of the published source.

| bug | what was wrong |
| --- | --- |
| `Float.toString(F)` | **A signature SLRR does not have.** The corpus declares only `toString(F, String)`, which 32 classes call and which sat as a null-returning stub, while an invented one-argument form was implemented. |
| `System.print(String)` | Invented. The real one is `System.log(String)`. Removed. |
| `PhysicsRef.getVel`, `getAngVel`, `setStatic` | **Not invented — I had this wrong first time.** `PhysicsRef.class` declares all three as native with exactly these signatures. What is true is that the engine's registrar never registers them, so calling one aborts in the real game. Removed from the host anyway, because a host that succeeds where the engine aborts is its own divergence, and nothing in the corpus calls them. |
| `GameRef.queueEvent(I)V` | Wrong descriptor; the real one is `(ResourceRef, I, String)V`, so the event id is the **second** argument. |
| `Math.sqrt(-4)` | Host returned `0`, engine returns `NaN`. The engine at `0x0047C85C` is `fld; fsqrt; ret` with no guard, so a negative operand gives the QNaN indefinite value. A well-meant guard that diverges exactly where it matters - a NaN propagates through the physics and a 0 silently does not. |

Most share a root cause worth naming: **`natrank.py` collapses overloads**,
keying on (class, name) and ignoring the descriptor, so a native counts as
implemented even when the only implemented overload is one that does not exist.

`tools/sigcheck.py` now compares full signatures. Its first version made the
PhysicsRef mistake above, by checking against the engine's **registrar table**
as though that were the list of what exists. There are two authorities and they
are not the same:

```
native signatures declared by .class files   358
native signatures the engine registers       369
  declared but never registered               14   <- calling one aborts
  registered but declared by no class         25   <- script cannot name them
```

So it now reports three categories: **INVENTED** (no class declares it — a real
mistake), **SHADOWED** (wrong overload of a declared name), and
**UNREGISTERED** (declared by a class but never registered, where a host
implementation would succeed where the engine aborts). Currently clean on all
three.

The 14 declared-but-unregistered are latent aborts in the shipped game:

```
Chassis.getIndexedAddr, Chassis.setBuck(IIFFFF)V
System.netHost, System.netJoin, System.netLeave      <- declared multiplayer
Thread.getCurrentThread
Camera.activate, Camera.deactivate
GroundRef.remPedestrianType
PhysicsRef.getAngVel, getVel()  getVel(Vector3), setStatic
RenderRef.getPos
```

`Chassis.setBuck` is the subtle one: declared returning `V`, registered
returning `I`. The 25 registered-but-undeclared are engine natives no script
can name, so the port does not need them.

Four traps in the comparison itself, each of which produced a confident wrong
answer first: parsing from offset 0 reads `SDAT` as a length; "nothing parsed"
has to be a failure, since tracking only the worst error leaves it at 0.0 when
everything is missing; a zero-length record is a **null string value**, not
end-of-data, so treating it as a terminator truncated the dump at the first
out-of-range `String.token`; and `nan != nan`, so two agreeing NaNs score as a
mismatch forever unless compared explicitly.

Two deliberately unalike code paths, 22 records:

- **`TyreCalculations.setVars`** — a 54-case switch, if/else chains, loops,
  field access and a native call, run on three very different tyres
  (195/55R6 at 1 bar, 335/30R12 at 2 bar, 135/80R4 at 0.5 bar).
- **`Tyre.SetupRubber`** — `final static int` comparisons, an if/else chain and
  field writes, for all four compounds.

Worst disagreement is 2.4e-07, on `rub2_friction`, which is a division
(`default_fric / rubber_rigidity`) and so the place float differences surface
first. Everything else is 1e-8 or better.

This is also independent confirmation of the earlier x87-to-SSE drift
measurement, which until now rested on a reference implementation rather than
on the engine.

One thing the dump established about the compiler on the way: **it does not
enforce package-private access.** `OptionsDialog` (`java.game`) reads `Tyre`'s
unqualified `sliction`/`friction`/`loadsmooth` fields across package boundaries
and compiles clean.

### How to repeat it

`tools/hostdiff.py` parses the dump and does the comparison. The loop:

1. Instrument a script method the game can reach. The `CMD_COMPILE` handler in
   `OptionsDialog` is convenient, since its button sits at (150, 556) on the
   options screen at 1024x768.
2. Write results with `java.io.File`. `open(1)` emits an 8-byte `SDAT` header,
   then per record a `u32` length **including the NUL** followed by that many
   bytes for a string, or 4 raw bytes for a float.
3. Compile in-game, restart, press again - the first press compiles the new
   handler, the second runs it.
4. `python3 tools/hostdiff.py hostdiff.bin` — it runs `slrr_vm --hostdiff`
   itself and diffs the two. Records present on only one side count as
   failures, not as skips.

Two traps, both of which gave a confident wrong answer on the first attempt:
parsing from offset 0 reads `SDAT` as a length and finds nothing; and "nothing
parsed" has to be a failure, because tracking only the worst error leaves it at
0.0 when every value is missing - which duly printed PASS.

## What `--validate` proves

It runs `TyreCalculations.setVars(195, 55, 6, 1, 150)` out of the shipped
`.class` file — 923 nodes of real bytecode: a 54-case switch, if/else chains,
local declarations, field reads and writes, a loop, and a call into
`Math.sqrt` — then reads the five results back.

The expected values come from `reference.py`, an independent transcription of
the shipped `TyreCalculations.java` computed in float32. That reference never
touches this host or the bytecode, so agreement is a real cross-check rather
than a tautology.

```
method                 host           reference      rel.err
getTyreHeight          96.651176      96.651176      4.68e-09  ok
getTyreWidth           222.013077     222.013077     9.81e-10  ok
getContactPatchWidth   161.432831     161.432831     1.17e-09  ok
getContactPatchArea    124.302948     124.302956     6.44e-08  ok
getStiffnessRate       14.152514      14.152514      3.50e-08  ok
```

Four of five are bit-identical; the fifth differs by one ULP from float
operation ordering.

## What `--smoke` shows

Every class initialised, then every zero-argument method called, under a
per-method node budget:

| | |
| --- | --- |
| classes loaded and initialised | **1,685 / 1,685** |
| threw during initialisation | 0 |
| zero-argument methods executed | 996 |
| nodes executed | 3.3 M |
| **unknown opcodes encountered** | **0** |
| **unhandled assignment forms** | **0** |
| natives reached but not implemented | 118 |

The interpreter handles every opcode and every assignment form the corpus
actually uses. The remaining gap is **natives, not bytecode** — 118 engine
functions, which is the surface mapped in `slrr-link-map.md`.

The 13 methods that hit the node budget are loops waiting on natives that
currently return nil; they terminate once those are implemented.

## What `--wheel` shows

The vertical slice: the shipped scripts configure a wheel, and the engine's own
tyre model is evaluated from whatever they wrote.

It runs `Wheel.SetupWheel(17, 7, 35)` then `Wheel.updatevariables()` out of the
`.class` files. `Part.getWheel()` is script, not a native, so that path really
executes — `getCarRef()`, `instanceof Chassis`, a cast, and an invoke-by-name on
the cast result — before reaching the 15 `setPacejka` calls and the ten named
setters. 1,107 nodes.

Nothing in the output is hardcoded. Checks that fall out:

- `radius 0.2159 m`, which is exactly `17 * 25.4 / 2 / 1000` from `Wheel.java`
- effective mu `0.800` = the script's `setFriction(1.0)` times MethanolFuel's
  `WheelFrictionMult` of 0.8
- `P13 = 0.016` = the script's `setPacejka(13, 0.015)` plus
  `rollres * WheelRollResMult`, matching the store-back patch at `0x007C030B`

The stock no-tyre fallback sets stiffness 100, giving B = 87.5 — a tyre that
reaches peak force almost immediately and is then flat. That is the engine's
bare-rim behaviour, near-constant mu.

### Where the multipliers are applied

MethanolFuel's patch sites divide into two kinds, and the disassembly
distinguishes them, so this host does too:

| patch | effect | modelled as |
| --- | --- | --- |
| `0x007C024A` | `fmul; fstp [esi+0x1F0]` | **store-back** into P2 |
| `0x007C030B` | `fld [esi+0x74]; fmul; faddp; fstp [esi+0x21C]` | **store-back** into P13 |
| `0x007C02E3`, `0x007C02F9` | `fld; fmul` with no store | **use-site** on P4 |
| `0x007C0347`, `0x007C036D`, `0x007C025D` | `fld; fmul` with no store | **use-site** on P11, P14, P12 |

The setters therefore store raw values, `applyEngineScaling` does the two
store-backs, and `tyreForce` carries the use-site multipliers. Getting this
backwards changes the numbers without failing, which is why it is written down.

### Load sensitivity

`stiffness *= (P15 + P16) / (Fz + P16)`, applied per step. It does **not**
change peak grip — the peak of a Magic Formula is `D/Fz = P2`, independent of
`B`. It changes **cornering stiffness**, the force at small slip:

```
Fz (N)   P16=0 (off)   P16=8000      P16=2000      P16=500
1000     0.2472        0.3236        0.4578        0.5998
4000     0.2472        0.2472        0.2472        0.2472
7000     0.2472        0.1992        0.1667        0.1502
```

Every column agrees at `Fz = 4000 = P15`, which is the signature of the law and
confirms P15 is the reference load. With P16 off the ratio is flat and weight
transfer is free. With P16 small the loaded tyre gives back less than its
share — and which axle that happens on is the difference between understeer and
oversteer. **The stock fallback leaves both at zero**, so it has no handling
balance at all.

## Performance

| | |
| --- | --- |
| load 1,685 classes from disk | 0.089 s |
| execute 3.3 M nodes | 0.159 s |
| rate | **20.9 M nodes/sec** |

A wheel's script work at ~89 nodes, four wheels, four sub-steps is 1,424
nodes per frame — **68 µs, or 0.4% of a 16.7 ms frame.**

That is 30x slower than a tight-arithmetic micro-benchmark of the same
interpreter, and the reason is that fields are looked up by name through a hash
map at runtime. Resolving names to slots at link time would recover most of it.
It is not worth doing yet: the budget is already 250x larger than the need.

## What `--pac94` shows

Three things, in order.

**1. The shipped parameters read as Pacejka '94.** The 17-slot block maps to a
'94 b-set algebraically, not by fitting, and the two evaluate **bit-identically**
over Fz 500-8000 N and slip 0-0.6 (worst relative error 0.000e+00). SLRR is
already running Pacejka '94 longitudinal, with `b11 = b12 = b13 = 0`, written
with Fz factored out of BCD into B's denominator.

**2. Load sensitivity without the hack.** `b3` and `b5` *are* the load
sensitivity terms and they work; the stock data just leaves them at zero, which
is why `stiffness *= (P15+P16)/(Fz+P16)` was bolted on. Normalised at a 4000 N
reference load:

```
Fz (N)    stock (b3=b5=0)    hack P16=2000      '94 b5=0.00012
1000      0.2472             0.4578             0.3455
4000      0.2472             0.2472             0.2472
7000      0.2472             0.1667             0.1743
```

Migration recipe for an existing mod tyre: map the block to a b-set, pick `b5`,
then scale `b4` by `exp(b5*FzRef)`. Unchanged at the reference load, nothing
else retuned. `migrateB94LoadSensitivity` does this.

**3. What the legacy block cannot express** — camber, aligning moment, the
vertical shift, E asymmetry, a separate lateral set, combined slip. Using a
published 195/60 HR15 a-set and c-set:

```
slip(deg)  Fy (N)         Mz (Nm)
0.0        -33.5          -6.2
4.0        3212.3         -55.1
10.0       4034.3         -7.8
12.0       4029.0          2.1
```

Mz peaks at 4 degrees while Fy peaks at 10, then collapses and crosses zero.
That is the pneumatic trail shortening as the patch saturates, and it is what
steering feel is made of. The legacy model has no term for it.

## Pacejka '94: units and entry points

Getting this wrong is the usual way a '94 port fails, so `pacejka.h` converts
nothing silently and each entry point states its convention.

| | Fz | slip angle | slip ratio | camber |
| --- | --- | --- | --- | --- |
| published a/b/c tables | **kN** | **degrees** | **percent** | **degrees** |
| SLRR's own 17-slot block | **N** | **radians** | ratio | n/a |

- `pac94Lateral` / `pac94Long` / `pac94Align` take published-table units.
- `pac94LateralSI` / `pac94LongSI` take engine units and convert at the boundary.
- `legacyToB` is exact **in engine units**. Its output must not be handed to a
  published-table coefficient set, or the reverse.

Validated against three published road-tyre sets (Alpine 225/45 ZR17,
195/60 HR15, 225/60 HR16): peak mu 0.91-1.13 falling with load, peak slip angle
7-11 degrees, cornering stiffness 574-1903 N/deg rising with load, and Mz
peaking well before Fy. All in the expected ranges for road tyres.

### New natives

SLRR gives script no way to reach a full Pacejka set, so the host adds four.
Mods ship as added files with their own `.class`, so new natives are the right
extension path, and CRC's table-driven `setPacTable` is the precedent.

```
java.game.parts.WheelRef.setPacA(IF)V     lateral  a0..a17
java.game.parts.WheelRef.setPacB(IF)V     longit.  b0..b13
java.game.parts.WheelRef.setPacC(IF)V     aligning c0..c20
java.game.parts.WheelRef.setCamber(F)V    inclination angle, radians
```

Setting an a- or b-set flips that axis onto the '94 path. Until a script does,
behaviour is bit-identical to the legacy curve.

## Do the tyres need restructuring? Yes — `--compounds`

Five defects, each measured rather than asserted. Run
`slrr_vm <dir> --compounds tyres` to reproduce.

### 1. No compound ever peaks

```
compound             C        peak mu   slide mu  falls?
street (hard)        0.342    0.701     0.702     NO
sport (medium)       0.364    0.764     0.765     NO
supersport (soft)    0.374    0.827     0.829     NO
drag radial          0.354    0.883     0.885     NO
```

For a Magic Formula the force at large slip tends to `D*sin(C*pi/2)`. With
`C < 1` that is *below* the peak only in the sense that there is no peak: the
curve rises monotonically to an asymptote. **Every shipped compound has
C between 0.34 and 0.37, so none of them ever lets go.** There is no limit to
drive past, and that is the single largest handling defect in the game. It is
one parameter.

`C` comes from `setSliction`, and `Tyre.java` sets it from
`sliction * slic_mul * patch` = `0.695 * 0.6 * 0.82`. The `slic_mul = 0.6`
field is what pushes it under 1.

### 2. Cornering stiffness is the same for every compound

`Tyre.java` computes `stiffness = 20 + Calc.getStiffnessRate()/5`, and
`getStiffnessRate` is a function of **tyre geometry only** — section width,
aspect ratio, rim width, pressure, load. Nothing about the rubber enters it. A
drag radial and a hard street tyre of the same size are equally stiff.

### 3. The compound spread is compressed to a quarter of its range

At the end of `SetupRubber`:

```java
friction = (1.3 + (friction - 1.0) * 0.35) * 1.15;
```

`rubber_rigidity` spans 1.000 to 0.550, which is an **82%** spread in raw
friction. That line squashes it to **22%**. The `1.3`, `0.35` and `1.15`
constants have no physical meaning; they are the signature of tuning by feel
against a model that had no load sensitivity.

### 4. Six of seventeen `setPacejka` writes are dead

`Tyre.SetInflation` writes all 17 slots, then immediately calls
`setFrictn_x`, `setLoadSmooth`, `setMaxLoad`, `setStiffness`, `setFriction` and
`setSliction` — which overwrite slots 12, 14, 11, 4, 2 and 0. The shipped
comments ("doesn't do anything", "setFriction") are someone discovering this
by experiment. Two aliased APIs write the same storage with different scaling
rules, and the later call wins.

### 5. One number sets grip, price and prestige

```java
friction                 = default_fric / rubber_rigidity;
value                   /= rubber_rigidity;
brand_new_prestige_value = 25.0 / rubber_rigidity + tyre_width/10.0 - 20.0;
```

So a grippier compound is necessarily more expensive and more prestigious.
There is no way to author a cheap grippy tyre or an expensive hard one, which
closes off most of the interesting content design.

### The restructure: compounds become data

`tools/tyrefit.py` designs a tyre from properties anyone can reason about —
peak grip, the slip angle it peaks at, how much grip is left while sliding, how
much is lost per kN of load — and solves for the Pacejka coefficients. It emits
a `.tyre` file per compound, in published-table units so a real coefficient set
can be pasted in unchanged.

The same four compounds, redesigned:

```
compound             C        peak mu   slide mu  peak deg   falls?   N/deg
street_hard          1.315    0.950     0.854     8.52       yes      1249
sport_medium         1.365    1.100     0.949     7.52       yes      1524
supersport           1.430    1.300     1.049     6.52       yes      1931
drag_radial          1.287    1.120     1.028     9.53       yes      1383
```

37% mu spread instead of 26%, every one peaks and lets go, and stiffness
finally differs by compound. Load sensitivity comes from `a1`:

```
Fz (kN)    peak mu    peak deg   N/deg
1.0        1.202      6.68        469
4.0        1.100      7.52       1524
8.0        0.964      10.55      1905
```

Grip falls and the peak moves later as load rises; stiffness rises then
saturates. All three are what a real tyre does, and all three fall out of the
coefficients rather than being bolted on. **P15/P16 are set to zero and not
needed.**

One honest constraint: peak mu, peak slip angle, stiffness and tail fraction
are **not independent** — `B*C*D = BCD` ties them together. You can specify any
three; the fourth follows. `tyrefit.py` prioritises peak slip angle and lets
stiffness land where the model puts it.

A script picks a compound by name:

```
java.game.parts.WheelRef.loadTyre(Ljava.lang.String;)I
```

which reads `tyres/<name>.tyre`, installs the a/b/c sets and the limits, and
zeroes P15/P16. Adding a compound is adding a file — which is the same
drag-and-drop rule the rest of the project follows, and it means content scales
without touching script.

## Verified end-to-end: `--tyrec`

The breakaway fix has been applied to `Tyre.java`, compiled **by the game's own
in-engine compiler**, and the resulting class executed here. `--tyrec` runs the
shipped `Tyre.SetupRubber` for each compound, reads back the `sliction` field it
sets, and reports the shape factor. Nothing in it is hardcoded from reading the
source, so it reports whatever `Tyre.class` currently contains.

Stock install:

```
compound             sliction   C          cap      slide    breakaway
street (hard)        0.4170     0.3419     0.5117   1.0000   NO - monotonic
sport (medium)       0.4440     0.3641     0.5412   1.0000   NO - monotonic
supersport (soft)    0.4560     0.3739     0.5542   1.0000   NO - monotonic
drag radial          0.4320     0.3542     0.5282   1.0000   NO - monotonic

0 of 4 compounds break away
```

After `slic_mul 0.6 -> 2.22` and `fric_mul 1.4 -> 1.06`, recompiled in-game:

```
street (hard)        1.5429     1.2652     1.0000   0.9145   yes
sport (medium)       1.6428     1.3471     1.0000   0.8550   yes
supersport (soft)    1.6872     1.3835     1.0000   0.8240   yes
drag radial          1.5984     1.3107     1.0000   0.8833   yes

4 of 4 compounds break away
```

Both halves land. Every compound now peaks and falls, and `cap` goes from
0.51-0.55 to 1.000 — the tyres reach the grip their `D` term asks for instead
of about half of it.

The measured stock values match the ones derived by static analysis
(0.342 / 0.364 / 0.374 / 0.354) to four decimals, and the fixed values match
`slrrfix.py`'s predictions to within 0.003 on every compound.

One bug this mode caught in itself, worth recording: the compound selector
compares `RT` against `final static int` constants (`tcSTREET=0`, `tcSPORT=1`,
…). The first version did not call `runStaticInit`, so those read 0, `RT=0`
matched `tcSPORT`, and three of the four compounds fell through to the default
— which looked like three identical compounds rather than a missing
initialiser.

## Fixing it in the real game, with no host — `tools/slrrfix.py`

The `C < 1` finding does not need any of this host to be useful. It is one
coefficient in `Tyre.java`, and `slrrfix.py` computes the exact field values:

```
python3 tools/slrrfix.py
```

`C` does two jobs, which is the trap. Below 1 it also **caps the peak** at
`sin(C*pi/2)`, so the shipped compounds deliver only 51-55% of the grip their
`D` term asks for. Raise `C` past 1 and grip nearly doubles as a side effect,
so the fix is a **pair**: raise `slic_mul`, scale `fric_mul` down to match.

```java
float slic_mul = 2.22;    // was 0.6  -> C 1.27-1.39, every compound now peaks
float fric_mul = 1.06;    // was 1.4  -> holds peak mu roughly where it was
```

Both are global, so one pair is a compromise; `slrrfix.py` also prints the
per-compound ideals, which need `sliction`/`friction` moved into `SetupRubber`
alongside `rubber_rigidity`. That restructure has a second benefit: it
decouples grip from price and prestige, which all three currently share.

And it is testable with no file edits at all, because two `.data` entries scale
exactly these quantities:

```java
RawEdit.SetFloatOnRawAddress( RawEdit.Address_F_WheelSilictionMult, 3.80 );  // 0x617FC8, scales C
RawEdit.SetFloatOnRawAddress( RawEdit.Address_F_WheelFrictionMult,  0.41 );  // 0x618710, scales D0
```

Bound to two keys, that sweeps `C` from 1.0 to 1.6 while driving. Full
write-up in `slrr-breakaway-fix.md`.

## A correction: the Racer Sv mapping was wrong

Worth stating plainly, because an earlier version of `tools/racerpac.py`
shipped with it and the numbers it produced were delivered.

Racer stores `a0..a10, a111, a112, a12, a13` for the lateral set. The extractor
mapped those last four slot-for-slot onto the '94 Sv terms -
`a11=a111, a12=a112, a13=a12, a14=a13` - reasoning that Racer has exactly four
coefficients after `a10` and the 18-coefficient '94 Sv needs exactly four. The
count matched. The physics did not:

| | old mapping | corrected | real tyres |
| --- | --- | --- | --- |
| camber stiffness at Fz = 4 kN | 283 N/deg | 55 N/deg | tens of N/deg |
| as a share of cornering stiffness (1514 N/deg) | 19% | 3.7% | a few percent |
| sign of -3 deg camber on Fy | **reduces** by 795 N | increases by 163 N | increases |

Wrong by about 10x *and* backwards. Negative camber increases lateral force on
the loaded wheel; that is the whole reason to run it.

`a111` is the standard '94 `a11`, the `Fz*gamma` coefficient, and Racer's `a12`
and `a13` are the standard `a12` and `a13`:

```
Sv = a111*Fz*gamma + a12*Fz + a13
```

In the 18-coefficient form `pacejka.cpp` implements,
`Sv = a11*Fz + a12 + (a13*Fz + a14)*gamma*Fz`, that is `a11` = Racer `a12`,
`a12` = Racer `a13`, `a13` = 0, `a14` = Racer `a111`.

`a112` is now left **unmapped**. It has no slot in the '94 form, and inventing
one is what caused the error; it is recorded in each file's header instead.

All 14 cars use the `a111`/`a112` naming, so all 15 extracted `.tyre` files
were affected and have been regenerated, measured-behaviour headers included.
What was **not** affected: `a0..a10`, the whole b-set and c-set, and therefore
every shape-factor conclusion - the `C` comparison that produced the breakaway
finding reads `a0`/`b0` only, and SLRR's own coefficients never went through
this code at all.

## Per-axle compounds

Real cars run different tyres front and rear, and all four front/rear pairs
extracted from Racer do differ. SLRR's model is one compound per car, so
`Chassis.loadTyreSet(name)` adds the axle split: it looks for
`<name>_front.tyre` and `<name>_rear.tyre`, falls back to `<name>.tyre` for
either side that is missing, and returns how many wheels received a compound
so a script can tell a partial application from a total failure.

Which wheels are front is **not** assumed. `Chassis.UpdateCamber` settles it:

```java
if (wheel_i == 0 || wheel_i == 1)
    sus.camber = WheelRotYF;      // front
else
    sus.camber = WheelRotYR;      // rear
```

So 0 and 1 are the front axle, 2 and 3 the rear, and index order is FL, FR,
RL, RR. (Left from right is `pos.x < 0`.)

The asymmetry is often in the **longitudinal** set rather than the lateral
one. The D1 car `racer_drift_ken_maeda` shares every lateral coefficient
between axles and differs only in `b0` (1.30 front, 1.35 rear) and `b2` (1450
front, 1400 rear). An earlier version of the `--sys` test compared `a0` alone
and reported a failure on a correct split for exactly that reason; it now
compares both whole sets.

`loadTyreSet` is an SLRR 3.0 addition, so the shipped `Chassis.class` does not
declare it and no existing script can call it. It becomes script-callable when
a mod ships a `Chassis.class` declaring

```java
public native int loadTyreSet(String a0);
```

which is the same drag-and-drop route `WheelRef.loadTyre` takes - an added
file, nothing replaced. `vm.callNative()` lets the host exercise such a native
before that declaration exists, which is how `--sys` tests it.

### Chassis.getWheel returned null to 113 classes

Worth recording as a bug this round fixed. `Chassis.getWheel` is the
most-referenced native in the entire corpus - 113 of the 1,692 shipped classes
name it - and the host's wheel list was never populated, so it returned null to
every one of them. The engine's chassis gets its wheels during part assembly;
with no part assembly here, the host now creates them on first request.

Four is not a guessed default: every SLRR chassis is a four-wheeler and
`UpdateCamber` indexes exactly 0..3.

## Tyre data, anchored on measured sets

`tyres/` holds the compound ladder, and `tools/tyrefit.py` regenerates it from
target properties. Every file carries its provenance in the header, because the
difference between a measured fit and someone's estimate matters.

### Where the numbers come from

| | source | status |
| --- | --- | --- |
| street mu, load sensitivity | Bakker, Nyborg & Pacejka, **SAE 870421** (1987) | **measured** |
| sport mu, load sensitivity | TNO MF5.2 205/60R15, converted | measured, provenance unverified (forum repost) |
| slick mu | Genta textbook set | not a measured fit |
| semi-slick, drag radial, winter | reasoned from published category ranges | **estimates** — no published '94 set exists for these |
| Mz shape | SAE 870421, peak terms scaled by mu ratio | measured shape, approximated scaling |

`tyres/sae870421_street.tyre` is the measured set itself, with the paper's test
conditions in the header (70 km/h cornering, alpha -10..+14 deg, Fz 2/4/6/8 kN,
camber -5/0/+5; 60 km/h braking, kappa 0..100%).

### The ladder

```
compound        C      Ys/D    mu_y   peak deg  N/deg   mu_x   peak %
winter          1.256  0.920   0.850  11.0       965    0.950  13.9
street_hard     1.301  0.890   0.960   8.0      1372    1.100  10.9
sport_medium    1.331  0.879   1.100   7.0      1688    1.220   9.9
semi_slick      1.410  0.800   1.350   5.5      2417    1.450   9.0
racing_slick    1.430  0.780   1.700   4.5      3637    1.800   8.0
drag_radial     1.287  0.900   1.000  10.0      1173    1.750  13.0
```

Checks, all against published expectations:

- **`Ys/D = sin(C*pi/2)` in 0.78..0.92**, against a published band of 0.75..0.90.
  This is the single most useful diagnostic on a set: at `C <= 1` it is 1.0 and
  the tyre never breaks away, and above `C = 2` it goes negative.
- **mu by category** matches the published ranges: hard street 0.9-1.0, UHP
  summer 1.0-1.2, semi-slick 1.2-1.5, slick 1.5-2.0.
- **peak slip angles** 4.1-13.2 deg, against published 3-5 slick, 4-6
  semi-slick, 7-10 street.
- **peak slip ratios** 7.5-14.5%, against published 5-15%.
- **Mz peaks at 0.50 of the Fy peak angle** at reference load, which is the
  published relationship, drifting 0.40-0.55 across the load range as the Mz
  peak moves later with load.
- **drag radial** has longitudinal mu 1.75 against lateral 1.00, and the lowest
  cornering stiffness of the performance compounds — the soft sidewall that
  helps a launch costs lateral stiffness.

The MF5.2 fit's lateral `C` of **2.13** is deliberately not copied. Above
`C = 2` the asymptote turns negative and the curve only stays positive through
careful `E` work; a real measured fit can sit there, but it is a poor default.

### Real sets from Racer (racer.nl)

`tyres/racer/` holds **15 Pacejka sets extracted from freely distributed Racer
car packages**, by `tools/racerpac.py`. Racer stores a/b/c sets directly in
`car.ini` in the published-table convention, so no conversion is needed. Each
file carries its measured behaviour and its provenance in the header.

Categories covered, which is what the published literature could not supply:

| set | a0 | mu_y | peak deg | slide/peak | N/deg | mu_x | peak % |
| --- | --- | --- | --- | --- | --- | --- | --- |
| Alfa Romeo 155 (touring slick) | 1.55 | 1.531 | 5.84 | **0.694** | 2709 | 1.480 | 9.0 |
| Ferrari F2002 (F1 slick) | 1.50 | 1.680 | 7.35 | **0.747** | 2061 | 1.660 | 8.5 |
| Ferrari F189 (F1 slick) | 1.52 | 1.904 | 8.21 | **0.732** | 2061 | 2.000 | 9.4 |
| Ferrari 333SP (prototype) | 1.69 | 1.942 | 7.55 | **0.531** | 2088 | 1.750 | 21.5 |
| D1 drift x8 | 1.30 | 1.10-1.25 | 10.4-11.8 | **0.917** | 1514 | 1.07-1.27 | 9-12 |
| Fiat Punto Dragger | 1.20 | 1.199 | 20.02 | **0.969** | 867 | 1.161 | 46.2 |
| Dragster | 1.69 | 1.688 | 27.35 | **0.726** | 500 | **3.599** | 150 |

### Sliding/peak is the handling-character dial

That column is the useful discovery. It equals `sin(C*pi/2)`, so one
coefficient sets it, and the real data separates cleanly by what the car is
for:

```
0.53 - 0.75   racing slick     sharp falloff, snappy, punishing
0.69          touring slick
0.92          D1 drift         keeps grip deep into a slide: sustainable
0.97          drag             almost no falloff
1.00          SLRR as shipped  no breakaway at ALL
```

SLRR's shipped compounds all have `C < 1`, which puts them at **1.00** — past
the peak the force never falls, so there is no limit to drive past. That single
number is the mechanism behind the floaty feel, and it is also why the game has
never had a usable drift model: a drift needs grip that falls off *and then
stabilises*, which is what 0.92 gives you.

Feeding the measured slide ratios back through `solve_C` reproduces the
authors' own `a0` values to within a few percent, which is a good check on the
inversion:

```
slide 0.73 -> C 1.479   against the Ferraris' 1.50-1.52
slide 0.69 -> C 1.516   against the Alfa's 1.55
slide 0.92 -> C 1.256   against the D1 cars' 1.30
```

### Two more things the Racer data settled

**Mz peaks earlier than the literature says.** All 15 sets put peak aligning
moment at **0.22-0.41** of the peak-Fy slip angle (race cars 0.28-0.41, drift
cars 0.22-0.25). None reaches the commonly quoted 0.5. `tyrefit.py` now targets
0.35.

**The direction the peak drifts with load is set by `a4`.** The D1 cars use
`a4 = 10` kN, above their operating range, so cornering stiffness keeps climbing
faster than the peak and the peak slip angle *falls* with load (15.4 deg at
2 kN to 9.7 deg at 6 kN). With `a4` below the range it rises instead. Worth
knowing, because for a drift car the falling behaviour is arguably what you
want: more predictable the harder the tyre is loaded.

### Caveats on the Racer sets

Community-authored sim data, not measured fits — peak values and curve shape
are what each car's author tuned for feel. Two are plainly non-physical and
labelled so in their headers: the Dragster reaches longitudinal mu **3.599 at
150% slip** with a *positive* `b1` (grip rising with load), and the Punto
Dragger peaks laterally at 20 degrees. Useful as upper bounds, not as tyres.
Take the *relationships between categories* as the signal, not any single
absolute.

Also: Racer comments inline after a value (`a3=3200;2800`). Anything parsing
these files must strip that or it silently loses the coefficient, which cost me
an afternoon's wrong numbers on the Alfa.

### What the TTC data added

`tyres/ttc_fsae_slick_REFERENCE.tyre` is converted from
`doc/examples/ttc/obfuscated.tir` in `teasit/magic-formula-tyre-library`
(GPL-3.0, archived) — an MF 6.1.2 fit to FSAE Tire Test Consortium
measurements, de-identified by that library's author to satisfy the TTC
licence. `tools/mf61to94.py` does the conversion, and the zero-camber terms
convert **algebraically rather than by fitting**, because the two models share
structure:

```
peak         MF6.1 mu = PDY1 + PDY2*dfz     ->  a1 = 1000*PDY2/Fz0,  a2 = 1000*(PDY1-PDY2)
lat. stiff   MF6.1 K  = PKY1*Fz0*sin(PKY4*atan(Fz/(PKY2*Fz0)))
             '94   BCD = a3*sin(2*atan(Fz/a4))
             identical when PKY4 = 2  ->  a3 = |PKY1|*Fz0*pi/180,  a4 = PKY2*Fz0
long. stiff  MF6.1 K  = Fz*PKX1*exp(PKX3*dfz)
             '94   BCD = b4*Fz*exp(-b5*Fz)  ->  b4 = 10*PKX1*exp(-PKX3),  b5 = -PKX3/Fz0
```

The obfuscation blanked `WIDTH`, `ASPECT_RATIO` and the load/pressure/slip
ranges but left every coefficient, and what remains identifies the regime:
`UNLOADED_RADIUS` 0.2025 m (~16 in), `NOMPRES` 97000 Pa (14.1 psi), `FNOMIN`
2750 N, `LONGVL` 10 m/s. That sits inside the Round 9 run guide's envelope
(slip-angle sweeps at 25 mph over a 12/10/14/8 psi ladder, camber sweeps at
zero slip, slip-ratio sweeps for drive/brake).

**Two findings from it are used. The absolute values are not.**

Converted, the set peaks at **14.5 degrees** of slip angle, which is not
physical for an FSAE slick — those peak near 4-6. Several source coefficients
also sit on exactly round numbers (`PCX1 = PCY1 = 1.5`, `PKY4 = 2`,
`PDY3 = 10`, `PDX3 = 15`), which reads as fitting bounds or obfuscation rather
than measurement. So peak mu and cornering stiffness from it are unreliable and
the file is kept for comparison, not to ship.

What does survive:

1. **Load sensitivity is strongly asymmetric: -11.7% lateral against -32.9%
   longitudinal per +100% load, a factor of 2.8.** A ratio survives scaling
   far better than an absolute, and the direction is physically right.
   Every generated compound now carries that split instead of reusing one
   figure for both axes:

   ```
   Medium compound sport tyre
   Fz kN    mu_y      mu_x      drop from 2 kN
   2        1.152     1.366     y  +0%   x  +0%
   4        1.100     1.220     y  -5%   x -11%
   8        0.996     0.929     y -14%   x -32%
   ```

   It matters most where load transfer is largest. A drag radial on launch
   loses longitudinal grip considerably faster than a symmetric model predicts.

2. **Cornering stiffness saturates at 1.63x the nominal load**
   (`PKY2 * FNOMIN` = 4.47 kN against a 2.75 kN nominal), which is where `a4`
   is now placed and which independently supports the ~2x reference load the
   ladder was already using.

A licence note, since it affects what you can ship: the library is GPL-3.0, so
**no code from it is used here** — only the derived coefficient values, from a
file its author published specifically as TTC-licence-compliant de-identified
data. If derived values ship, attribute them.

### A caveat the published set exposed

`tyres/sae870421_street.tyre` has `a4 = 1.82` kN, and since
`BCD = a3*sin(2*atan(Fz/a4))` peaks exactly at `Fz = a4`, that puts the
stiffness peak below nearly the whole operating range. Running it:

```
Fz kN   mu_y    peak deg   N/deg
2       0.967    6.17      1073
4       0.923   11.82       813
6       0.878   19.45       599
```

mu tracks the paper's own `1.011 - 0.0221*Fz` exactly, so `a1`/`a2` are sound.
But cornering stiffness **falls** by 44% and the peak drifts to 19 degrees,
where real stiffness rises and saturates. Treat `a4 = 1.82` as suspect — the
value reached us through a course note rather than the paper — and note MF5.2's
equivalent is ~13 kN. The generated compounds hold `a4` near twice the
reference load, which is why they drift 7-10 deg instead of 6-19.

### Not independent

`B*C*D = BCD` ties peak mu, peak slip angle, shape factor and cornering
stiffness together. Specify any three and the fourth follows. `tyrefit.py`
prioritises peak slip angle, which is why the slick lands at 3637 N/deg: a
1.7 mu tyre peaking at 4.5 degrees has to be that stiff. Raise the peak angle
if that feels too sharp.

## Combined slip

Pacejka '94 defines none of its own — ADAMS's implementation is an MSC in-house
addition. Both methods are provided; **the similarity method is the default
recommendation.**

Semi-slick at Fz = 4 kN, pure-slip maxima Fx 5800 N, Fy 5400 N:

```
kappa%  alpha  | ellipse              | similarity           | |F|
3.0     6.4    | Fx 3934  Fy 3968     | Fx 1533  Fy 4998     | 5588 / 5228
9.0     3.2    | Fx 4065  Fy 3852     | Fx 4817  Fy 2617     | 5600 / 5482
```

At 3% slip ratio and 6.4 degrees of slip angle the ellipse returns near-equal
force on both axes totalling 5588 N — **more than either axis can produce
alone**. It only rescales once the pair leaves the envelope, and it takes no
account of slip ratio reshaping the lateral curve, which is what produces abrupt
snap-oversteer on corner exit. The similarity method normalises slip by each
axis's own peak-slip value, saturates once on the combined slip length, and
projects back along the slip direction, so the magnitude stays near the friction
limit and the direction follows the slip.

The `(1 + kappa)` division some similarity variants use is deliberately omitted:
it blows up as `kappa` approaches -1, which is a locked wheel.

## Implementation guards

Three fixes the research prompted, all of which were real gaps:

- **`E` is clamped to 1.** Above it the curve is no longer monotone in `x`: it
  folds back and can show spurious extra peaks. MF5.2 clamps it the same way.
- **Load floor plus an epsilon on `C*D`.** `B = BCD/(C*D)` divides by the peak,
  and the peak goes to zero with load, so a light or airborne wheel divided by
  nearly nothing. There is now a 50 N floor and an epsilon on the denominator.
- **`D <= 0` returns zero force.** A negative `a1` or `b1` eventually drives the
  peak negative past the fitted load range, which would otherwise produce force
  pointing the wrong way.

## Constructor chaining: where a reimplementation breaks

A community tip pointed at this, and it was right on both counts: *"the problem
is going to be classes that have certain natives and arguments passed that
involve super(...)"*, and *"Invictus stripped out a lot of base classes ... even
stuff that's in SL's String.java, not all that is vanilla to the full
equivalent."*

Both are true here, and both were bugs in this host.

### Overload selection had to move to runtime types

A `new` site carries **only the type, not the constructor descriptor**. The
host resolved `<init>` by argument *count*, which is fine until two overloads
share an arity. Eleven corpus classes do:

```
Vector3   <init>()  (FFF)  (Vector3)  (Ypr)      <- two of arity 1
Ypr       <init>()  (FFF)  (Ypr)  (Vector3)  (Vector3,Vector3)
Thread    <init>()  (String)  (Runnable)  (Runnable,String)
Float     <init>(F)  (String)
GameRef   three overloads of arity 4
RenderRef three overloads of arity 3
```

`Vector3` and `Ypr` each take one argument of the other's type, so picking by
arity silently built the wrong object. `VM::resolveByArgs` now scores
candidates against the **runtime** argument types - exact class beats subclass
beats "both objects", with `Int`/`Flt` interchangeable at a small penalty
because this dialect passes integer literals to float parameters constantly.

### Three constructors are native, and two were stubs

```
Vector3.<init>(Ypr)
Ypr.<init>(Vector3)
Animation.<init>(RenderRef, ResourceRef)
```

The engine builds a rotation matrix for the first two (`0x00482020` calls
through `0x551C70` and `0x54ECD0`), so the convention was **measured from the
running engine** rather than read out of the matrix code:

```
yaw 0    pitch 0    -> ( 0,       0,    -1)
yaw 90   pitch 0    -> (-1,       0,     0)
yaw 0    pitch 90   -> ( 0,       1,     0)
yaw 45   pitch 30   -> (-0.61237, 0.5,  -0.61237)
```

which is `x = -sin(yaw)cos(pitch)`, `y = sin(pitch)`,
`z = -cos(yaw)cos(pitch)`. **Forward at rest is -Z**, and roll does not affect
a direction vector. The inverse measured as `yaw = atan2(-x,-z)`,
`pitch = asin(y)`, `roll = 0`. Both match to five decimals on every probe, and
`--sys` checks them.

One caveat worth keeping: the inverse normalises its input, which was *not*
measured - every probe used a unit vector. `asin` of a magnitude above 1 is
NaN, so something has to normalise, and this is the only sensible choice.

`Animation.<init>` remains a stub; it needs a render context.

## Natives: 160 of them are dead

`tools/natrank.py` counts, across all 1,692 shipped `.class` files, how many
distinct classes reference each native. The answer reframes the remaining work:

```
declared natives      355     (overloads collapsed)
referenced by script  195     <- 160 are never called by ANY shipped class
  implemented         113
  class-deps covered  753 of 917   = 82.1%
```

Note the host banner reports different figures (163 of 367). It counts every
declared entry, overloads separately, including the 160 nothing references.
This tool answers the other question - how much shipped script is unblocked -
so its numbers are smaller on purpose.

Nearly everything still outstanding is renderer, audio and the resource
system: `Text`, `GfxEngine`, `Viewport`, `Camera`, `RenderRef`, `SfxRef`,
`ResourceRef`. That is the part of the boundary this host deliberately does
not cross.

So the port does not need 355 natives. It needs 195, and the ranking says
which ones in what order - a native referenced by 29 classes blocks 29 classes
regardless of how few times each one calls it.

What is left, by subsystem:

```
28 deps   7 fns   GfxEngine      flush, video playback
19 deps   5 fns   Text           colour, layout
19 deps  10 fns   Viewport
15 deps   9 fns   GroundRef      road queries        <- not presentation
15 deps   7 fns   ResourceRef    mesh scaling, duplication
14 deps   6 fns   RenderRef      lights, matrices
```

`GroundRef` is the only group left that is not presentation, and it needs a
road network to answer against.

`Input` is done, and two of its natives are backed by real data rather than
stubbed. `getDeviceName(i)` answers from the game's own
`save/controls/active_control_set`, so a script enumerating devices sees what
the game last saw:

```
Input.getDeviceName(0) -> "SysKeyboard"
Input.getDeviceName(3) -> "Controller (XBOX 360 For Windows)"
```

Axis reads return neutral and no key is ever down, because returning anything
else would make a headless run drive the car. `getPickedPos` returns null
rather than a zero vector, since a zero vector reads as a valid hit at the
world origin.

### A note on measuring this

Three earlier versions of the coverage check in `natrank.py` were each wrong in
a different way, and each silently **under**-reported: a line-anchored regex
missed registrations that wrap across lines; a quote-splitting parse missed
signatures built from adjacent string literals; and matching on
`registerNative` missed `wheel.cpp`'s local `set1(sig, slot)` helper entirely.

It now scans for signature-shaped string literals instead, so a native counts
as implemented however it reaches the VM. `natives_gen.cpp` is excluded by
name, since it carries every declared signature as a literal and would
otherwise report 100% forever.

### What went in this round

`java.lang.Thread` was the best ratio in the table - 4 functions for 50
classes. It runs **cooperatively**: `start()` resolves `run()` on the
receiver's class and invokes it to completion. That is a real semantic
difference from the engine's OS threads, correct for the fire-and-forget way
the shipped scripts use it and wrong for anything expecting to interleave.
Making it preemptive means suspendable interpreter frames, which is a change
to `exec()` rather than to a native, so it is not smuggled in behind one.
`isAlive()` answers from the same record, so a script polling it terminates
instead of spinning.

Also `FindFile` (whole-listing iteration, so deleting during a walk cannot
invalidate it), the rest of `java.io.File`, `java.lang.System`,
`java.lang.Object`, `GameType` timers and callbacks, `SfxTable`, and
`WheelRef.setArm`/`setHub`, the `Chassis` sfx-table accessors, `Vehicle`,
`GameRef`, and `File.readResID` - which turned out to answer the resource-id
question outright; see `slrr-resource-ids.md`.

`getSpeedSquare` at `0x00480500` deserves a note: it is the same
sum-of-squares sequence `setArm` uses but with **no** `fsqrt`, so it really
does return the squared speed. A host that helpfully returned the speed would
make every script threshold wrong by a square.

### The file string format, checked against the engine's own output

`readString`/`write(String)` needed the on-disk layout exactly right, because
guessing it corrupts save files. Disassembling `write(String)` at `0x00485FD0`
shows `repnz scasb` with `ecx = -1` followed by `not ecx`, which yields
`strlen + 1`, and that count is written as a `u32` ahead of exactly that many
bytes - so **the stored length includes the terminating NUL**. A null string
writes a zero count and no payload, which is the case `readString` tests for
at `0x00486060`.

That is a claim about someone else's binary, so `--sys` tests it against a
file the engine itself wrote, `save/controls/active_control_set`:

```
len=12  SysKeyboard                              ok
len=9   SysMouse                                 ok
len=20  Wireless Controller                      ok
len=34  Controller (XBOX 360 For Windows)        ok
len=40  6 axis 14 button device with hat switch   ok
string format : len = strlen+1, NUL included - CONFIRMED (5/5 strings)
```

Each length is exactly `strlen + 1`, and the byte at `len-1` is the NUL. Had
the engine stored a bare `strlen`, that byte would be the first character of
the next field.

### setArm, decoded rather than guessed

`setArm(tag, px, py, pz, ax, ay, az)` is a suspension link's inboard pivot and
its axis. From `0x00441770`:

```
+0x234 = tag                              stored verbatim
+0x244 = px + origin.x
+0x248 = (py + origin.y) - hubDrop        Y only
+0x24C = pz + origin.z
if |axis| != 0:  +0x238..+0x240 = axis / |axis|
```

The zero test is a plain `fcom` against the `0.0` at `0x005E73CC` and the
divisor is the `1.0` at `0x005F08F0` - both read out of the binary, because a
tolerance there would change which axes get normalised. A zero-length axis
leaves the previous axis in place; that is the engine's behaviour, not an
error.

No WheelRef native writes `+0x38` or `+0x3C`, so the engine sets them when the
chassis mounts the wheel. Only their sum is observable from script, so it is
modelled as one field rather than inventing a split. `setInstantCenter`
re-bases its pointer mid-function and is left alone rather than guessed at.

## Natives

Every native the corpus declares is registered, so none can silently return
nil where script expects a number:

| | |
| --- | --- |
| declared by the corpus | 364 |
| real implementations | 100 |
| type-correct stubs | 264 |
| **reached but unregistered** | **0** |
| stubs actually reached at runtime | 81, in 44,679 calls |

`--smoke` prints the reached stubs ranked by call count, which is the priority
order for the rest. The top entry, `Thread.sleep` at 30,473 calls, is the
game's background script threads looping — correct behaviour, not a gap.

Implemented for real: `Math`, `String`, `Integer`/`Float`, `Vector3` (length,
distance, normalize, both rotates), `Object`, `System` time and logging, `File`
I/O against the real filesystem, the `Part`/`Chassis` data model,
`ResourceRef` handles and children, `PhysicsRef` pose and velocity, all of
`WheelRef`, and **`RawEdit`** — backed by a store seeded from `Slrr_GI.exe`'s
real `.data` and wired to the live physics multipliers, so script-side tuning
changes host behaviour exactly as it changes the game's.

## Layout

```
src/tufa.h|.cpp     container reader: CONS, FILD, MTHD, CLSS, TREE
src/vm.h|.cpp       class table, linking, object model, interpreter
src/natives_gen.cpp generated type-correct defaults for all 364 natives
src/natives_core.cpp maths, strings, vectors, file I/O, part/chassis, RawEdit
src/wheel.cpp       WheelRef, the legacy tyre model, the '94 paths
src/pacejka.cpp     Pacejka '94 lateral/longitudinal/aligning, combined slip
src/main.cpp        CLI, validation, smoke test
reference.py        independent reference, from the published .java source
```

Every chunk parser is span-exact: it throws unless the chunk is consumed to the
byte. That is what caught the `MTHD`/`FILD` layout error, where a plausible
two-word header produces correct-looking instance records while silently
corrupting the static ones.

## Semantics worth knowing

Derived from the 138 `.java` sources that ship alongside their compiled
`.class` files; the full spec is in `tree-opcodes.md`.

- **Arguments occupy locals in reverse.** Local 0 is `this`; for `n`
  arguments, local `n` holds the first and local 1 the last. Body
  declarations follow.
- **Branch target = node index + signed immediate.**
- **Compound assignment selector = 55 − operator selector**
  (`*=` 36, `/=` 37, `+=` 39, `-=` 40).
- `0x07` selectors 0–22 are operators; **everything at 23 and above is a
  marker or unary form** and must not reach the binary path.
- A declaration's initialiser is bracketed by `0x2C`/`0x2D`, and `0x2D`
  performs the store. A bare declaration has no brackets, so nothing may be
  pushed by the declaration node itself.
- Field initialiser trees carry **no lvalue node**: the target is the field
  that owns the tree.
- **`0x11 member N`'s immediate is the NUMBER OF NODES in the member chain it
  opens**, not a flag, so the chain spans node indices `[i+1 .. i+N]`. The
  group's first node is either the chain root (an explicit receiver
  expression) or the first member of an implicit-`this` chain; **every node
  after it has a receiver on the stack and must consume it** — including a
  static read through an instance, and including a receiver that is nil. The
  range ends the moment execution steps outside it.
- **`0x16` is a CONDITIONAL backward branch**, taken when the condition
  immediately in front of it is true: the `while` of a do-while. Treating it
  as unconditional turns all three corpus uses into `while (true)`.
- **`0x14` is short-circuit aware.** The `0x04`/`0x05` node in front of it
  says whether the jump belongs to `&&` or `||`.
- **`flags` on a CAR PART's render slot is a lamp STATE MASK**, not the
  map's day/night gate: 1 brake, 2 reverse, 4 lights on, 16 left indicator,
  32 right indicator. Each state has its own slot carrying its own lens mesh
  and its own light record. **Only the first `render` line on a part is the
  part itself**; the rest are those slots, and discarding them discards every
  light in the game.
- **`java.lang.Vector3` arithmetic is in place.** `add`/`sub`/`mul`/`diff` are
  script methods that compile to `this.x += o.x; ...; return this;`, and
  `normalize()` is `()V`. A native that returns a fresh vector instead breaks
  callers that discard the result and use the receiver — which the shipped
  code does.

Each of those was a bug first and a rule second. The last three corrupt the
operand stack silently rather than failing, so they are worth knowing before
writing a second implementation.

## What this is not

- Garbage is never collected; objects live until exit.
- `Object.wait()` is a no-op off a script thread, so a modal dialog shown on
  the scheduler thread returns its default result immediately — every
  `Dialog.display()` in the corpus reads as "yes" the instant it is shown.
- Collision is between oriented boxes, not meshes, and there is no damage
  model. The city ships no collision geometry of its own — 115 physics meshes
  in 3,224 `.scx` files, all of them car parts — so world collision is taken
  from the rendered geometry.
