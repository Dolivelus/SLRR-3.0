# Sweeping the other 92% of the corpus — a negative result

The switched-off findings (suspension geometry, the Catalog memory fix, the
engine sound slots) all came from reading comments. Comments exist only in the
133 classes that ship a `.java`, which is **7.9% of 1,697**. That left an
obvious question: is there another `UpdateCamber` hiding in the 92% with no
source?

Short answer: **not of that shape.** Worth knowing, because it bounds the
problem rather than leaving it open.

## Method

Comments do not survive compilation, but an unreferenced method does — and
that is the bytecode shape of the same defect. `UpdateCamber` is precisely a
method whose only callers were removed.

`tools/reachable.py` collects every `(class, name)` named by a CONS `ref`
anywhere in the corpus, and every method any class defines, then subtracts.

```
scanned 1697 classes, 2418 methods defined, 18904 (class,name) refs
```

Three exclusions, each of which the first version got wrong:

- **Engine entry points.** Called from native code, so no script CONS entry
  ever names them. 214 names from `entrypoints.json`.
- **Inheritance, in BOTH directions.** A ref to `Base.foo` dispatches to
  `Derived.foo`; a ref to `Derived.foo` means `Base.foo` is what is being
  inherited. Checking only ancestors reported `Gadget.changeLabelText` as dead
  — a method demonstrably called from `Chassis.java`. Fixing this took the
  count from 161 to 92.
- **Unused natives.** A native nothing calls is an unused API, not switched-off
  logic. Only methods with bodies qualify.

A fourth category emerged from the data rather than from a name list: a method
name implemented by **three or more unrelated classes** and referenced by none
is almost certainly an engine callback that `entrypoints.json` does not list.
Seven such names, and they look the part:

```
finalize        17 classes      osdCommand   12 classes
fillDynoData    13 classes      Check         5 classes
calcStuffs       4 classes      check4warnings 3, fileCheck 3
```

## What is left: 35 methods across 18 classes

```
HeadlightController   13   debugopen, deg2rad, getCloseRads, getDegs,
                           getFullCloseRads, getFullOpenRads, getOpenMode,
                           getOpenRads, getRads, resetAnim, setDegs,
                           setOpenMode, setRads
GameLogic              2   autoSave, loadDefaults
InventoryItem_Part     2   flush, getName
Vehicle                2   calcPoliceFine, fileCheck_Skin
Block_Inline           2   getLeftCylinderHead, getRightCylinderHead
ReciprocatingRGearPart 2   getInertia, kgToInertia
...and 12 classes with one each
```

**The largest cluster confirms something already known by another route.**
`HeadlightController` is RedCarDriver's Headlight Adjustment mod, whose
`.class` files did not exist at all until the compile button built them — so
its entire API being unreferenced is exactly right. Finding it here, from
bytecode alone, is a reasonable check that the method works.

The rest are small utilities — `getInertia`, `kgToInertia`,
`getCylinderHead`, `rad2deg` — which read as leftovers rather than features.
Nothing with the shape of a disabled subsystem.

## What this does NOT rule out

The sweep finds methods whose **callers were removed**. It does not find:

- **A feature disabled by a parameter.** The tyre breakaway bug is exactly
  this: every method involved is called every frame, and the feature is off
  because one coefficient is 0.6. No reachability analysis finds that.
- **A branch never taken at runtime.** Reachable in the call graph, dead in
  practice.
- **Anything in the 11 classes that are not part of the walk** — `.class` files
  outside the scanned tree, or inside `.rpk` packs rather than loose.

So the right reading is: *no more `UpdateCamber`s*, not *no more switched-off
features*. The parameter-shaped ones need the physics read, which is how the
breakaway and cap findings turned up, and there is no cheap sweep for those.
