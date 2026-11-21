# The script compiler and the garbage collector

Two engine subsystems the host lacked, both now in it:

- `System.compileAll`, the engine's built-in Java compiler (the options
  screen's "DEBUG COMPILE ALL JAVAs"): `src/compiler.cpp`, `src/compile_host.cpp`.
- The engine's garbage collector, behind `System.gc`,
  `Object.enableGC/disableGC` and `String.finalize`: `src/gc.cpp`.

Building them turned up an interpreter defect: **bare `return;` statements
did not return.** It is now fixed (below).

## The compiler

### How it was checked

The install ships 133 `.java` files next to the classes the engine compiled
from them. `slrr_vm <root> --compiletest` compiles every one of them and
compares the result with the shipped class **byte for byte**:

```
compiled 133 sources: 126 byte-identical, 7 differ, 0 failed
```

The 7 that differ are the known stub parts (GrilleGuard, IndicatorLights,
RollBar, RollCage, Driveshaft, IgnitionModule, Radiator): the shipped class
is a 569-byte stub, not the output of that source. Every class that really
came from its source comes out identical. That covers Catalog (145 KB),
GameLogic, OptionsDialog and Chassis.

`--compile <root>` over a copy of the install gives exactly what the engine's
button gave when it was pressed under Wine:
- the 7 stubs are replaced by full classes;
- HeadlightAdjust and HeadlightController are created;
- the duplicate Catalog, GameLogic and OptionsDialog classes appear at the
  root, from `src/`.

Nothing else changes, and the career runs on the result.

### What the original compiler does (all read off the pairs)

**Passes, from the order of the constant table**
1. Parse. Type descriptors are interned as they are met:
   - field types;
   - a method's parameter types, then its return type;
   - local types, after the local's initialiser (so `Thread t = new SetAgain()`
     interns SetAgain first);
   - `new` and `instanceof` types, but not cast types;
   - at the end, the class's interfaces.
2. Names. In member source order: a field's name, or a method's descriptor
   then its name.
3. Code generation, in table order: static methods, instance methods, static
   field initialisers, instance field initialisers. Trees are numbered in
   source order. Field and method references are interned as they are
   generated. A call's receiver is generated before the method is looked up,
   and the lookup interns the receiver's class whether or not it is used.
4. The literal pool, in tree order:
   - string literals;
   - resource ids: the pack path first, then the id;
   - names of calls resolved at run time (by-name invokes, super calls).

**Calls**
- They are resolved at compile time only when every argument's type is known
  and fits. Known types: locals, plain fields, literals, `this` and `null`.
  Unknown: operators, `new`, member chains like `a.b`, call results.
  Otherwise the call goes by name.
- What fits: an exact match, int to float, a number to String, `null` to any
  object, and an array or subclass to Object or a superclass.
- A call on a call result or a cast always goes by name.
- Shape of a call: `args, argc, call, member N, chain..., invoke`.
  - The receiver and the invoke carry the line of the method name; argc and
    `call` carry the line after the arguments.
  - The value is used: `op 27`. It is dropped: `assign 27`.

**Bodies**
- End of a body:
  - falling off the end of a method: `0x29`, releases, `0x2B`, releases;
  - a constructor: `0x2A`, releases, releases;
  - `return x;`: value, `0x28`, releases, `0x2B`;
  - a bare `return;`: `0x29`, releases, `0x2B`, with no `0x28`;
  - `break` and `continue` release what the loop body declared.
- A method with an empty body has an empty tree and nlocals 0. A native has
  an empty tree too.

**Lines**
- Each node carries the line the lexer was on when the node was emitted.
- An if's or a loop's jumps carry the line reached when the statement that
  holds it directly in a block finished. For example, `if (x) for (...) {}`
  gives the for's jumps the line the if reached while looking for `else`.

**Literals**
- Floats are not correctly rounded. The integer part accumulates in a uint32,
  so 50000000000.0 wraps. Each fraction digit adds `d * 10^-k` in single
  precision, dividing by 10 at every digit: 0.05 gives 3D4CCCCC and 1.28 gives
  3FA3D70B. This matches all 218 distinct literals in the pairs.
- A resource literal names its pack with the case it has on disk (`Maps.` in
  the source gives `maps\`). A pack that does not exist gives
  `system.rpk:0x0`.

**Flags**
- `private` is 4, `protected` is 2 (not the JVM's numbering), static 8,
  final 0x20, native 0x40.
- An unknown field on a typed receiver is reported
  (`!Unknown field name ...`, as the engine prints it) and still compiled, as
  a by-name invoke.

## The collector

Mark and sweep over objects, arrays and strings.

**Roots**
- Class statics.
- Every interpreter frame's locals, evaluation stack and arguments,
  registered while the frame runs (`GcFrame`).
- Every thread's C++ stack, scanned conservatively. Script threads are OS
  threads, so a running script's state is C++ stack. Registers are spilled
  with setjmp: on the collecting thread, and on a script thread before it
  parks.
- Objects that carry a native payload (scene nodes, resources, parts: the
  host holds those), and whatever their payloads hold (`refs()`).
- Host registries: scheduler tasks, hotkeys, game types, notifications,
  camera registries, hit boxes, bot brains, the world-tree root, and the
  default car.

**Finalizers**: an unreachable object whose class has a script `finalize()`
gets it called once and is freed on the next collection. The engine does the
same: 0x00408560 calls "finalize" before releasing the fields.
`java.lang.Object`'s finalize is empty and is skipped.

**When it runs**: at the top of the frame loop, once allocation since the
last collection reaches the size of what survived it, and never for fewer
than 20,000 new objects; and on `System.gc()`.

**Settings**
- `SLRR_GC=off` turns it off.
- `SLRR_GC=dry` verifies without freeing: dead objects are flagged; touching
  one, or finding one reachable again, is reported.
- `SLRR_GC_EVERY=n` collects every n frames.
- `SLRR_GC_TRACE` and `SLRR_GC_STATS` print what each collection did.

**Verified** by running the career with a real collection every 30 frames,
109 collections in all, under AddressSanitizer: no errors, the career reaches
the city, and the drive runs. The dry mode showed no missing root. In a city
drive, scripts make about 6 throwaway objects a frame (Vector3, Ypr). One
collection frees about 19,000 objects in 14 ms, and the heap holds at about
13,300 objects, 2,200 arrays and 220 strings, where before it only grew.
Strings had been the worst: 4,700 kept after a boot.

**Not collected**: objects with a native payload. A RenderRef a script drops
without destroying stays alive, as before.

## The `return;` defect

The compiler showed that a bare `return;` is `0x29`, the releases and `0x2B`,
with no `0x28`. The interpreter had treated `0x2B` as a structural no-op, so
**every early `return;` in a void method fell through into the code after
it**: 42 sites across 25 methods, among them City.alertPolice,
City.cleanupRace, Valocity.enter and the Track camera switches. `0x2B` now
ends the method. All regression modes pass, and quickrace's output is
unchanged.
