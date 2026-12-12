# Steering with a wheel

SLRR 3.0's host does the steering for a real wheel itself: the car's own
steering ratio, a soft lock at the car's lock, and force feedback made from
the front tyres. The code is `src/steering.cpp` (engine side) and
`src/x86dinput.cpp` (the device). Settings: `steering.cfg` in the game folder
(`game/steering.cfg` is the shipped one, every setting commented).

## What the original does

Read off Slrr_GI.exe:

- The car step (0x44E690) reads the steering input S, -1..1, from the car's
  controller and stores it at car+0x1DAC (0x44E75B). For the player that is
  the logical axis the controls bind, after the controls' ramp and the
  emulated force feedback (`claude/force-feedback.md`).
- 0x44F4E0 turns the road wheels by `[type+0xA0C] * S` (with Ackermann) and
  the cockpit steering wheel by `[type+0xA10] * S`. The car's type is at
  car+0x1FBC. These are the two numbers of `maxsteer` in a car's cfg: 0.65 rad
  (37 deg) of road lock on every stock car, and the cockpit wheel's half
  angle, 2.38-3.60 rad (272-413 deg lock to lock).
- So the mapping is linear over the player's whole wheel: on a 900 deg wheel
  the car is at full lock at 450 deg, and turning 45 deg is a tenth of lock.
- Force feedback is a DirectInput spring: centred where the front tyres would
  have no slip, with a strength from a hidden aligning curve, clamped to +-1
  (stock: full whenever the car rolls), every 20 ms. A spring's stiffness tops
  out at full force over the wheel's whole half-travel, so near the centre the
  pull stays weak whatever the engine asks.

## What the host does

**Real steering ratio** (`wheel_degrees`, the angle the wheel is set to turn).
For the player's car, S = the wheel's angle / the car's cockpit half-angle,
so the steering wheel in the cockpit turns exactly as far as the player's and
the car reaches its lock where its own wheel would. The angle is read from the
device at the moment the car step reads its input (a patch on 0x44E75B,
`tools/lift_patches.txt`), so the controls' ramp and the emulated FFB no
longer stand between the wheel and the car. A wheel set to turn less than the
car's own steering wheel keeps the linear mapping (the lock stays reachable).

Which car is the player's: the one whose step sends the force query
(`Input_setLogicalAxisForce`, 0x54D7F0, wrapped as `steerAxisForce`). Which
way the wheel's axis runs against the steering, and whether the player is
steering with the wheel at all, is learned from the engine's own input while
driving: the host maps the wheel only while the engine's input follows it.
With a keyboard or pad nothing changes.

**Force feedback from the tyres** (`ffb tyres`). A constant force updated at
every reading of the wheel:

    slip  = (where the wheel is now, in S - centre) * road lock      (rad)
    force = -gain * FFB strength * clamp(-strength, -1, 1) * slip / full_slip

centre and strength are the engine's own (from the tyres: the slip direction
and the aligning curve times its load). With the physics mod's tyres the
strength follows a measured aligning moment (light at a standstill and in the
air, building with load, going light past the tyres' peak); with stock tyres
it is 1 whenever the car rolls, which makes a spring of constant stiffness
around where the tyres point. The engine's spring is left at nothing; its
damper is set to `damping`.

**Soft lock** (`soft_lock`, `soft_lock_range`): past the car's lock the force
pushes back, at full force `soft_lock_range` degrees beyond it.

**Direction**: the engine plays its spring with a stiffness of minus the
strength it sends (Delo's first drive: strength -1.3 while the engine's spring
went out at +10000), so the tyres' pull uses -strength. Which way a constant
force turns a wheel is the device's own (DirectInput: a positive magnitude
toward larger raw values; the PXN V10 does the opposite, measured in the menu
2026-12-12: moves +0.035 / -0.015). With `ffb_invert auto` (the
default) the host measures it in the menus, where nothing else pulls on the
wheel, so the conditions are the same every time (Delo's call): it waits for
the wheel to be still for 0.4 s (hands off), nudges it at 30 % until it has
turned ~7 deg or 0.3 s, lets it settle 0.2 s, nudges it back, and takes the
direction when the two moves are opposite and clear. If the wheel is held or
turned meanwhile, it measures again when the wheel is next still. Driving
before it is measured uses DirectInput's convention until back in the menus.
The result holds for the rest of the session. `ffb_invert 0` / `1` sets it by hand. The host only warns in the log if the
wheel runs on past the lock against a strong pull back.

## Not changed

- **Steering help** (`claude/steering-help.md`) still acts after the input, for
  every device, with its own slider: above 0 the front wheels are not exactly
  where the wheel is (the input is scaled down at speed and the controller adds
  its correction). For a true 1:1, set it to 0.
- **Emulated FFB strength** still moves the engine's logical axis; with the real
  ratio the car no longer reads it, so it has no effect on a wheel.

## The log

`[steer]` lines: the settings, the player's car (its road lock and steering
wheel angle), when the host starts mapping the wheel, and every 2 s for the
first 80 s of driving: the wheel, S, the centre, the strength, the front slip
and the force.

## Environment overrides

`SLRR_WHEEL_DEG=n`, `SLRR_FFB=engine`, `SLRR_FFB_GAIN=x`, `SLRR_FFB_INVERT=1`.
