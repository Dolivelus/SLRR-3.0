# open-SL: the game's own Java source

`open-SL.rar` (548 MB) carries two complete SLRR trees and, more importantly,
the **source** for both:

```
game     SLRR 2.2.1 MWM        sources     SLRR 2.2.1 MWM
game2    SLRR 2.2.1 (Vanilla)  sources2    SLRR 2.2.1 (Vanilla)
```

2,920 `.java` files, 2,065 `.cfg`, plus 40 `.bon` and 35 `.skl` skeletons.
Everything previously read out of decompiled bytecode is now available as the
authors wrote it. `archive/opensl-sources.tgz` holds the `.java`, `.cfg` and
`.txt` only — 800 KB, which is the useful part.

The rar is RAR5. Nothing in the cloud container or the desktop VM extracts it
out of the box; `pip install libarchive-c` plus the system `libarchive.so.13`
does, with no root needed.

## `WheelRef` is the entire physics surface

`sources2/parts/scripts/src/WheelRef.java` is 51 lines of native declarations
and it is the whole contract between script and engine:

```
spring/damper  setForce setDamping(bound, rebound) setRestLen setMinLen setMaxLen
tyre           setRadius setWidth setCPatch(halfwidth, angle, offset)
               setFriction setFrictn_x setSliction setStiffness setRollRes
               setBearing setMaxLoad setLoadSmooth setPacejka(i, val)
geometry       setPos setYpr setInstantCenter(Hx,Hy,Hz, Lx,Ly,Lz)
               setArm(len, p, n) setHub(len, p1, p2, pc)
drive          setDrive setSteer setBrake setHBrake
```

Every one of these is already implemented in the host. The question was never
what is missing from the API; it is what the *simulation* consumes.

## Vanilla `Suspension.java` is smaller than the MWM one

No caster, no `VICz`, no `LICx`:

```java
float VICx = 10000.0;  float VICy = 10000.0;
float LICy = 10000.0;  float LICz = 10000.0;
float camber = 0.0;    float toe = 0.0;   float side = 0.0;

public void setRollCenter(WheelRef w)
{ if (w) w.setInstantCenter( side*VICx, VICy, 0.00, 0.00, LICy, LICz ); }

public void setSuspensionGeometry(WheelRef w)
{ if (w) w.setYpr(new Ypr(side*toe*DEG2RAD, 0.0, side*camber*DEG2RAD)); }
```

and `Chassis.java` (823 lines, vanilla) contains exactly one reference to any
of it:

```java
whl.setInstantCenter( 10000.0, 10000.0, 10000.0, 10000.0, 10000.0, 10000.0 );
```

the reset loop. `UpdateCamber` does not exist in vanilla at all. The geometry
chain is not merely switched off — in the shipped vanilla scripts there is
nothing to switch on.

## The spring and damper actually fight each other

`Spring.calcStuffs()`:

```java
value = tHUF2USD(brand_prestige_factor * (force/4000.0 + 0.100/(maxlength - minlength)*10.0));
damping = force * 0.15;                                    // <- overwrites the authored value
restlength = PositionedNPm2RestLength(designedMassOnWheel, force, restlength);
```

`Spring.updatevariables()` then calls `whl.setDamping(damping, damping)`, and
`ShockAbsorber.updatevariables()` calls
`whl.setDamping(damping, damping*rebound_factor)` — on the **same** wheel.
Whichever runs last wins, so a car's damping is either the shock's tuned value
or 15% of the spring rate depending on update order, and the shock's whole
tuning menu may be writing into a value that is then thrown away.

`PositionedNPm2RestLength` is worth recording too: it adds the static sag
(`massPerWheel * 9.81 / NPm`) to the authored rest length, so the authored
number is the *unloaded* length and the engine gets the loaded one.

`ShockAbsorber` carries a fill type that sets the rebound ratio outright:

```
WI_GAS      rebound_factor = 1.000
WI_OIL      rebound_factor = 0.750
WI_GAS_OIL  rebound_factor = 1.333
```

## What to read next

- `parts/scripts/rgearpart/reciprocatingrgearpart/SRC/Tyre.java` and
  `Wheel.java` — the only other files that touch `setPacejka`.
- `parts/scripts/bodypart/SRC/Chassis.java` — 823 lines, the update loop.
- The `.bon` / `.skl` files in the archive, which are the skeletons the
  linker's bones live in.
- `sources` vs `sources2`: MWM against vanilla, which is a free diff of every
  change the mod made to the physics.
