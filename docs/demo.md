# The demo, and the fifteen host defects it uncovered

Attract mode is the game's own unattended demo: the main menu hands the city
`GM_DEMO` and the city races two random bots against each other, for ever.
Getting it to run end to end turned out to be the broadest test the host has
had, because the demo touches the whole stack at once — the menu, the car
tables, the road graph, the scene graph, the timers and the AI. Fifteen
separate faults sat in the way, nine of them in the bytecode interpreter
itself, and every one was costing far more than the demo.

`--demo attract` is the new harness, and it holds the demo to its own
definition: two bots in cars assembled from the `.cfg` files the demo's own
picks name, racing the routed street race to the line, the finish line
firing, and the city coming round for the next one. `seed N` varies the whole
run.

## What the demo actually is

Decoded from the bytecode, in the order it runs:

**1. `MainMenuDialog.osdCommand`, the demo case**

```java
Frontend.loadingScreen.show();
GameLogic.loadDefaults();
GameLogic.timeout  = 60 * 10;              // the attract loop's run length
GameLogic.gameMode = GameLogic.GM_DEMO;    // GM_DEMO == 5
GameLogic.setTime(Math.random() * 24 * 3600);
GameLogic.changeActiveSection(new Valocity());
```

**2. `City.enter`, the `GM_DEMO` branch** — two random bots instead of a player

```java
osdEnabled = 0; enableOsd(0);
if (player.car != null) {                  // the demo owns the car slot
    player.car.destroy();
    player.controller.command("leave " + player.car.id());
    player.car = null;
}
raceBot = new Bot((int)(random()*59), (int)(random()*1234), random(), 2, 2, 1);
demoBot = new Bot((int)(random()*59), (int)(random()*1234), random(), 2, 2, 1);
raceBot.command("osd 0");
demoBot.command("osd 0");
VehicleDescriptor vd = GameLogic.getVehicleDescriptor(VehicleType.VS_DEMO);
raceBot.createCar(new Vehicle(map, vd.id, vd.colorIndex, vd.optical,
                              vd.power, vd.wear, vd.tear));
vd = GameLogic.getVehicleDescriptor(VehicleType.VS_DEMO);
demoBot.createCar(new Vehicle(map, vd.id, ...));
// both cars: setParent(map), setMatrix(posStart, oriStart), "reset", "reload"
player.car = demoBot.car;                  // the attract-mode trick
changeCamTarget(demoBot.car);
changeCamTarget2(raceBot.car);
```

`player.car = demoBot.car` is the trick that makes the whole thing work with
no player: every camera and HUD path that keys off the player car just
follows the demo bot.

The `Bot` constructor's six arguments are *not* what their call site suggests
at a glance. `Bot.<init>(IIFFFF)` assigns them in reverse local order:

```java
Bot(int nameIdx, int seed, float color, float optical, float engine, float aiLevel)
```

so `new Bot((int)(random()*59), (int)(random()*1234), random(), 2, 2, 1)` is a
random racer name, a random appearance seed, a **random paint colour**,
condition and tune level 2, and `aiLevel = 1` — the maximum. The demo races
two fully-tuned, maximum-skill bots; the `random()` is the colour, not the
skill.

The demo also loads the city *lighter*, in both the day and the night arm of
`Valocity.enter`:

| | career (day) | demo (day) | demo (night) |
|---|---|---|---|
| traffic | nine car types, 113 cars | `addTraffic(GRT_POLICECAR, 50, 2, 5, 2)` | 20 |
| pedestrians | `setPedestrianDensity(0.003)` | 0.003 | 0.0005 |

**3. `Valocity.enter`'s tail** — pick a finish and go

```java
demoBot = challenger;  raceBot = challenged;  raceState = 1;
Vector3 finish;
do { finish = map.getNearestCross(posStart, 500 + Math.random()*1000); }
while (map.getStartDirection(posStart, finish) == null);
changeCamChase();
startRace(posStart, finish, 0);
```

**4. `City.startRace(start, finish, prize)`** — the grid

