# The compile button: what happens when you actually press it

Tested by running the game under Wine and clicking it. Results, in order of
how much they matter.

## 1. It fails on a stock install

Exactly as predicted. First press, with nothing modified:

```
!Unknown field name "wheel_radius" in file "java.game.Catalog" at line 1827
!Unknown field name "wheel_radius" in file "java.game.Catalog" at line 1836
!Unknown field name "wheel_radius" in file "java.game.Catalog" at line 1844
```

`Catalog.java:1820`:

```java
Part tire = new Part();
tire = create( null, new GameRef(parts), "0,0,0,0,0,0,", "temp tire");

if (tire && tire instanceof Tyre)
{
    if( tire.wheel_radius*2.0/25.4 <= 14)      // <- rejected
```

`tire` is declared `Part`. `wheel_radius` is declared on `Tyre`
(`Tyre.java:44`) and does not exist on `Part`. **This compiler resolves field
access against the declared type, and `instanceof` does not narrow it.** So the
code is simply invalid in this dialect — meaning the shipped `Catalog.java` has
never compiled.

### The fix

Assign to a correctly-typed local, which is the idiom the sources that *do*
compile already use (`Wing.java:300`):

```java
if(parent instanceof Wing)
{
    Wing parentWing = parent;     // narrowing by assignment
```

Applied to `Catalog.java`:

```java
if (tire && tire instanceof Tyre)
{
    Tyre tyre_typed = tire;
    if( tyre_typed.wheel_radius*2.0/25.4 <= 14)
```

Four references in the block. After that, the compile runs clean. Note there
are two copies of this file (`src/` and `sl/Scripts/game/src/`); both need it.

## 2. It does not stop at the first error

Worth knowing: the run that failed on `Catalog` still compiled
`Driveshaft`, `IgnitionModule` and `Radiator`. It skips the file it cannot
compile and carries on. So a broken file costs you that file, not the build.

## 3. All seven stub parts compile

This was the open question, and the answer is clean. They were never compiled;
they are not uncompilable.

```
part              before   after
Driveshaft           495   13291
IgnitionModule       504   13304
Radiator             491   13285
GrilleGuard          569   13358
IndicatorLights      577   13370
RollBar              561   13346
RollCage             488   13274
Bumper (reference) 13342   13342
```

And they carry the full interface, not just bulk:

```
RollBar  12 methods: <init>, buildTuningMenu, deg2rad, endTuningSession,
                     getparent, getparentSlotID, handleMessage, install,
                     isTuneable, load, repair, save
```

Identical to `Bumper`. All four bodypart stubs produce the same set.

## 4. A Wine-only trap, not a game bug

The four bodypart stubs did not compile at first. Cause: their sources live in
`parts/scripts/bodypart/Src/` with a capital S, while `enginepart/src/` is
lowercase. The compiler looks for lowercase, and on a case-sensitive Linux
filesystem the capitalised directory is invisible. On Windows these are the
same directory, so **this does not affect you** — it only affected the test.
Renaming `Src` to `src` made all four compile.

Same applies to `parts/scripts/rgearpart/reciprocatingrgearpart/brake/SRC/`.

## 5. The real hazard: it creates duplicate classes

The corpus went from **1,692 to 1,697 classes**. Five new ones, at the game
root:

```
./Catalog.class          145761   also at sl/Scripts/game/Catalog.class
./GameLogic.class         45230   also at sl/Scripts/game/GameLogic.class
./OptionsDialog.class     93914   also at sl/Scripts/game/OptionsDialog.class
```

The compiler writes its output to the **parent of the source directory**
(`src/Catalog.java` -> `./Catalog.class`). This install carries the same three
sources twice — in `src/` and in `sl/Scripts/game/src/` — so each compiles to
its own parent and you end up with two byte-identical copies of each class,
both declaring `java.game`.

The compiler says so itself:

```
!Package conflict: multiple packages placed at the same location
    (java.game.parts.bodypart at .\parts\scripts\bodypart\src\Chassis.java)
```

These are warnings, not failures — the classes still get written. But the
result is a corpus with duplicate class definitions, and which one the loader
takes depends on walk order.

**This corrects an earlier note of mine.** I had checked the duplicated `src/`
trees, found them byte-identical, and recorded "no authoritative-source
question for a rebuild." That was the wrong question. The files being identical
is exactly why nobody notices — until the button turns one duplicated source
into two competing classes.

Before pressing it on an install you care about, decide which of the two `src`
trees is authoritative and remove the other.

## 6. How to run it headless

`tools/boot_slrr.sh` and `tools/play_slrr.sh` do this. The settings that matter:

```
WINEARCH=win32
WINEPREFIX=...                      a dedicated 32-bit prefix
LIBGL_ALWAYS_SOFTWARE=1
GALLIUM_DRIVER=llvmpipe
Xvfb :N -screen 0 1024x768x24       1280x1024 fails device creation
```

At 1280x1024 the game reports `Create hw 3d device FAILED`; at 1024x768 it
boots to the main menu in about 75 seconds and runs at ~150% CPU, 480 MB RSS.

Input: the menus track the mouse but ignore a plain `xdotool click`. They need
a held press — `mousedown`, ~0.3 s, `mouseup`. Hover highlighting is the tell
that position tracking works while the click is not registering.

The options screen puts `DEBUG COMPILE ALL JAVAs` at the bottom left, around
(150, 556) at 1024x768.
