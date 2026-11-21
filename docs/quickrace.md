# Quick race: the player's side of the city

`GM_DEMO` races two bots at each other. `GM_QUICKRACE` is the same city with
the player in one of the cars, and it is the first mode that exercises the
**player** half of the stack: the controller, the car the menu hands you, the
track picker, the chase camera, the HUD, and the `controllable` binding that
tells the engine which car a human is steering.

`--quickrace` is the harness. It mirrors the main menu's `CMD_QUICKRACE` case
exactly, lets the shipped script pick the race, and then drives both cars to
the line.

```
--quickrace [seed N] [time H] [driver autopilot|flatout|coast] [ai F] [fullboot]
```

Five more host defects sat in the way, three of them in the interpreter.

## The chain, decoded

**1. `MainMenuDialog.osdCommand`, the quick-race case**

```java
GameLogic.loadDefaults();
GameLogic.gameMode = GameLogic.GM_QUICKRACE;          // == 3
GameLogic.setTime((21 + Math.random() * 8) * 3600);   // always a night race
player.car = new Vehicle(player, <a VS_DEMO descriptor>, ...);
GameLogic.changeActiveSection(new Valocity());
```

The clock is the giveaway that quick race was meant to be the night-time
mode: `21 + rand*8` hours, so between 21:00 and 05:00, never daylight.

**2. `Valocity.enter(prev)` — entered twice, and it behaves differently each
time**

```java
void enter(GameState prev) {
    if (prev instanceof RaceSetup) {
        // coming BACK from the picker
        if ((gameMode == GM_QUICKRACE || gameMode == GM_DEMO) && !raceState)
            GameLogic.changeActiveSection(parentState);   // the race is over
    } else {
        Frontend.loadingScreen.show();
        GfxEngine.flush();
        ... place the player, hang the garage triggers ...
    }
    super.enter(prev);                       // -> City.enter -> Track.enter
    if (!(prev instanceof RaceSetup)) {
        if (gameMode == GM_QUICKRACE) {
            challenger = player;
            challenged = raceBot;
            raceState   = 1;
            if (GameLogic.racesetup == null)
                GameLogic.racesetup = new RaceSetup();
            GameLogic.changeActiveSection(GameLogic.racesetup);
        } else if (gameMode == GM_DEMO) {
            ...
        }
    }
}
```

So the first entry builds the city and hands off to the picker; the second
entry (from the picker) skips all of that and only asks whether the race has
ended. `prev instanceof RaceSetup` is the whole state machine.

**3. `Track.enter(prev)` has the same gate, and that is where the player's
side is set up**

```java
if (prev instanceof RaceSetup) goto preloadResources;   // already done once
...
if (gameMode != GM_DEMO) {
    lockCar();
    player.car.command("setsteer 0");
    player.car.setDefaultTransmission();
    player.car.setDefaultSteeringHelp();
    player.controller.command("controllable " + player.car.id());
    ...
}
```

`controllable` is issued by **`Track.enter`, not by `startRace`** — during the
*first* `Valocity.enter`, before the picker ever runs. A harness that only
watches the commands issued after the player presses RACE sees none of it.

**4. `RaceSetup.enter` picks the two ends of the race**

```java
pStart = track.map.getNearestCross(player.car.getPos());
do {
    pFinish = track.map.getNearestCross(pStart, 500 + Math.random() * 300);
} while (track.map.getStartDirection(pStart, pFinish) == null);
```

The second argument of `getNearestCross` is a **target distance**, not a
radius — this loop wants a finish line 500–800 m away, and re-rolls until the
pair is routable. Read as a radius it answers with the crossing the player is
parked on and the race is 0 m long.

**5. `RaceSetup.osdCommand(CMD_RACE)`** → `track.startRace(pStart, pFinish,
forMoney)` and `changeActiveSection(track)`, which re-enters `Valocity` with
`prev` now a `RaceSetup`.

## The five defects

### 16. `java.lang.Vector3` arithmetic is in place, and two natives weren't

`City.startRace` computes the two grid slots like this:

```java
Vector3 slot = new Vector3(dir);
slot.mul(1.75f);                        // result DISCARDED
slot.rotate(new Ypr(±1.57f, 0, 0));     // result DISCARDED
slot.add(raceStart);                    // result DISCARDED
```

Three calls whose return values are thrown away (`assign 27`), yet the
outcome is used. That only works if the calls mutate the receiver, and the
shipped bytecode confirms it — `add`, `sub`, `mul`, `diff` are *script*
methods:

