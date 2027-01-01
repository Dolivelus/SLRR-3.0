# Brakes that heat, fade and glow; surfaces; backfire; an engine that can blow (2027-01-01)

`src/car_fx.cpp`. physics.cfg keys, all off unless set:

| key | default | what |
|---|---|---|
| `brake_temperature` | 0 | discs heat by the brake power, cool by air and radiation; pads fade |
| `brake_disc_mass` | 7 | kg of iron per disc (460 J/kg K) |
| `brake_fade_start`, `brake_fade_full`, `brake_fade_min` | 400, 750, 0.5 | deg C where the pads start to lose grip, where they are at their worst, and how bad |
| `brake_glow` | 1 | a disc over 450 deg C glows |
| `surfaces` | 0 | loose ground drags the wheels |
| `surface_log` | 0 | each new ground under the player, with its values |
| `engine_wear` | 0 | over-revving and overheating wear the engine; at 100 % it blows |
| `backfire` | 0 | pops on lifting off from high revs |
| `backfire_chance` | 1 | more (up to 5) or fewer |
| `car_fx_volume` | 1 | the pops and the bang |
| `car_fx_log` | 0 | wear, blows, backfires |

## Brakes

The car step works each rolling wheel's resisting torque out at 0x455C12:

    (wheel+0xFC + car+0x1DB8 pedal) x engineType+0xD8 x wheel+0xD8
      + engineType+0xDC x car+0x1DC0 handbrake x wheel+0xDC        (+ the 2.3.1 patch's drag)

and takes it off the wheel's spin from 0x455C47. A patch there works the brake part out again,
scales it by the pads' grip at the disc's temperature, and heats the disc by the power it takes
(torque x spin). The pads give 0.92 cold, 1 from 100 deg C to the fade start, falling linearly to
the minimum at the full-fade temperature. A disc cools (8 + 2.5 v) W/K by the air and by radiation
(0.12 m^2, emissivity 0.8). A 200-0 km/h stop in a 1.3 t car puts about 190 K into a front disc.

Glow: the renderer takes a mesh on a hot car whose box in the car's frame sits at a wheel's mount,
under 9 cm thick and 35-85 % of the wheel across, as that wheel's disc, and adds its own light after
the lighting: from 450 deg C dull red, orange by 800, yellow toward 1000.

## Surfaces

The ground under a wheel is the material at `[[wheel+0x30]+0x94]`: friction at +0x50 (times the
wheel's own, into wheel+0x1F0 - which the tyre evaluator, and so the node-beam tyre, already uses)
and a second value at +0x54 (not yet known). What was missing is loose ground's drag: a rolling
resistance by the ground's friction (0.95 and up nothing extra, 0.75-0.95 0.02, 0.5-0.75 0.05,
below 0.10 of the wheel's load, at the wheel). `surface_log 1` names every new ground the player's
wheels meet, so the classes can be set from what the maps really hold.

## Engine wear and blowing

Over 102 % of the end of its torque table an engine wears (over - 0.02) x 4 a second; over 120 deg C
by (T - 120) / 100 a second. Worn it loses up to 30 % of its torque; at 100 % it blows - a bang,
then 5 % of its torque. A repair of the car makes it whole. Smoke: not drawn yet.

## Backfire

Lifting off (throttle from over 0.5 to under 0.05 within 0.4 s) above 55 % of the table's end fires
2-6 pops over about 0.7 s (60 % of lifts, x `backfire_chance`), stopped by getting back on the gas.
The pops are made in the host: 90 ms of noise through a falling low-pass with a 70 Hz thump under
it. The player's car only (the host's sounds are not placed in the world). No flame drawn yet.

## The battery

The game carries a battery's size (Battery.power, Ah: 45 on the stock ones) and an alternator,
but uses neither: Vehicle only refuses to start a car with no battery at all. So a small battery
changes nothing today. What it could do is in the reply of 2027-01-01 (cranking, lights,
ignition at low voltage); it needs the scripts to tell the host the battery and alternator.

## Checked (quick race, 2027-01-01)

`SLRR_BRAKE_POKE=<steps>` sets each car's discs to 900 deg C at its own step N. With it, the
renderer found the discs on the cars next to the player: meshes 7 cm thick and 25-30 cm across at
the rear wheels (wheel radius 0.31 m), and drew them glowing. The player's ground on the start
grid: friction 1.000, second value 0.001 (tarmac, no drag). Fade, wear and backfire were not
exercised (nobody braked hard or lifted off in the run).
