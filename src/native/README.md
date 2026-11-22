# Native rewrites of engine functions

Each file here rewrites engine functions (translated in `src/gen`) as plain
C++. `tools/natives.txt` lists them as `address=name`; `tools/lift_engine.sh`
passes the list to `lift.py --native`, so every call goes to `h_<name>` while
the translation `f_<address>` is still built for checking.

In a build configured with `-DSLRR_VERIFY_BUILD=ON` (it records every
store, which costs a test on each, so normal builds leave it out), run with
`SLRR_VERIFY=1` (or `SLRR_VERIFY=name,name`) and every call of a
rewrite also runs the translation from the same state and compares memory
and registers (`src/x86verify.h`). A rewrite is done when a full career and
city session reports no differences.

For now the rewrites work on the engine's 32-bit structures through the
machine (`m.r32`, `m.rf`, ...). When every function touching a structure is
native, that structure moves out of the 4 GB and its pointers become real.

Conventions, matching the translation exactly:
- arithmetic in `double` where the original used the x87 (53-bit precision
  control word), rounded to `float` where the original stored a float;
  terms added in the original's order (the build has `-ffp-contract=off`);
- entered as a call: `[esp]` is the return address; `ret n` is `m.esp += 4 + n`.