```java
Vector3 dir = map.getStartDirection(start, finish);
Ypr     ori = new Ypr(dir);
// ... if raceBot.dummycar: hide the dummy 10 km under the map and
//     build the real car where it stood (the challenge-a-street-car flow)
mRaceBot = nav.addMarker(raceBot);
map.haltTrafficCross(raceStart, 15);                 // clear the junction
Vector3 cam = raceStart.add(new Vector3(dir).mul(7)); cam.y = 3;
Vector3 slotA = raceStart.add(new Vector3(dir).mul(1.75f).rotate(new Ypr( 1.57f,0,0)));
Vector3 slotB = raceStart.add(new Vector3(dir).mul(1.75f).rotate(new Ypr(-1.57f,0,0)));
if (Math.random() > 0.5f) swap(slotA, slotB);        // who gets which side
mStart  = nav.addMarker(Marker.RR_START,  raceStart,  3);
mFinish = nav.addMarker(Marker.RR_FINISH, raceFinish, 3);
trRaceFinish = new Trigger(map, null, raceFinish, "dayrace_finish_trigger");
addNotification(trRaceFinish.trigger, EVENT_TRIGGER_ON, EVENT_SAME, null,
                "event_handlerRaceFinish");
finishObject = new RenderRef(map, <rid 054d:0070>, "finishObject");
// raceBot -> slotA, demoBot -> slotB (else the player -> slotB)
//   car.command("reset"); car.setMatrix(slot, ori);
//   car.command("stop"); car.command("idle");
//   brain.command("AI_BeginRace 0.5");
setEventMask(EVENT_TIME);
abandoned = 0;
addTimer(1, 9);
```

The whole grid comes out of that one `dir` vector — both slots are
`start ± 1.75 m` across it and the chase camera sits 7 m along it — which is
why `getStartDirection` has to be the direction of the *route*, not of
whatever lane the start happens to sit on.

**5. The countdown**, four timers on the city's own `GameType`:

| timer | does |
|---|---|
| 9 | `setMessage("3")`, `speech3.play()`, `addTimer(1,10)` |
| 10 | `setMessage("2")`, `speech2.play()`, `addTimer(1,11)` |
| 11 | `setMessage("1")`, `speech1.play()`, `raceBot.brain.command("AI_BeginRace 1.0")`, `addTimer(1,12)` |
| 12 | `setMessage("GO!")`, `speechGO.play()`, `startRace2()` |

So **`AI_BeginRace <t>` is sent twice**: 0.5 when the cars are placed, 1.0 one
second before green.

**6. `City.startRace2()`** — the green light

```java
if (player.car != null) { player.car.setCruiseControl(0); player.car.command("start"); }
if (demoBot != null) {
    raceBot.car.command("start");  demoBot.car.command("start");
    raceBot.startRace(raceFinish, demoBot);     // AI_race <finish> <demoBot's car id>
    demoBot.startRace(raceFinish, raceBot);     // AI_race <finish> <raceBot's car id>
}
if (GameLogic.klampiPatch == 2 || klampiPatch == 3) {
    player.controller.command("viewport 0");
    player.controller.command("osd 0");
    raceBot.brain.command("camera " + cam.id());
    if (klampiPatch == 3) { raceBot.brain.command("osd " + osd.id()); ... }
}
```

That last block is what the brain's `camera` / `osd` / `viewport` commands are
*for*: in attract mode the bot brain drives the camera, so the demo films
itself. It is gated on `GameLogic.klampiPatch`.

**7. The finish trigger** fires `event_handlerRaceFinish`, which arms timer 14:

```java
if (gameMode == GM_DEMO) {
    System.timeWarp(1);
    cam.command("simulate 0");
    cleanupRace();
    GameLogic.changeActiveSection(parentState);   // and round again
}
```

A new random crossing every lap — that is the attract loop.

## The fifteen defects

### 1. `jump.back` (0x16) was unconditional

Three uses corpus-wide, and all three are the `while` of a do-while:

```
GameLogic.<init>    ++i ; numplayers ; op 11      jump.back -80
Valocity.enter      !map.getStartDirection(..)    jump.back -30
RaceSetup.enter     !map.getStartDirection(..)    jump.back -32
```

It shared `0x14`'s body, which jumps unconditionally, so all three were
`while (true)`. The demo is where it shows: the host sat in
`do { pick a crossing } while (unreachable)` routing the city for ever, even
though every pick routed on the first try. **0x16 pops a condition and
branches when it is true.**

