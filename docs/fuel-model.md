# Fuel, mixture, knock, part throttle and engine braking (2026-12-17)

Background (how the game does it): project doc `claude/fuel-and-engine-model.md`.

## This build's fuels (MethanolFuel's AirFuelDeliverySystem, no source shipped)

Twelve fuels, not open-SL's five. The game's heat value per kg of mixture rose with the price
of the fuel; its "optimal" ratio is the tuning slider's.

| slot | name | game heat | game optimum | here: octane, energy |
|---|---|---|---|---|
| FT_GAS_95 | 87 octane unleaded pump gas | 1,020,500 | 12.0 | 87, 1.00 |
| FT_GAS_98 | 89 octane unleaded pump gas | 1,055,500 | 12.5 | 89, 1.00 |
| FT_GAS_100 | 94 octane unleaded premium gas | 1,090,250 | 13.0 | 94, 1.00 |
| FT_METHANOL | VP100 Leaded Race Gas (100 Octane) | 1,170,000 | 12.7 | 100, 1.00 |
| FT_DIESEL | VP C16 Leaded Race Gas (116 Octane) | 1,205,000 | 11.3 | 116, 1.00 |
| FT_RACE | BP E85 Ethanol Fuel (105 Octane) | 1,183,500 | 13.5 | 105, 1.06, stoich 9.8, +0.8 CR cooling |
| FT_ENEOS | ENEOS Ultimate Unleaded (103 Octane) | 1,205,500 | 14.75 | 103, 1.00 |
| FT_SUNOCO | SUNOCO 260 GT Race Fuel (100 Octane) | 1,193,500 | 14.75 | 100, 1.01 |
| FT_ESSO | ESSO Supreme Plus Unleaded (97 Octane) | 1,170,000 | 14.75 | 97, 1.00 |
| FT_SHELL | Shell V-Power Racing (100 Octane) | 1,185,000 | 14.75 | 100, 1.00 |
| FT_SHELL_URT | Shell URT-105 Racing Fuel(105 Octane) | 1,235,500 | 14.75 | 105, 1.01 |
| FT_SHELL_URT_ADV | Shell URT Advanced 110UL Racing Fuel(110 Octane) | 1,246,500 | 14.75 | 110, 1.02 |

(The VP fuels sit in the methanol/diesel slots; both carry the police fine.)

## Chassis.pmFuel (physics mod, script)

After the game's own `calcDyno`, by the dyno's fuel name (an unknown name keeps the game's):
- `mixture_H = 1,581,775 x energy x P(lambda)`: 87 octane at its optimum is the reference, as
  before. lambda = 0.87 x ratio / optimum (the slider's optimum = best power).
  P = 1 - 2.2 d^2 lean, 1 - 1.6 d^2 rich (d = |lambda - 0.87|, floor 0.3).
- burn time x (1 + 1.2 d) lean, (1 + 0.4 d) rich.
- fuel flow cap x stoich/14.7 (E85 needs 1.5x the injectors).
- knock: limit CR = 9.5 + 0.17 (octane - 87) (+0.8 E85); past it power x (1 - 0.05 e - 0.03 e^2)
  and heat. Boost is not counted yet.
- heat: 1 + 1.5 d lean, 1 - 0.8 d rich (floor 0.75), + 0.25 e + 0.1 e^2 knock, cap 2.9; sent to
  the host in starter_torque's fraction (`pmTellHeat`), the results in a ring at 0x62AA00.

## src/engine_model.cpp (engine host, physics.cfg)

Hook on the torque lookup 0x43BE70 (`43be70=engineTorque`), from the car step only (ebx the
car, its type the second argument; pointers checked against the heap first):
- `throttle_map`: torque fraction `1 - (1 - th)^k`, k = `throttle_map_low_rpm` (4) at 0 rpm to
  1 at the table's top; returned as table x fraction / th (the step multiplies by th).
- `engine_braking`: the step's friction (viscous only) x `1 + constant x 105/w + pumping x (1 - th)`
  (at most 4x).
- `fuel_heat`: `(heat - 1) x gain x P x dt / C` onto the temperature (car+0x1E5C, C =
  car+0x1E58 = engine_mass x 8000).

## First run (SLRRM career drive, 1000 Hz)

- Career Duhen 1.8: lambda 1.05 (the stock tune runs lean of the slider's optimum), CR 9.77,
  knock 0.27: 147.3 Nm / 144.8 hp, the game's 144.8 Nm / 145.7 hp. Other cars: CR 7.5 +3 %
  torque; CR 10.3 (knock 0.8) -4 % torque, -6 % hp.
- WOT at 6800 rpm: friction 30.2 -> 32.4 (constant part); closed at 5000: 22 -> 46.5 (pumping);
  closed throttle torque slope x2.2, idle x3.8.
- Heat x1.35 adds ~0.1 K/s at WOT against the engine's own ~1.6 K/s.

## Turbo spool, compression across the rev range, fuel use (2027-01-01)

src/engine_model.cpp, from the per-car mailbox Chassis.pmTellCar writes (0x62AC10 + 64 i).

- `turbo_spool 1`: the dyno's table is at full boost for each rpm. The boost b (0..1) follows the
  throttle over `turbo_spool_time` (0.6 s, longer below the turbo's best rpm: x opt/rpm, 0.5..3)
  and drops through the blow-off (`turbo_blow_off`, 0.2 s) on a lift; torque x (1 + b P)/(1 + P),
  P the dyno's boost at that rpm (Chassis.GetCurrentTurboValue's pressure:
  min(P_waste, P_max max(0, 1 - |rpm mul - opt| / range))).
- `compression_model 1`: the dyno gives compression its due low down and nothing at the top (CR 8 ->
  16: +18 % low, 0 % at the top). The Otto efficiency 1 - CR^-0.3 says it is worth as much at every
  rpm, so the rest is added growing with rpm: x (1 + (eta/eta_ref - 1) rpm/top), reference CR
  `compression_reference` (9.8).
- `fuel_use 1`: fuel = power x `fuel_bsfc` (0.30 kg/kWh), from a `fuel_tank` (50 l, 0.745 kg/l);
  an empty tank starves the engine. The tank is per car as it is built (full each time the car is
  loaded): the game has no fuel to buy yet.
