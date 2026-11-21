# Audio: what is there, and the three things wrong with it

Roadmap item 3 is higher-quality audio. Here is the surface it has to work
against, and three defects found in it — one of which is a visible UI bug.

## The native surface

Twenty-one natives across five classes:

```
java.sound.Sound          setMode/getMode, setVolume/getVolume,
                          changeMusicSet, nextTrack/prevTrack,
                          has3DHardware, hasMixHardware, enableDebugDump
java.util.resource.SfxRef nplay(Vector3, F,F,F, I,I), stop(I)
java.game.parts.SfxTable  addItem(ResourceRef, F,F,F,F,F), AddItemPtr,
                          getItems, clear
java.game.parts.Part      setSfxLoopParams(F,F)
Chassis                   getSfxTable(I), setHornSFX(ResourceRef,F,I),
                          setNitroSFX(ResourceRef,F), setSfxExhaustMinVol(F)
```

`has3DHardware` and `hasMixHardware` place this squarely in the DirectSound
era: hardware mixing and hardware 3D voices stopped existing as a concept in
Vista. Both will answer "no" on anything current, so whatever they gate is
already running the software path.

A sound table row is a `ResourceRef` plus **five floats**, and
`Part.setSfxLoopParams` takes two. That is the whole per-sound parameter
budget: there is no room in this interface for per-sample EQ, multi-layer
crossfade curves, or load-dependent blending. Raising audio quality past
"better samples" means new natives, not better data.

## 1. Per-engine sounds are dead data

`parts/scripts/enginepart/Block.java` — the engine block part — declares:

```java
public int   SFX_trans_fwd;
public int   SFX_trans_rev;
public int   SFX_ignition;
public float rpm_trans_fwd;
public float rpm_trans_rev;
public float sfx_starter_rpm;
```

So every engine block carries its own sound configuration. `Chassis` has the
matching setters (`SetSFX_trans_fwd`, `Setrpm_trans_fwd`, …). And the one line
that copies one to the other is commented out:

```java
if (engine) {
    engine.updatevariables();
//  SFX_trans_fwd = engine.SFX_trans_fwd;
//  SFX_trans_rev = engine.SFX_trans_rev;
//  SFX_ignition  = engine.SFX_ignition;
//  rpm_trans_fwd = engine.rpm_trans_fwd;
//  rpm_trans_rev = engine.rpm_trans_rev;
//  sfx_starter_rpm = engine.sfx_starter_rpm;
```

Every engine block's sound fields are therefore inert. Swapping a block cannot
change how the car sounds.

## 2. The engine's own up/down/idle slots are commented out

In `Chassis`:

```java
//  int SFX_engine_up   = sound:0x00000003r;
//  int SFX_engine_down = sound:0x00000002r;
//  int SFX_engine_idle = sound:0x00000001r;
```

Three slots — rising, falling, idle — which is the minimum for a crossfaded
engine note. Disabled. What replaced them is a single global index:

```java
int fallBackEngineSound = 0;
int SoundOverWriteCount = 51;   //last case +1
```

So instead of each engine supplying its own three-way sample set, the player
picks one of 51 prebaked sounds for the whole car. That is the quality ceiling,
and it is a design regression rather than a missing feature: the better
pipeline is the one that was switched off.

## 3. The engine-sound selector has no label

This one is a live, visible bug.

`FallbackEngineSoundIndexToName(int ind)` has an **empty body**, in the source
*and* in the compiled class. Verified by executing it:

```
Chassis.FallbackEngineSoundIndexToName(I)Ljava.lang.String; -> 0
nodes executed: 0 in this call
```

Zero nodes, null return. The `//last case +1` comment next to
`SoundOverWriteCount = 51` says there used to be a 51-case switch; it is gone
from both.

Its return value is used as UI text, in two places:

```java
b = m.addItem( FallbackEngineSoundIndexToName(fallBackEngineSound), 14 );
...
else if( m.cmd == 14 ) {
    fallBackEngineSound = (fallBackEngineSound + 1) % SoundOverWriteCount;
    (m.gadget).changeLabelText( FallbackEngineSoundIndexToName(fallBackEngineSound) );
}
```

So the tuning menu has a button that cycles through 51 engine sounds and
**displays nothing** for any of them. The line immediately below it gets its
label from `ForceWheelDistribution`, which does return strings — so a blank
button sits directly above a working one.

The selector functions; only its label is missing. Writing 51 names is the
entire fix, and the index order is whatever the engine's sound-overwrite table
uses, which needs reading off a build where the switch still exists or
determining by ear.

## What to do, in order

1. **Write `FallbackEngineSoundIndexToName`.** Smallest possible change, fixes
   a visible bug, and makes the existing 51 sounds usable.
2. **Re-enable the per-engine copy.** Six commented lines. This makes engine
   blocks sound different from each other, which is the thing players notice
   most, and the data fields already exist on `Block`.
3. **Re-enable up/down/idle**, and expect to supply samples. This is where real
   quality lives, and it is also where the five-float row budget starts to
   bind.
4. **New natives for anything beyond that.** The current interface cannot
   express more than a handful of parameters per sound, so layered engine audio
   of the kind modern sims use needs the boundary widened, not the data
   improved.

## A measurement note

The claim in section 3 rests on a node count, and the host's counter was
initially wrong in a way that mattered here: it reported cumulative nodes since
startup, so this empty method appeared to execute **1160** of them and looked
like it had a full switch body. Then the per-call fix was itself wrong — the
baseline was read after the call, making every delta zero, which happened to
look right on this method. Both are fixed, and the counter now reads 0 for
this method, 2 for a one-line accessor and 523 for `setVars`' 54-case switch,
so it discriminates.