Splitting it out also meant giving `0x14` its own body again — it is the
short-circuit branch of `&&` and `||`, and a botched edit briefly made it pop
a value, which flipped `if (h > 4 && h < 22)` and put the city into its night
dressing at one in the afternoon.

### 2. `invoke.super` never resolved anything

`0x26`'s immediate was read only as a `Const::Ref` (class + name + descriptor).
A super call needs neither the class nor the descriptor, so the compiler emits
the bare **name** string instead, and the Ref branch left the method name
empty, `resolve` found nothing, and **every `super.<method>(...)` in the
corpus was a silent no-op.**

`Valocity.enter`'s `super.enter(state)` is the whole of `City.enter` — the race
bots, the police scouts, the cameras, the triggers — so attract mode reached
`startRace` with `raceBot` and `demoBot` still null.

### 3. `++` and `--` as expressions did nothing

`op 0x07` selectors 23–26 were documented as "value passes through". They are
not markers; they are the increment *expressions*, 118 of them in 44 methods
(`--opscan 0x07 3 23 26`):

```java
osd.buttonCommand[osd.buttons++] = cmd;        // every menu had one button
delimiters.indexOf(c, progress++);             // StringTokenizer never moved
elementData[elementCount++] = o;               // Vector.addElement overwrote slot 0
while (x--) { ... }                            // for ever
while (++i < numplayers) { ... }               // GameLogic.<init>, for ever
```

The last one is why constructing a `GameLogic` to get its `player` exhausted
memory. Selector numbering follows the statement forms at `0x08`:
23 post-increment, 24 post-decrement, 25/26 the prefix forms.

### 4. Primitive fields defaulted to null

An `int` or `float` field with no initialiser was left `Nil`, and `nil == 0`
compares a reference against a number and comes out false. `java.util.Vector`
is where that turns fatal:

```java
int elementCount;                    // no initialiser
boolean isEmpty() { return elementCount == 0; }
```

`isEmpty()` was permanently false, so **every
`while (!v.isEmpty()) v.removeElementAt(0)` in the corpus was an infinite
loop** — including the first thing `GameLogic.loadDefaults` does.
`Class::fieldPrim` now records each slot's kind from its descriptor and
`alloc` zeroes the primitives.

### 5. `ResourceRef.id()` returned the resource id

It is a **live-object handle**, not a resource id. The corpus passes it around
as the name of a specific object:

```java
brain.command("camera " + cam.id());
controller.command("controllable " + player.car.id());
brain.queueEvent(null, EVENT_COMMAND, "AI_race " + p + " " + rival.car.id());
```

Two cars of the same model have to be distinguishable, so a resource id cannot
serve — and worse, an object built without a resource had id 0, so the demo
told both brains to race car 0. `NodeState` now carries a unique `handle`;
`rid()` is the resource form, for resource lookups.

### 6. `getNextChild` was a cursor, not a sibling link

`countChildNodes` and `getChildNodes` both walk

```java
ResourceRef r = getFirstChild();                    // on this
while (r != null) { n++; r = r.getNextChild(); }    // on the CHILD
```

so `getNextChild()` means **next sibling**. Advancing a cursor on the receiver
instead made the second call ask the first child for *its* children, which it
has none of, so **every resource-tree walk in the corpus stopped after one
node**. `GameLogic.initVehicleTypes` saw one car type where cars.rpk has nine.

### 7. `Input.getDeviceName` returned `""` past the end

Every caller walks the device list with
`while (i < n && (name = getDeviceName(i)) != null)`, and an empty string is
not null. `Input.initControllers` and `ControlSet.<init>` spun — 3.1 million
calls before the node budget stopped the city entering at all. **Null past the
end.**

### 8. `createNativeInstance(parent, rid, type, name)` was a no-op

The rid-taking form of `create_native`, and the one `java.util.resource.Dummy`
uses:

```java
Dummy(GameRef parent) { createNativeInstance(parent, GameRef.RID_DUMMY, null, "dummy"); }
```

which `java.render.Group` extends. A Group was a live object sitting outside
the scene graph, so every UI node parented to its group was unreachable from
the world-tree root and nothing drew. It stayed hidden only while
`Vector.addElement` was broken (defect 3), because `Osd.beginGroup` returns
`groups.size() - 1` and a size that never grew returned −1, so there was no
group to parent to.

