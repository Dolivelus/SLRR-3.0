# The suspension geometry is already written. It is switched off.

Camber, toe, caster, roll centre, anti-squat and the control-arm pickup points
are all implemented in shipped SLRR script. None of them run. The code that
would apply them is commented out, and a separate function actively resets the
geometry to "disabled" on every update.

This is two commented lines, in the same place as the breakaway bug, and it is
the second half of making the physics rework possible.

## The chain

`Suspension.java` is 54 lines and holds the whole model:

```java
float VICx = 10000.0;   float LICx = 0.0;
float VICy = 10000.0;   float LICy = 10000.0;
float VICz = 0.0;       float LICz = 10000.0;

float camber = 0.0;  float toe = 0.0;  float caster = 0.0;  float side = 0.0;

public void setRollCenter(WheelRef w) {
    w.setInstantCenter( side*VICx, VICy, VICz, LICx, LICy, LICz );
}
public void setSuspensionGeometry(WheelRef w) {
    w.setYpr(new Ypr( side*toe*DEG2RAD, caster*DEG2RAD, side*camber*DEG2RAD ));
}
```

So:

- **VIC** is the front-view instant centre — roll centre height and camber gain.
- **LIC** is the side-view instant centre — anti-squat and anti-dive.
- `setYpr` carries alignment as an orientation: **yaw is toe, pitch is caster,
  roll is camber**, in radians, with toe and camber mirrored by `side` (+1 left,
  −1 right) and caster not.
- The defaults of `10000` put both instant centres at effective infinity, which
  means pure-translation suspension: no camber gain, no anti-squat, no anti-dive.

`Chassis.UpdateCamber(int wheel_i)` is the only thing that ever sets real
values. It assigns the instant centres, calls `setArm` and `setHub` with the
control-arm pickups, then `setRollCenter` and `setSuspensionGeometry`:

```java
sus.camber = WheelRotYR;
if (wheel_i == 0 || wheel_i == 1)
    sus.camber = WheelRotYF;        // front axle is 0 and 1
...
wheel.setArm( 0.296,  0.294, 0.030, 0.000,  0.000, 0.000, 1.000 );
wheel.setHub( 0.000, -0.077,-0.043,-0.004,
              0.071+deg2rad(side*sus.camber), 0.407, 0.000,
              0.071, 0.407, 0.000 );
sus.VICx = -0.616;   sus.VICy = -0.235;
sus.LICy = -0.150;   sus.LICz =  0.250;
sus.setRollCenter(wheel);
sus.setSuspensionGeometry(wheel);
```

## It is never called

`UpdateCamber` appears exactly four times in the entire shipped corpus. All
four are commented out — two call sites, each with its `setYpr` line above it:

```
Chassis.java:589    //whl.setYpr(rot);
Chassis.java:590    //UpdateCamber(i);
Chassis.java:1275   //whl.setYpr(rot);
Chassis.java:1276   //UpdateCamber(i);
```

`setArm`, `setHub`, `setRollCenter` and `setSuspensionGeometry` are called from
nowhere else. The whole pipeline is dead.

Note what the line above each one does: `rot.r` is **computed** from the
chassis's camber value and then thrown away, because the `setYpr` that would
consume it is commented out.

## And it is actively held off

`Chassis.updatevariables()` runs this on every update:

```java
for (i=0; i<4; i++) {
    whl = getWheel(i);
    if (whl) {
        whl.setDrive(0.0);
        whl.setInstantCenter( 10000.0, 10000.0, 10000.0,
                              10000.0, 10000.0, 10000.0 );
    }
}
```

So the instant centres are not merely left at their defaults — they are reset
to infinity repeatedly. A mod that set them would have them undone.

## What this means

Every wheel in stock SLRR runs at **zero camber, zero toe, zero caster**, with
no camber gain, no anti-squat and no anti-dive, regardless of what any
suspension part claims. Alignment settings have no effect on grip because
nothing applies them to the wheel.

Combined with the other finding — every compound has `C < 1`, so no tyre ever
breaks away — this explains the handling character completely. The car has no
limit to find and no geometry to change how it approaches one.

## Turning it on

1. Uncomment the two pairs of lines. Both `setYpr` lines and both
   `UpdateCamber` calls.
2. Remove or guard the `setInstantCenter(10000, ...)` reset loop in
   `updatevariables()`, or it will undo the geometry on the next update.
3. **Check the units at the two sites, because they disagree.** Line 583 has
   `rot.r = deg2rad(WheelRotYR)` and line 1261 has `rot.r = -(WheelRotYR)`.
   One of those is wrong: `setYpr` takes radians, so the unconverted one is
   passing degrees and will produce a camber angle about 57 times too large.
   `UpdateCamber` itself converts correctly (`deg2rad(side*sus.camber)`), so
   the safest route is to rely on `UpdateCamber` and leave both `setYpr(rot)`
   lines commented.
4. Expect to retune. Real instant centres change load transfer, so the
   suspension rates that were tuned without them will be wrong.

That last point is the catch, and it is the same catch as the breakaway fix:
these two defects have been compensated for by everything tuned on top of
them. Turning either on without the other, or without retuning rates, will
feel worse before it feels better.

## In the host

`setYpr`, `getYpr`, `setInstantCenter`, `setArm` and `setHub` are all
implemented in `slrr_vm`, so the chain can be exercised without the game.
`--sys` shows camber arriving through `setYpr` and changing the lateral force
the Pacejka '94 model produces:

```
camber link   : Ypr.r -> -0.05236 rad (-3.00 deg) ok
camber force  : Fy 4445.6 N upright, 4608.5 N at -3 deg, delta 163.0 N ok
```

That delta is the thing stock SLRR throws away on every wheel, every frame.

One correction worth noting: camber was never missing from SLRR. It is missing
from the **tyre model** — the 17-float Pacejka block has no inclination-angle
term — but the suspension has carried it all along. Wiring it in needed no new
native, just connecting a value that already existed to the force calculation.