```
java.lang.Vector3.add(Ljava.lang.Vector3;)Ljava.lang.Vector3;  nlocals 2
   0 member 2 / 1 load.local 1 / 2 field.ref Vector3.x
   3 field.ref Vector3.x / 4 assign 39          // assign 39 == `+=`
   (the same for y and z)
  15 load.local 0 / 16 return                   // return this
```

`normalize()` is declared `()V`, which says the same thing. But
`Vector3.rotate(Ypr)` and `Vector3.rotate(Vector3,float)` are native in the
host, and both built a fresh vector and returned it. `slot` therefore stayed
a plain copy of `dir`, both grid slots came out identical, and the player and
the bot were parked on top of each other:

```
   player   java.game.Vehicle      pos -10.96 1.00 1.16  ypr -1.30
   bot      java.game.Vehicle      pos -10.96 1.00 1.16  ypr -1.30
```

Both overloads now write the result back into the receiver and return it. The
slots come out 3.5 m apart — exactly 2 × 1.75.

### 17. `member N` is a NODE COUNT, and it says whether a field has a receiver

`0x11` was being read as a flag (1 = implicit `this`, 2 = qualified). Its
immediate is actually the **number of nodes in the member chain it opens**, so
the group spans pcs `[pc+1 .. pc+imm]`, and that is what decides whether a
`field.ref` inside it has a receiver on the stack. The group's first node is
either the chain root — an explicit receiver expression — or the first member
of an implicit-`this` chain; every node after it reads a member of whatever
the node before it produced.

```
member 2 / load.local 1 / field.ref ControlSetState.NGROUPS
    -> local1 is a receiver, evaluated and discarded

member 2 / field.ref City.trRaceFinish / field.ref Trigger.trigger
    -> implicit this; the NEXT field.ref (GameRef.EVENT_TRIGGER_ON) falls
       OUTSIDE the group and is a bare static read
```

Those two look identical to any heuristic based on the field's declaring
class, which is why the previous rule — "a static of the named class takes no
receiver at all" (defect 11) — got the second one right and the first one
wrong. `java.io.Controller.reset` is the casualty:

```java
for (int i = 0; i < css.NGROUPS; i++)
    if (css.get(i) == 1) activateState(i, 1);
```

`NGROUPS` is a static read through an instance. Leaving the instance on the
stack left `i` unconsumed too, so the frame's evaluation stack grew by two
values per iteration — 16 million entries deep by the time the host died of
`std::bad_alloc`, while the race flag was playing out.

### 18. The member range has to be invalidated when execution leaves it

A member group covers consecutive pcs, so stepping outside the range it
claimed — by falling past its end, or by a jump — ends it. Without that the
range outlived its group, and a later `field.ref` whose pc happened to fall
inside a **stale** range popped a value it did not own. `RaceSetup.enter` was
the casualty: inside the `do { pFinish = ... } while (...)` loop above,
`this.track` started reading as `this`, `getNearestCross` was then called on a
nil receiver, the loop could never satisfy its exit test, and the stack grew
until the host ran out of memory. It only showed on the seeds whose first
finish-line roll was unroutable.

### 19. A nil receiver still has to come off the stack

`0x12`/`0x25` (invoke by name) decided whether a receiver had been pushed by
looking at the *shape* of the value on top of the stack: an object or a class
ref was taken as the receiver, anything else meant an unqualified call. So
when a member chain pushed a receiver that happened to be **nil**, the invoke
left it there and called the method on `this` instead. One stray value per
call, silently.

The same `RaceSetup.enter` loop is where it showed. Once `track` was wrong
(defect 18), `track.map` read nil, and every turn of

```java
do { pFinish = track.map.getNearestCross(pStart, 500 + Math.random()*300); }
while (track.map.getStartDirection(pStart, pFinish) == null);
```

leaked exactly one Nil — 16 million deep before the host died of
`std::bad_alloc`, which is how defect 18 got noticed at all. Both invoke
forms now take the member range as authoritative: a node past the group's
first one reads a member of what the node before it produced, so a receiver
*was* pushed and comes off whatever its type. The shape test survives only as
the fallback for the forms that carry no `member` marker at all.

### 20. The script scheduler could not be shut down

`java.lang.Thread` is real in the host: the scheduler gives each script
thread an OS thread and passes a baton so only one runs VM code at a time.
`Sched::shutdown` woke each task and then waited, unbounded, for the baton to
come back, and finally `join`ed every thread unconditionally. It was also
only ever called from `~Sched`, which runs during static destruction — after
`main` has returned, with nothing left for a waking task to run against.

