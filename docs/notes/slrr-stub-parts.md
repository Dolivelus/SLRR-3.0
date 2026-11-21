# Seven parts ship as stubs. Their sources are complete.

Seven body and engine parts have `.class` files containing **nothing but a
constructor**, while the `.java` next to them implements the full part
interface. Compiling seven existing files turns them from decorations into
real, tuneable, saveable parts.

## The seven

| part | .class | .java |
| --- | --- | --- |
| Driveshaft | 495 B | 6288 B |
| GrilleGuard | 569 B | 6362 B |
| IgnitionModule | 504 B | 6301 B |
| IndicatorLights | 577 B | 6367 B |
| Radiator | 491 B | 6282 B |
| RollBar | 561 B | 6346 B |
| RollCage | 488 B | 6324 B |

Each shipped class holds one method:

```
RollBar.class   methods: ['<init>']
```

A part that works, for comparison:

```
Bumper.class    methods: ['<init>', 'buildTuningMenu', 'deg2rad',
                          'endTuningSession', 'getparent', 'getparentSlotID',
                          'handleMessage', 'install', 'isTuneable', 'load',
                          'repair', 'save']
```

`Sideskirt.class` is identical in shape. So the full interface is twelve
methods and these seven have one.

## What is missing in game

Each absent method is a feature those parts do not have:

- **`buildTuningMenu` / `isTuneable` / `endTuningSession`** — no tuning UI at
  all. The part cannot be adjusted.
- **`install` / `getparent` / `getparentSlotID`** — no parent-slot logic, so
  no positioning relative to what it is mounted on.
- **`load` / `save`** — position and tuning are not persisted. Even if they
  could be set, they would not survive a reload.
- **`repair`** — no damage handling.
- **`handleMessage`** — no response to engine events.
- **`SetAgain`** — the thread that restores a part's position after the parent
  moves. Without it, placement drifts out of sync.

So roll bars, roll cages, grille guards, indicator lights, driveshafts,
ignition modules and radiators are fitted and then inert, while bumpers,
sideskirts, windows, wings, mirrors and the rest are fully adjustable.

## The sources are one template, seven times

The seven `.java` files are near-identical. Diffing `RollBar.java` against
`RollCage.java` with the class name normalised gives only:

```
<   name = "Roll bar";                 >   name = "Roll cage";
<   prestige_calc_weight = 30.0;       >   prestige_calc_weight = 50.0;
<   drag_reduction = 0.0025;
```

Name, prestige weight, drag. Everything else is the same generic part
implementation. Somebody wrote the template, saved it seven times with the
right constants, and never compiled any of them.

## Fixing it

Compile the seven `.java` files. The code is already written and matches the
pattern every working part uses, so this is the cheapest content work
available — no new design, no new assets.

Two things to check first, because untested code is still untested:

1. **`SetAgain` is a second class in the same file.** Each of these sources
   declares both the part and a `SetAgain extends Thread` helper. That means
   compiling produces two classes per file, and it also means the scan that
   found these reports `SetAgain` as a source-only method on about twenty
   other files where it is a genuine second class rather than a mismatch.
2. **`Thread` in this engine is a real OS thread.** `SetAgain` is a
   position-restore thread, so seven more part types each spawning one is
   worth watching given the memory behaviour described in
   `slrr-memory-caps.md`.

## How this was found

`tools/srcsync.py` compares every shipped `.class` against the `.java` beside
it. Of 133 pairs, 30 differ by method name; seven of those are the stubs above
and most of the rest are the `SetAgain` second-class artefact.

Two false alarms it produced on the way are worth recording, because both read
as alarming findings:

- `return partOnSlot(x);` parsed as a method definition, since `return ` looked
  like a return type. That made twenty files appear to have source-only
  methods.
- A complete one-line method — `public void SetSFX_ignition(int i) { f = i; }` —
  did not parse as a definition at all, because the pattern expected the line
  to end after the parameter list. That made **`Chassis.java` look like it was
  missing six audio methods its `.class` had**, when in fact it declares all
  six on lines 1380–1385. A warning that recompiling `Chassis.java` would
  delete the game's sound configuration would have been completely wrong.

A clean result from this tool means the method *names* match. Bodies are not
compared, so it is necessary and not sufficient.