Related: `GameRef`'s flag block is `EVENT_*` for the event mask plus four node
flags — `TC_ACTIVE 1`, `TC_PASSIVE 2`, **`WORLDTREEROOT 16`**,
`WORLDTREELEAF 64`. `Group(Osd osd)` calls `super(osd, GameRef.WORLDTREEROOT)`:
the Osd is only the owner, and the *flag* is what puts the group in the world.
`setFlags` now honours it. `--ui` went from a flat list of 16 nodes to the real
hierarchy: root → Osd + Group → the buttons.

### 9. `GameRef.create(parent, resource, type, name)` returned null

This is the engine's **resource-to-script binding**, and the one call that
turns a pack entry into a live object. A kind-8 entry's record names its
implementation, and for a car also its assembly file:

```
Baiern_CoupeSport  ->  script cars\racers\Baiern_data\scripts\Baiern_CoupeSport.class
                       native car cars\racers\Baiern_data\scripts\_main_CoupeSport.cfg
```

**1546 entries across the install carry a `script` line, naming 1497 distinct
classes** — every car, every engine, every suspension part. The class is
matched on the record's *basename*, because the record's path is where the
file sits on disk and bears no relation to the class's package
(`java.game.cars`). Some records give a dotted class name instead
(`script java.game.parts.BodyPart`). The constructors these classes carry take
one int, the engine handle, and ignore it beyond passing nothing to `super()`.

Two call sites in the demo's path depend on it. `GameLogic.initVehicleTypes`
builds the car table:

```java
ResourceRef[] kids = GameLogic.VEHICLETYPE_ROOT.getChildNodes();
vehicleTypes = new VehicleType[kids.length];
for (i = kids.length - 1; i >= 0; i--) {
    vehicleTypes[i] = (VehicleType) new GameRef().create(null, kids[i], null,
                                                         "VehicleType");
    vehicleTypes[i].init();
}
```

and `Vehicle`'s seven-argument constructor builds the car itself:

```java
chassis = (Chassis) create(parent, new GameRef(vd.id), "0,0,0,0,0,0", "Vehicle");
```

so the **model lives on `Vehicle.chassis`**, and the `Vehicle` is only the
wrapper. Returning null left `vehicleTypes` full of nulls, so
`getVehicleType(mask)` answered null for every mask, and both demo bots got a
car with no chassis at all.

`VEHICLETYPE_ROOT` is **cars.rpk entry 0x1000, kind 8, named `vehicle`**, and
its nine children are the car makers' vehicle types. An entry's `typeId` is
its parent link, resolved through its own pack's dependency table, so a child
can live in any pack that depends on the parent's. `--kids` prints the table,
and for 0x1000 it is decisive:

```
cars.rpk        kind 8   vehicle         9 children  (Baiern_VT, Duhen_VT, ...)
particles.rpk   kind 14  waterfall0      0
parts.rpk       kind 8   ShockAbsorber   0
*_Emer.rpk      kind 6   ignition        0
```

With the table live, the nine types carry 125 models between them:

```
Baiern_VT        20 models, mask 63, first model rid 00a9:0006
Duhen_VT         20 models, mask 63, first model rid 00ac:0006
Einvagen_VT      16 models, mask 63, first model rid 00a0:0006
Ishima_VT        15 models, mask 63, first model rid 00a6:0006
Shimutshibu_VT   15 models, mask 63, first model rid 00a6:0006
MC_VT            15 models, mask 59, first model rid 00a6:0109
Emer_VT           9 models, mask 63, first model rid 00a0:0006
Prime_VT          2 models, mask 18, first model rid 0040:0006
Hauler_s_VT      13 models, mask 63, first model rid 009a:0006
```

`mask 63` is all six vehicle sets (`VS_DEMO 1`, `VS_USED 2`, `VS_STOCK 4`,
`VS_DRACE 8`, `VS_NRACE 16`, `VS_RRACE 32`).

### 10. The bot brain replaced the create natives instead of chaining them

`installBotNatives` runs last and took ownership of `GameRef.create`,
`create_native` and `createNativeInstance` outright, to watch for its own
`"BOTBRAIN"` resource — which made defects 8 and 9 unfixable, because those
are the same three natives. `VM::chainNative` registers a hook in front of an
existing native and returns the old one's value, so the brain now only
watches.

