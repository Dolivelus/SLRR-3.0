# Suspension: the slot frames, the linker, and what drives the tyre

Three separate mechanisms decide where a suspension part is and what it does,
and all three were missing or wrong. They are: which **corner** a slot belongs
to, the **linker** that draws a part between two slots, and whether any of the
spring and damper data reaches the **tyre model**.

## 1. The corner comes from `slottype`, not from the file

A car cfg declares its wheels in blocks:

```
type        10.000 sphere   0.315
spring      0.290 0.100 0.050
wheel       -0.709 -0.590 -1.480   0 0 0   1 0 1 0
wheelbones
slot        0.000 0.000 0.000  0 0 0        101   ; FL wheel
slottype    101
slot        0.010 0.000 0.000  0 0 0        121   ; FL hub
slottype    201
slot        0.024 0.150 0.000  0 0 -0.200   301   ; FL shock absorber
slottype    201
bonepos     0.156 0.400 0.000
```

The host used to decide "is this slot in a wheel's frame?" from where the slot
sat relative to the last `wheelbones`. That is not what the format says. The
corner is **`slottype % 10`** — 1 FL, 2 FR, 3 RL, 4 RR — over the range
`100..399` (1xx wheel, 2xx hub and brake, 3xx arm and shock). Across all 24
car cfgs every one of the 1,568 typed slots in that range names a corner in
1..4.

Two cases prove it has to be the field and not the position or the slot id:

- **The SuperDuty's dually.** Its inner rims are slots **581 and 582** with
  `slottype 103` and `104`, offset −0.270 and +0.270 from the rear corners,
  and they are declared *outside* any `wheelbones` scope. Read positionally
  they land at the body origin. Read by slottype they land at
  (±1.047, −0.791, 1.369), which is the rear wheels ± 0.270.
- **The Enula's slot 132** carries `slottype 201`. The id reads as "FR hub up"
  and the type says corner 1. The cfg is mis-authored; the engine's own field
  is the one to follow.

`slottype 11` is separate: it is slot 999, the steering wheel, authored in the
frame of the chassis `steering` line rather than a wheel's. Before this every
car's steering wheel sat at the origin, inside the gearbox.

## 2. The linker: `render` + `linked a [b]`

A part cfg is a sequence of `render` lines, and a `linked` line under one says
that render is **not** drawn at the part's own mounting slot:

```
render  0x000001B6        shock_absorber.cfg
linked  301 501
```

```
render  0x0000011D        RR_trailing_arm.cfg   the arm itself
render  0x00000136
linked  551
render  0x00000145
linked  531 541
```

One id: the render sits at that slot. Two: it spans from the first to the
second — a shock from the hub to the body, a spring, a control arm, a CV axle.
The whole install uses it 98 times: `301 501` ×85, `531 541` ×6, `551` ×6,
`351` ×6, `151 131` ×1.

**The ids are the HOST's slots and they are written for corner 1.** The RL and
the RR trailing arm *both* say `linked 531 541`, while a car declares 533/543
for RL and 534/544 for RR. So the effective id is the base plus the corner of
the slot the part actually mounted on — the "N + parent slot values" shape. A
shock mounted at corner 3 reads `linked 301 501` as 303 → 503.

**They resolve against the chassis, however deep the mounting chain goes.**
`Baiern_CS_FL_McPherson_strut` mounts on the generic `FL_McPherson_strut`,
which mounts on the hub, and its `linked 351` still means the *chassis's*
lower-arm slot. The corner is carried down the chain from the first chassis
slot that named one.

### `bonepos` is the rest pose, and it is in the wheel's frame

A shock or spring slot carries a `bonepos` as well. It is where the part's far
end sits, and it is in the **same frame as the slot's own `pos`** — the
wheel's — *not* rotated by the slot's own rotation:

```
Baiern FL wheel  (-0.709, -0.590, -1.480)
slot 301 local   ( 0.024,  0.150,  0.000)  ->  world (-0.685, -0.440, -1.480)
bonepos          ( 0.156,  0.400,  0.000)  ->  end   (-0.529, -0.040, -1.480)
slot 501                                              (-0.530, -0.040, -1.480)
```

0.3 mm apart, and 0.12° off the direction from 301 to 501. Rotating bonepos by
the slot's rotation first throws that direction out by 11.6°. So `bonepos` is
the authored static pose and `linked` names the two slots that drive it at
runtime — which is what makes a shock lengthen and shorten with travel.

### The front and rear disagree, and the front is the one to trust

On the front, bonepos and the `linked` pair agree to the millimetre. On the
rear they do not, systematically: across all 24 cars the rear bonepos is
**10–26% short** of the body mount and **20–37° off** the line to it. The two
are describing different things on a multi-link rear, so the renderer draws
the authored one.

### How a linked part is placed

The part is modelled along one axis — `shock_absorber.scx` runs +0.361 m up Y
from its origin, `spring.scx` the same, `FL_lower_arm.scx` +0.303 m out X — so
the mesh's own dominant axis **is** the bone. It is rotated onto the target
direction and stretched to its length. A fit that would more than
double or halve the part is refused and only the orientation is taken.

