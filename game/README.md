# Game scripts changed by SLRR 3.0

Files here go over the game folder (`SLRR\`) at the same paths. Each `.class` is
compiled from the `.java` beside it with the host's compiler, which matches the
engine's own byte for byte (`slrr_vm <root> --compile <file.java>`; see
docs/progress.md, "The script compiler").

| file | from | change |
|---|---|---|
| `sl/Scripts/game/Valocity.class` | `sources/sl/Scripts/game/src/Valocity.java` of open-SL (SLRR 2.2.1 MWM), which compiles to the shipped class byte for byte | street racers streamed around the player instead of all built on entering the city |

## Valocity: street racers

The shipped `Valocity.enter` rolls each of the 60 street racers (out with a
chance of 0.8, about 48) and builds a car for every one of them at once, parked
10 km under the map and handed to the traffic, which brings each into play near
the player (`car_add`) and takes it away (`car_rem`). Every car exists, and is
simulated, the whole time: 8 ms a frame and 35 MB (deterministic drive, the
player's save).

Now the roll is the same, but only `STREET_SLOTS` (6) racers have a car at a
time, each put into traffic at a crossing 150–400 m from the player. A racer
whose car has not been in play near the player for `STREET_IDLE` (30) seconds
is removed (`remTrafficCar`, destroyed) and another racer of the day comes in,
one a second at most. A racer being raced, or out of the traffic, is never
removed. The new car loads through the engine's background loader.

Measured (deterministic drive, the player's save, frame time of the engine code):

| | frame 3600 | memory | frame 4500 |
|---|---|---|---|
| shipped | 37 ms | 631 MB | crashed at ~3750 (`Chassis_camBindBones`, see progress.md) |
| no racers at all | 29 ms | 596 MB | |
| streamed (this) | 30.5 ms | 606 MB | 42 ms, 662 MB |
| streamed + `SLRR_CITY=1` | | | 17.5 ms, 470 MB |

`System.log` lines (`[street] in/out`) show in the host's log with
`SLRR_SCRIPT_LOG=1`; the release build of the original exe drops them.