### 11. One native payload per object, shared by twenty types

`Obj` carried a single `shared_ptr<NativePayload>`, and **twenty payload types
competed for it**: `NodeState`, `PartState`, `ChassisState`, `GameTypeState`,
`WheelState`, `ViewportState`, `CameraState`, `TextState` and the rest. Any
object that is two things at once thrashed. A
`java.game.parts.bodypart.Chassis` is both a part and a scene node; a
`java.render.Group` is both a `GameType` and a scene node; so whichever native
touched the handle last wiped what the other had stored.

The demo's chassis lost its resource entry **68 times in one run** — the entry
was stamped on, then the next part native replaced the payload, then the next
`nodeOf` made a fresh empty one. The symptom was a car that knew its class but
not its entry.

`Obj` now holds a payload **per type** (`get<T>()`, `ensure<T>()`,
`attach()`), and the fetch is a linear scan over a handful of entries. A
defensive guard in `wheelStateOf` — "only attach a WheelState if nothing else
owns the slot" — was a symptom of the same thing and is gone.

This is the third time the single-slot design has cost a bug: the project
notes already record `ResState` and `NodeState` silently wiping each other.

### 12. `AI_BeginRace` set a hold that nothing cleared

The brain's launch hold is one line — `if (countdown > 0) limit = 0` — and
`AI_BeginRace <t>` sets it. Nothing released it, so a bot that had been
staged never moved again: both demo bots sat on the grid and covered 117 m of
a 647 m race in 228 s of simulated time. It went unnoticed because
`--streetrace` sends `AI_race` on its own, without staging first.

Nothing in the engine's command set says "go", so what releases the hold has
to come from the ORDER the city sends these in:

```
T-4  grid   brain.command("AI_BeginRace 0.5")
T-1  "1"    brain.command("AI_BeginRace 1.0")
T-0  "GO!"  car.command("start");  AI_race <finish> <rival>
```

**`AI_race` is the green light**, and it now clears the hold. That also
settles what the two `AI_BeginRace` values are: a launch-readiness ramp, not
a countdown in seconds — 0.5 arrives four seconds from green and 1.0 one
second from green, which no reading as "seconds remaining" fits.

### 13. A static field reference ate the object underneath it

`0x1B` resolves its receiver by the field's declaring class, which is right
for an instance field and wrong for a static. `GameRef.EVENT_TRIGGER_ON` is a
static **on the class of the object sitting under it**:

```java
addNotification(trRaceFinish.trigger, GameRef.EVENT_TRIGGER_ON, EVENT_SAME,
                null, "event_handlerRaceFinish");
```

The trigger is pushed, then a static declared on `GameRef` is read. Matching
by declaring class alone made the trigger the receiver, so the static replaced
it on the stack, **every argument shifted down one**, and the call registered
a notification on a null target. Nothing in the corpus could fire a trigger
because of it. A static of the named class now takes no receiver at all.

### 14. A string was not a receiver

Three separate places only accepted an object (or a class) as a call
receiver, and a `java.lang.String` fell through all of them:

| place | what it did |
|---|---|
| `0x1A` resolved invoke | `recv = (r.t == VT::Obj) ? r : nil` — dropped it |
| `0x12`/`0x25` by-name invoke | fell back to `this`, which has no such method |
| the by-name call itself | `invoke(m, callee.t == VT::Obj ? callee : nil, args)` |

and once the nil-receiver guard of defect 4's fix was in place, that declined
the call too. All four had to go. `java.lang.String.token(int)` is a *script*
method called on a string, so

```java
int who = name.token(0).intValue();
```

the first line of `City.event_handlerRaceFinish`, returned null, then 0, which
matched no car — so even a trigger that did fire changed nothing.

### 15. Triggers did not exist: no volumes, and `addNotification` was a no-op

`java.game.Trigger` builds its `GameRef` with a **geometry descriptor string**
as the third constructor argument, and the host ignored it:

```java
Trigger(world, res, pos, float r, name)        // "<pos>,0,0,0,sphere,<r>"
Trigger(world, res, pos, sx, sy, sz, name)     // "<pos>,0,0,0,box,<sx>,<sy>,<sz>"
Trigger(world, res, pos, name) { this(world, res, pos, 20, name); }
```

