# H-pattern shifter (2026-12-17)

The game only shifts in sequence (`AXIS_GEAR_UPDOWN`; `AXIS_GEAR_SET`, 51, is declared and
bindable but nothing in the car reads it). `src/hshifter.cpp` reads a gated shifter in the
DirectInput layer and puts the player's car in the gear the lever is in.

- Car: gear car+0x1DF8 (0 neutral, 1..n, 7 reverse; n = type+0x1C). Shifts go through the
  game's own gear-change routine 0x44D040 (type, car, up): shift timers +0x1E0C/+0x1E10 (the
  automatic box waits for them) and the shift sound, called from the car's input block
  (steering.cpp's patch at 0x44E75B) with the machine state put back after.
- Only a move of the lever shifts, so the keyboard/paddle up/down still work; where the lever
  rests when driving starts is not a shift. Lever to neutral = neutral (`h_shifter_neutral`).
  A gear the box does not have is ignored. Use the manual gearbox (the automatic shifts on).
- Device: `shifter.cfg` in the game folder (all optional). `h_shifter auto` takes a controller
  whose name has "shift", "TH8" or "H-pattern" (Delo's: "T500 RS Gear Shift");
  `h_shifter_device <part of its name>` picks one.
- Gates as buttons: `h_shifter_buttons g1 g2 g3 g4 g5 g6 g7 R` (button numbers from 1, 0 =
  none; default 1..8). As an X/Y position (some shifters report the gate as a stick, as the
  T500 RS shifter's Y/X axes suggest): `h_shifter_xy auto|1|0`, `h_shifter_columns 3|4`
  (column 1 up = 1st, down = 2nd, ...; with 4 columns the fourth is 7th up and reverse down).
- The log names each button and lever position the first time it is used
  (`[shifter] button 3: gear 3`, `[shifter] lever at X .. Y ..: gear 5`) and each shift.