The trailing arms were the case that exposed the last bug in the slot frames.
They span `linked 531 541` with no `bonepos`, and the fit came out at 1.39 m
against the mesh's 0.377 m axis — the arm stretched across the whole car. The
cause was that a slot still inherited the positional `wheelbones` scope when
it carried no `slottype`, so the Baiern's slot 543 — "feltengely vege a
kasznin", *the axle end on the body* — was being offset by a whole rear wheel
position. With a slot defaulting to body space unless a `slottype` says
otherwise, the same spans measure 0.374 to 0.413 m against a 0.377 m mesh:
−1% to +10%. The fallback path was right all along; the frame under it was
not.

`--carview <car> out.png gear` drops the body panels and the chassis shell and
shows the running gear, which is how all of this gets checked.

## 3. The suspension now reaches the tyre

The host's vehicle model was a two-axle bicycle with longitudinal load
transfer and nothing else, so every spring rate, damper and roll centre was
state that nothing read. It now carries **four corner loads**.

Longitudinal transfer is a rigid-body result and needs only the CG height.
Lateral transfer is not: how much each axle takes depends on that axle's share
of the car's **roll stiffness**, and part of it bypasses the springs entirely
through the **roll centre**. That split is the whole of a car's cornering
balance.

The rates come from the chassis's own `spring <force> <damping> <travel>`
line, which sits directly above each `wheel`, and the track from the `wheel`
lines' x positions. The three `spring` numbers are small — 0.290, 0.100,
0.050 — so they are not N/m and N/(m/s) directly; `Spring.java`'s own defaults
are 20000 N/m and 2000 N/(m/s), which puts the scale near 1e5 and 2e4. **The
scale is a guess. The ratio between corners is not, and the ratio is what sets
the balance.**

How much per-car signal is actually in that line is worth knowing before
tuning on top of it. Across all 40 car cfgs, most carry the same
`spring 0.290 0.100 0.050` at every corner — the importer's default, like
`brakepower 1000.0 2000.0` and the first four fields of `enginepower`. A
handful do not: one runs 0.320 front against 0.290 rear with damping 0.110 /
0.080, another 0.320 both ends, another 0.330 with damping 0.160. So there is
a real front/rear split on a few cars and none on the rest.

The **track** is where the per-car difference really lives: 1.342 m to 1.856 m
across the install, and roll stiffness goes as the square of it, so the
widest car is nearly twice as stiff in roll as the narrowest on identical
springs. That is read from the `wheel` lines and is not a default.

The Pacejka set is then evaluated **per corner and summed**, not once per axle
at the axle load. The compound's peak coefficient falls as load rises, so an
axle whose inside wheel has been unloaded makes less grip than the same total
spread evenly. That is load sensitivity, and it is the only mechanism by which
roll stiffness changes anything; evaluating at the axle load averages it away
and leaves the spring rates with nothing to do.

`--race` now reports what the suspension did:

```
peak lateral     1.26 g
peak body roll   5.88 deg, inside wheel down to 2% of its static load
```

### Turning the geometry on

Stock SLRR has no roll centres at all. `Suspension.java` defaults both instant
centres to 10000 and `Chassis.updatevariables()` resets them to 10000 on
**every** update, so a mod that set them would have them undone. That is the
defect recorded in `slrr-suspension-disabled.md`, and the host is now the
place where turning it on arrives:

```
SLRR_ROLLCENTRE=<front>,<rear>     metres above ground; unset = stock
```

Measured on the Nonus Street GT round the ROC track:

```
stock (disabled)   5.88 deg roll, inside wheel 2%, worst slip 27 deg
0.05 front / 0.12 rear   4.87 deg, inside wheel 0%, worst slip 27 deg
0.12 front / 0.05 rear   4.81 deg, inside wheel 3%, worst slip 25 deg
```

Raising the front roll centre moves transfer forward and takes two degrees off
the rear's worst slip angle — the car understeers a little sooner and stops
being a passenger. That is the knob stock SLRR nails shut.

## Still open

- **The front/rear bonepos disagreement.** Fronts agree with their `linked`
  pair to the millimetre; rears are 10–26% short and 20–37° off, on all 24
  cars. Systematic, so the two are describing different things on a
  multi-link rear and it is worth knowing which the engine draws.
- **The `spring` line's units.** The ratio is sound, the absolute scale is a
  guess calibrated against `Spring.java`'s defaults.
- **Script-set instant centres** do not yet reach `VehicleSpec`. The natives
  record them per wheel; the env override is the test harness for the model
  until that link is made.
- **`Spring.calcStuffs()` overwrites authored damping** with
  `damping = force * 0.15`, and then both `Spring.updatevariables()` and
  `ShockAbsorber.updatevariables()` call `setDamping` on the same wheel, so
  whichever runs last wins. That is a defect in the shipped scripts, not a
  reading error, and it needs deciding before damper tuning means anything.