so `City.startRace`'s `new Trigger(map, null, raceFinish,
"dayrace_finish_trigger")` is a **20 m sphere on the finish line**. The same
third argument is a car's `"0,0,0,0,0,0"`, which names no shape and is left
alone.

`GameType.addNotification(target, mask, same, [filter,] handler)` — "call
`handler` on me when `target` raises any of `mask`" — was a no-op, so nothing
was ever listening either. Both are implemented now, with the volume test
driven per frame against the cars.

One more decode fell out of it: the handler's **third argument is the id of
what entered, as text**, not the trigger's own name. `event_handlerRaceFinish`
reads `name.token(0).intValue()` and compares it against `player.car.id()`,
`raceBot.car.id()` and `demoBot.car.id()`, so the string has to carry the
crossing car's handle.

## The script resource-id namespace

Note the rids above: `Ishima_VT` and `Shimutshibu_VT` both name `00a6:0006`,
and `Einvagen_VT` and `Emer_VT` both name `00a0:0006` — and those are four
different cars. The high half is not a pack index (0x00a6 appears in three
different car packs and 0x0342 fits four), and the low half is not globally
unique either: entry 6 is the first car in all ten car packs.

The host already had the answer, in the `0x0E` literal handler, and was not
using it: **the high half indexes the literal's own module CONS table, and
what it points at is the .rpk path the entry id belongs to.**

```
java.game.cars.Hauler_s_VT:  009a:0006  ->  "cars\racers\SuperDuty.rpk"
java.game.cars.Baiern_VT:    00a9:0006  ->  "cars\racers\Baiern.rpk"
```

so a script resource reference is (pack path, entry id), fully determined.
It reads as a bare number only because the strings it points at cluster near
the end of CONS. Resolving the low half in that pack is right nine times out
of nine:

| class | pack that owns its script entry | low | entry |
|---|---|---|---|
| Baiern_VT | cars/racers/Baiern.rpk | 0006 | Baiern_CoupeSport |
| Duhen_VT | cars/racers/Duhen.rpk | 0006 | Duhen_SunStrip_1_5_DVC |
| Einvagen_VT | cars/racers/Einvagen.rpk | 0006 | Einvagen_110_GT |
| Ishima_VT | cars/racers/Enula.rpk | 0006 | Ishima_Enula_WRY |
| Shimutshibu_VT | cars/racers/Focer.rpk | 0006 | Shimutshibu_Focer_RC_200 |
| MC_VT | cars/racers/MC.rpk | 0109 | MC_GTB |
| Emer_VT | cars/racers/Nonus.rpk | 0006 | Emer_Nonus_Street_GT |
| Prime_VT | cars/racers/Prime.rpk | 0006 | prime |
| Hauler_s_VT | cars/racers/SuperDuty.rpk | 0006 | Hauler_s_SuperDuty_500 |

`ResourceRef.set(I)` now records that pack on the handle (`NodeState::ownerPack`),
so `create` resolves the entry outright instead of guessing by id.
`SLRR_RID_TRACE` prints every literal with the class it appears in and the
pack it resolves to.

## Two road natives, decoded

**`getNearestCross(p, d)`** — `d` is a **target distance**, not a search
radius: the crossing returned is the one whose distance from `p` is closest to
`d`. Three call sites settle it. `City.prepareNightRace` does

```java
pS = map.getNearestCross(posStart);        // 1-arg: plain nearest
pF = map.getNearestCross(pS, 150);         // 150 m away -> a drag strip
dirS = map.getStartDirection(pS, pF);
```

and under a radius reading `pF` would come back as `pS` itself, with no
direction to be had. The demo's `do { } while` would also spin, since a radius
reading is deterministic in `posStart`. `Track.changeCamTV` passes 0, where
both readings agree. So: nearest crossing *to a distance*, with `d <= 0`
degenerating to plain nearest.

**`getStartDirection(from, to)`** — the heading of the first 8 m of the
**route** from `from` to `to`, and **null when there is no route**. Both halves
matter: the grid is built entirely out of this vector, and the lane tangent at
the start points the wrong way half the time; and null is what makes the
demo's retry loop terminate on a routable pick.

## What the demo does now

```
gameMode        : GM_DEMO (5), timeout 600 s
GameLogic.player: built
loadDefaults    : ran
VEHICLETYPE_ROOT rid 0342:1000 -> vehicleTypes[9]
roads           : 5430 paths, 375169 m
traffic spawned : 173 cars
pedestrians     : 6 types, density 0.000300 /m^2 -> 10 walking