Quick race is the first path to leave two script threads alive: `Track.enter`
starts one per full entry (`enterAsyncMode_Script`, then
`t.setPriority(Thread.MAX_PRIORITY)`), and a race that ends and re-enters the
city starts a second. The harness printed its complete result and then hung
at exit, every time, with one task wedged inside `mainCv_.notify_one()`:

```
Thread 1  ~Sched -> Sched::shutdown -> pthread_cond_wait
Thread 3  Sched::body -> pthread_cond_signal -> __condvar_quiesce_and_switch_g1
Thread 2  Sched::taskSleep -> parkAndReturn -> pthread_cond_wait
```

Shutdown is terminal, so a thread that will not come back costs nothing to
abandon. Every wait is now bounded (2 s for the baton, 1 s for the thread to
leave `body`), a task that does not answer is marked done and its thread
detached, and `main` runs the shutdown itself through a guard declared after
the VM — so it always happens with a live VM, on every exit path.

## `Input.initControllers` was never its own bug

It used to be gated behind `SLRR_CONTROLLERS`, off by default, because it did
not terminate. It is a straightforward device scan:

```java
Controller.controlFile = controlFile;
int[] slots = new int[MAXPLAYERS];
int i = 0, players = 0;
while (i < slots.length && (name = getDeviceName(i)) != null) {
    if (name != "SysMouse") {
        Controller c = new Controller(world, "0 0 " + players);
        queueEvent(null, EVENT_COMMAND, "device " + i);
        addController(c);
        players++;
    }
    i++;
}
```

and it needed three things the host got wrong elsewhere: `getDeviceName` to
return nil past the end of the device list (defect 5), `!=` on references to
compare identity rather than `Value::i` (defect 9), and `i++` as an
expression to actually increment (defect 6). With those fixed it finishes in
about 2000 nodes, so it now runs by default. Without it `player.controller`
stays null, the `controllable` command is sent to nobody, and there is no
player side at all.

## What the player's side looks like now

The commands the script issues while entering the city, with the receiver
handle each one went to:

```
#886  transmission 1 / steerhelp 0.666 / asr 0 / abs 0 / transmission 5
#938  AI_level 1.000000
#886  corpse 0 0
#938  renderinstance 940
#938  controllable 886          <- the bot brain takes its own car
#938  AI_suspend
#523  reset / reload / setsteer 0 / transmission 1 / steerhelp 0.666
#5    controllable 523          <- the player's CONTROLLER takes the player's car
#961  dist 2.0 10.0 / smooth 0.5 0.5 / force 1.6 0.5 -0.7 / torque 0.1
#961  roll 0 / render 0 0 0 1 3
#0    viewport 0 / camera 961 / obs_add 523
#5    osd 300
#7    enable / activate 5
```

so: car 523 is the player's, controller 5 drives it, camera 961 is the chase
camera and the viewport follows 523, and the HUD is up. Then the grid, then
`CMD_RACE`:

```
#938  AI_BeginRace 1.0
#523  cruise 0
#523  start
#886  start
#938  AI_race 341.006104,1.647059,507.954193 523
```

One `AI_race`, naming the player's car as the rival — the bot is racing *you*.

## Driving it

`controllable <id>` only tells the engine which car a human steers; the axes
themselves are native and no script reads them, so in a headless harness
something has to supply them. `driver` picks what:

* `autopilot` — a clean driver on the racing line (the default)
* `flatout` — never lifts: full throttle, no brake
* `coast` — never touches the throttle

Both cars are then stepped through the same vehicle model the demo uses, fed
through `gameTriggerStep` so the script's own 20 m finish sphere can fire, and
the scheduler is turned so the timers the finish handler arms actually run.

```
the cars:
   player   Shimutshibu_Focer_RC_300     1086 m route, mu 1.36, driver skill 1.00
   raceBot  Hauler_s_SuperDuty_Extra_750 1073 m route, mu 1.27, aiLevel 1.00

the race:
   player   Shimutshibu_Focer_RC_300      35.0 s  1085 m of 1086   top 182 km/h
   raceBot  Hauler_s_SuperDuty_Extra_750  35.4 s  1071 m of 1073   top 155 km/h
   winner: THE PLAYER by 0.39 s
   finish trigger fired 2 time(s); raceState 0
   after the flag : raceState 1, 3 timer(s) left, actualState java.game.RaceSetup
```

The last line is the loop closing: the flag plays out, the city hands control
back to `RaceSetup`, and the commands that follow show a **fresh opponent**
rolled for the next race — a new car, a new handle, a new `AI_level`. That is
quick race working: pick a race, run it, get the flag, pick another.

