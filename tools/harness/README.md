# The test harness

`GameLogic.java` here is the game's own `sl/Scripts/game/src/GameLogic.java`
with a few static methods added at the end (`harnessCar`, `harnessTrack`) and
two calls in `changeActiveSection`: the first time the career enters the
garage, and the first time it enters a track (the city), they call script
natives the scripted runs never reach on the live car and map (wheels,
chassis, dyno torque, sound tables, routes on the ground), mostly reading a
value and writing the same value back, so the game goes on as it would.

The engine functions behind those natives are then called in a check run, and
can be checked like any other. Compile it with the host's compiler
(byte-identical to the engine's):

    slrr_vm <game root> --compile tools/harness/GameLogic.java

and put the class in a run template, `checks\tpl-harness\sl\Scripts\game\
GameLogic.class` beside `save\`: reads look in a run's own folder first, so
the patched class replaces the game's for that run only. A job names the
template in its seventh field (`tools/watch.ps1`).