raceState       : 1
start           : 287 1 817
finish          : 806 7 881   (523 m away straight)
route           : found, 647 m over 27 points
raceBot  chassis Shimutshibu_Focer_RC_200
                 car cars\racers\Focer_data\scripts\_main_Focer_RC_200.cfg
demoBot  chassis Baiern_CoupeSport
                 car cars\racers\Baiern_data\scripts\_main_CoupeSport.cfg
countdown       : 17 timer dispatches over 8.00 s

commands the demo issued, in order:
   GameRef #1633  transmission 1 / steerhelp 0.666 / asr 0 / abs 0 / reset
   GameRef #954   AI_BeginRace 1.0
   GameRef #1120  cruise 0
   GameRef #1120  start
   GameRef #830   start
   GameRef #954   AI_race 805.98,6.82,881.45 1120
   GameRef #1093  AI_race 805.98,6.82,881.45 830

race started    : yes (2 AI_race commands, 2 of 2 cars resolved to an
                  assembly file)
```

Two different makes, picked at random from the real car table, on a routed
523 m street race, each brain told to race the *other* car by handle — and
both cars resolve all the way down to the `.cfg` the host's own car assembly
reads. `--carview` builds them from exactly those files: the CoupeSport in 146
pieces and 133,752 triangles, the Focer RC 200 in 124 and 93,444. The demo's
cars are not placeholders.

## The race itself

The harness now drives the race the demo set up, rather than stopping at the
grid. Each bot gets a `BotBrain`, the car the demo chose for it assembled
from that car's own `.cfg`, the `AI_level` its `aiLevel` field holds, and the
commands the city sent it — `AI_BeginRace 0.5`, then
`AI_race <finish> <the other car's handle>` — starting from the grid slot
`City.startRace` parked it on. Each bot's rival in the driver is the other
car, which is what its `AI_race` named.

```
   finish trigger : 6 notification(s) registered
      event_handlerRaceFinish   sphere at (806,7,881) r 20.0  mask 0x20

the race:
   Shimutshibu_Focer_RC_200   raceBot    27.4 s     645 m of 647   top 161 km/h
   Baiern_CoupeSport          demoBot    28.8 s     645 m of 647   top 155 km/h
   winner: Shimutshibu_Focer_RC_200 (raceBot) by 1.43 s
   finish trigger fired 2 time(s); raceState 2 right after
   after the flag : raceState 0, changeActiveSection x1
   the attract loop closed: the city asked for its next section
```

That last pair of lines is the demo being a demo. The winner crosses the
line, the 20 m sphere fires, `event_handlerRaceFinish` matches the car by
handle and sets `raceState = 2`, slows time to a tenth and arms timer 14;
timer 14 restores the clock, tells the camera to stop simulating, calls
`cleanupRace()` (which is what puts `raceState` back to 0) and then
`GameLogic.changeActiveSection(parentState)` — a new crossing, a new pair of
cars, another race. **`--demo attract` fails unless that happens.**

Fifteen seeds, fifteen finishes, seven different car models, both bots
winning in different runs and margins from a dead heat to 5.2 s:

```
seed 1      Shimutshibu_Focer_RC_200 (raceBot)  by 1.43 s
seed 2      Shimutshibu_Focer_RC_300 (raceBot)  by 1.84 s
seed 3      Shimutshibu_Focer_RC_200 (demoBot)  by 1.87 s
seed 5      Duhen_SunStrip_1_5_DVC   (raceBot)  by 0.12 s
seed 7      Shimutshibu_Focer_RC_300 (demoBot)  by 3.03 s
seed 11     Baiern_DevilSport        (raceBot)  by 0.79 s
seed 13     Ishima_Enula_WRZ         (raceBot)  by 1.22 s
seed 17     Ishima_Enula_WRZ         (demoBot)  by 2.15 s
seed 23     Duhen_SunStrip_1_5_DVC   (raceBot)  by 1.39 s
seed 42     Ishima_Enula_WRZ         (raceBot)  by 5.21 s
seed 99     Baiern_DevilSport        (raceBot)  by 3.93 s
seed 777    MC_GTB                   (raceBot)  by 2.37 s
seed 1234   Ishima_Enula_WRY         (raceBot)  by 0.00 s
seed 4242   MC_GTB                   (demoBot)  by 0.14 s
seed 65535  Baiern_DevilSport        (raceBot)  by 1.85 s
```