## The quick-race loop, and what a headless host does to it

The commands after the flag show a *fresh* opponent being built, which turns
out to be the shipped quick-race loop. `City.handleEvent`, on the finish
event:

```java
if (!new YesNoDialog(player.controller,
                     DF_MODAL | DF_DEFAULTBG | DF_FREEZE,
                     "QUICKRACE", "Want another Race?").display())
    startQuickRace();
```

and `City.startQuickRace` is

```java
Frontend.loadingScreen.show();
createQuickRaceBot();                    // a new car, a new aiLevel
raceState = 1;
if (GameLogic.racesetup == null) GameLogic.racesetup = new RaceSetup();
GameLogic.changeActiveSection(GameLogic.racesetup);
```

So quick race really is a loop: race, flag, "Want another Race?", new
opponent, back to the picker.

The catch is `display()`:

```java
int display() {
    if (!shown) show();
    wait();                 // Object.wait() - blocks on the dialog's monitor
    hide();
    return result;          // set by Dialog.osdCommand when a button is hit
}
```

`wait()` blocks until a button sets `result`. On the host's scheduler thread
there is no task to park, so `taskWait` is a no-op, `result` is still 0, and
`!display()` is true — **an unanswered modal reads as "yes" to everything.**
Worse, nothing slows the next one down, so both `startQuickRace()` calls land
inside a single event dispatch, and the second one enters the picker while
`actualState` is already the picker.

That is what makes the next section fatal rather than merely odd.

## The degenerate re-entry

`RaceSetup.enter` opens with

```java
lastState = prev;
track     = (City)prev;
```

so entering the picker with **itself** as `prev` leaves `track` pointing at
the RaceSetup, `track.map` nil, and the finish-line loop unable ever to
satisfy its exit test. That is reachable: the city runs `startQuickRace` twice in one dispatch, for
the reason above, and the second `changeActiveSection(racesetup)` arrives
when `actualState` is already the picker. `SLRR_SECTION_TRACE=1` prints every
section change, names the caller, and flags it:

```
SplashScreen -> Valocity     from ?
Valocity     -> RaceSetup    from java.game.Valocity.enter
RaceSetup    -> Valocity     from java.game.RaceSetup.osdCommand
Valocity     -> RaceSetup    from java.game.City.startQuickRace
RaceSetup    -> RaceSetup    from java.game.City.startQuickRace   (SAME OBJECT)
```

The harness stops the flag playout as soon as the city has handed back to the
picker, which is the end of the race and as far as `--quickrace` is meant to
drive the game — but both calls land in one dispatch, so that break can come
too late. The playout is therefore bounded in nodes as well, and a runaway
is reported rather than hung on:

```
   the flag playout ran away: 80000005 nodes without settling
   after the flag : raceState 1, 3 timer(s) left, actualState java.game.RaceSetup
```

The real repair is upstream, in `Object.wait()` on the scheduler thread: a
modal with nobody to answer it should not read as answered. Changing that
touches all 71 `display()` sites in the corpus, so it is its own piece of
work.

## Regression state

The `getNearestCross` radius assertion in `--ground` was encoding the old,
wrong reading. It now tests the decoded semantics directly, with the
discriminator the script needs:

> three crossings sit 90.1, 11.2 and 95.5 m from the probe point; asking for
> ~5 m gives the 11.2 one and asking for ~95 m gives the 95.5 one. A radius
> reading would answer 11.2 to both.

`--diff4` still reports "method not found" for every probe: it wants
`orprobe`/`arrprobe` methods patched into `java.game.OptionsDialog`, which
are not in this install. Environmental, not a regression.

Everything else is green: 24 harnesses, `--diff4`'s probes the only failure.
`--quickrace` passes 12 of 12 seeds, with the flag playout bounded on seed 5;
the three driver styles behave as designed (flat-out wins by 6.77 s where
autopilot wins by 0.39 s, coast does not finish); and `--demo attract` still
passes 8 of 8, so none of the five fixes disturbed attract mode.

## Still open

* Car-to-car collision is not modelled, so the two cars pass through each
  other on the grid and in traffic.
* `player.controller` exists but the harness never reads an axis through it;
  the driver models stand in for a human.
* `VehicleType.prevalence` sums to 12736 — the field is not a percentage.
* `0x08` sel 44, 318 uses, still unknown.
* `haltTrafficPath` is never called by any script.
* `AI_follow` does not route.
* `klampiPatch` values are still undecoded.
* `Object.wait()` is a no-op off a task thread, so every modal dialog in the
  corpus reads as "yes" the instant it is shown. 71 `display()` sites.