`seed N` is the value `Math.randomize()` restores, not just the initial
state, and that distinction matters: **`randomize()` is called from every car
part's `addStockParts`**, so assembling a car re-seeds the generator. Setting
only the initial state gave the same demo every time, because `loadDefaults`
scans the cars before the demo rolls anything.

## New tools

| mode | what it does |
|---|---|
| `--demo attract [seed N] [time H]` | runs the real `GM_DEMO` path and asserts the two bots race to the line in real cars and the city comes round again |
| `--opscan <0xNN> [ctx] [immLo] [immHi]` | every method using an opcode, with surrounding nodes. Opcode semantics are decoded from how the shipped code uses them, so "where does it appear" is always the first question |
| `--kids <hex id>` | every pack holding an entry with that id, and what hangs under it in the resource tree |
| `SLRR_RID_TRACE` | every resource literal: the class it appears in and the pack it resolves to |
| `SLRR_CREATE_TRACE` | each resource-to-script binding, with the entry and its `script` record |
| `SLRR_SUPER_TRACE` | what each `invoke.super` resolved to |
| `SLRR_PARENT_TRACE` | every scene-graph reparent, child and parent |
| `SLRR_ROAD_TRACE` | every `getNearestCross` / `getStartDirection` and whether it routed |
| `SLRR_TRAFFIC_ARGS` | the arguments of every `addTraffic`, with the car's rid |
| `SLRR_NOTE_TRACE` | every `addNotification`, with its arguments |
| `SLRR_TIMER_DUMP` | the queued timers on each GameType, with their deadlines |
| `SLRR_NAME_TRACE` | every by-name invoke: method, arity, receiver kind |
| `SLRR_JB_UNCOND`, `SLRR_NO_INCDEC`, `SLRR_NO_PRIMZERO` | restore the old behaviour of defects 1, 3 and 4, for bisecting what a correction changed (the same role `SLRR_NO_SHORTCIRCUIT` already played) |

A new report in the demo harness lists **instance calls declined on a null
receiver**. Calling an instance method on null used to run the body with
`self = nil`, so every field read came back nil and every write went nowhere —
which is how defect 4 turned into a hang rather than an error. The call is now
declined and counted, and the count is a map of what the host is still missing.
As of this session the demo's own entry produces an empty list.

## Regression state

`--validate --loop --peds --traffic --race --streetrace --demo --scene --sys
--render` all pass, and `--demo attract` passes on all fifteen seeds above -
each one a different crossing, a different pair of racers and a closed loop;
`--ui` draws its 7 labels and 1 panel from the real menu hierarchy; `--view`
of city.rpk still places 10,110 objects for 1,277,975 triangles; `--smoke`
initialises all 1685 classes without throwing; `--tyrec` is unchanged.

## Still open

- The brain's `camera` / `osd` / `viewport` hand-off is gated on
  `GameLogic.klampiPatch`, whose values are not decoded.
- `VehicleType.prevalence` sums to 12736 for Baiern where its models set 1
  each — something else is being accumulated in `init()`.
- `0x08` assignment form `sel 44` (318 uses) is still unhandled.
- Traffic does not yield to a racing bot: `haltTrafficCross` is called by
  `startRace` now, but `haltTrafficPath` is still uncalled.
- `AI_follow` does not route over the road graph the way `AI_race` does.
- The second lap of the attract loop is not run: `changeActiveSection` is
  called and that is where the harness stops, so the city has never actually
  re-entered and picked a second crossing in one process.
- Collision between the two cars is not modelled, so they can occupy the same
  piece of road; the margins above are a grip-and-power comparison, not a
  wheel-to-wheel race.
- The `.spl` node field `c8`, and the engine's own curve between spline nodes.
