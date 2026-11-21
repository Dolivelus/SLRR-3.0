# SLRR engine config block map (Slrr_GI.exe, build 606)

The `.data` section is writable, and `RawEdit.getF/setF/getI/setI` reach it from
script, so everything listed here is runtime-tunable without patching the binary.

Names come from MethanolFuel's `RawEdit.java`, which documents 69 addresses.
Unnamed slots are adjacent values it does not cover - live engine config that is
reachable but unmapped.

Notable: `0x0060E010` holds the physics nominal step, `0.020` - the 50 Hz design
figure. It sits four slots before the documented wheel factors, in writable memory.

## Physics core (contains the 0.020 nominal step)

Range `0x0060E010` - `0x0060E044`

| address | float | int | RawEdit name |
| --- | --- | --- | --- |
| `0x0060E010` | 0.02 | - |  |
| `0x0060E014` | 1 | - |  |
| `0x0060E018` | 1 | - |  |
| `0x0060E01C` | 1 | - |  |
| `0x0060E020` | 11 | - | WheelGroundFeedbackFactor |
| `0x0060E024` | 2.3 | - | WheelBreakeFactor |
| `0x0060E028` | 5 | - | cfg_engine_inertia_factor |
| `0x0060E02C` | 1 | - |  |
| `0x0060E030` | 1 | - |  |
| `0x0060E034` | 0.3 | - |  |
| `0x0060E038` | 0.5 | - |  |
| `0x0060E03C` | 0.1 | - |  |
| `0x0060E040` | 0.1 | - |  |

## Wheel and suspension multipliers

Range `0x00617FC0` - `0x00618040`

| address | float | int | RawEdit name |
| --- | --- | --- | --- |
| `0x00617FC0` | - | 1048576 |  |
| `0x00617FC4` | 1 | - | WheelFriction_XMult |
| `0x00617FC8` | 1 | - | WheelSilictionMult |
| `0x00617FCC` | - | - |  |
| `0x00617FD0` | - | - |  |
| `0x00617FD4` | - | - |  |
| `0x00617FD8` | - | - |  |
| `0x00617FDC` | - | - |  |
| `0x00617FE0` | - | - |  |
| `0x00617FE4` | - | - |  |
| `0x00617FE8` | - | - |  |
| `0x00617FEC` | 12689.6 | - |  |
| `0x00617FF0` | 693348 | - |  |
| `0x00617FF4` | - | - |  |
| `0x00617FF8` | - | - |  |
| `0x00617FFC` | - | 7500880 |  |
| `0x00618000` | 0.7 | - | WheelStiffnessMult |
| `0x00618004` | 1 | - | WheelRollResMult |
| `0x00618008` | 1 | - | WheelBearingMult |
| `0x0061800C` | 0.8 | - | WheelMaxLoadMult |
| `0x00618010` | 1 | - | WheelLoadSmoothMult |
| `0x00618014` | 1 | - | NativeSpring_Var1 |
| `0x00618018` | 1 | - | NativeSpring_Var2 |
| `0x0061801C` | 1 | - | NativeSpring_Var3 |
| `0x00618020` | 1 | - | NativeSpring_Var4 |
| `0x00618024` | 1 | - | NativeSpring_Var5 |
| `0x00618028` | 3.86 | - | NativeSpring_Var6 |
| `0x0061802C` | 1 | - | NativeSpring_Var8 |
| `0x00618030` | 1 | - |  |
| `0x00618034` | 0.5 | - | CruiseBreakWhenOverLimit |
| `0x00618038` | 0 | 0 | DisableCruiseSteerOverWrite |
| `0x0061803C` | - | - |  |

## Damage, wear and AI

Range `0x006185B0` - `0x00618620`

| address | float | int | RawEdit name |
| --- | --- | --- | --- |
| `0x006185B0` | - | - |  |
| `0x006185B4` | - | - |  |
| `0x006185B8` | - | 10536 |  |
| `0x006185BC` | - | 4 | SoftwareFrustrumCullReturnOverwrite |
| `0x006185C0` | -0.8 | - | CarDeformationOnCollisionMultMinus |
| `0x006185C4` | 0.8 | - | CarDeformationOnCollisionMult |
| `0x006185C8` | 0.3 | - | CarPartDetachmentMult |
| `0x006185CC` | 0.4 | - | CarChassisDeformationOnCollisionMult |
| `0x006185D0` | - | 1 | DisableFlop |
| `0x006185D4` | 5 | - | WearMultEngine |
| `0x006185D8` | -10 | - |  |
| `0x006185DC` | -0.13 | - | TrafficFlatBonus |
| `0x006185E0` | 0.6 | - | WearMultTyre |
| `0x006185E4` | 0 | 0 |  |
| `0x006185E8` | - | 172 | AISlideIgnoreMod |
| `0x006185EC` | 1 | - | AIOverSteering |
| `0x006185F0` | 1 | - | AIOverBreaking |
| `0x006185F4` | 1.1 | - | AIOverThrotlling |
| `0x006185F8` | 0.7 | - |  |
| `0x006185FC` | -0.35 | - |  |
| `0x00618600` | 1.00105e+06 | - |  |
| `0x00618604` | - | - |  |
| `0x00618608` | - | - |  |
| `0x0061860C` | - | 24948 |  |
| `0x00618610` | 0.5 | - | ClutchOnInAutoShiftDeadTime |
| `0x00618614` | 0.15 | - | ThrottleOnInAutoShiftDeadTime |
| `0x00618618` | 15641.4 | - |  |
| `0x0061861C` | - | - |  |

## Gravity and collision

Range `0x006186E0` - `0x00618714`

| address | float | int | RawEdit name |
| --- | --- | --- | --- |
| `0x006186E0` | 0 | 0 |  |
| `0x006186E4` | -9.8067 | - | Gravity |
| `0x006186E8` | 0.05 | - |  |
| `0x006186EC` | 0.8 | - | CollisionForceMultMapObjects_1 |
| `0x006186F0` | 0.8 | - | CollisionForceMultMapObjects_2 |
| `0x006186F4` | 1.2 | - | CollisionForceMultVehicle_1 |
| `0x006186F8` | 1.2 | - | CollisionForceMultVehicle_2 |
| `0x006186FC` | 1 | - | FrictionOnCollision_1 |
| `0x00618700` | 1 | - | FrictionOnCollision_2 |
| `0x00618704` | 0.166667 | - |  |
| `0x00618708` | 0.5 | - |  |
| `0x0061870C` | 0 | 0 |  |
| `0x00618710` | 0.8 | - | WheelFrictionMult |

## Memory pools

Range `0x00618D4C` - `0x00618D70`

**These are INTEGERS IN BYTES, not floats.** An earlier version of this table
read them as floats and listed `0.25`, because this whole block was decoded as
float. The bit pattern `0x3E800000` happens to be *both* `0.25f` and
`1048576000`, so the float reading looked plausible. Every access site settles
it: `mov eax, ds:0x618D54`, `cmp eax, DWORD PTR ds:0x618D54`, `jae` - integer
loads and an unsigned compare, no `fld` anywhere.

| address | value | as MiB | RawEdit name |
| --- | --- | --- | --- |
| `0x00618D4C` | 1048576000 | **1000** | cfg_mem_vertex_max |
| `0x00618D50` | 0 | 0 | cfg_mem_vertex_min |
| `0x00618D54` | 1048576000 | **1000** | cfg_mem_texture_max |
| `0x00618D58` | 0 | 0 | cfg_mem_texture_min |
| `0x00618D5C` | 1000 | — (a count) | cfg_mem_instance_max |
| `0x00618D60` | 0 | 0 | cfg_mem_instance_min |
| `0x00618D64` | 1048576000 | **1000** | cfg_mem_sound_max |
| `0x00618D68` | 0 | 0 | cfg_mem_sound_min |
| `0x00618D6C` | 20 | — | resource_loadrate |

Three caches, each permitted 1000 MiB, in a 32-bit process. See
`slrr-memory-caps.md`.

## Coverage

95 slots in these regions, 51 named by RawEdit, **44 unnamed**.

## Type verification

`tools/cfgtype.py` checks each address in this table against **how the engine
accesses it**, rather than against whether a float reading looks plausible.
That distinction matters: the `cfg_mem_*_max` entries held `0x3E800000`, which
is both `0.25f` and `1048576000`, and this table originally had them as `0.25`
because the whole block was decoded as float.

Current result, after the memory-pool correction:

```
map disagrees with engine :  0
confirmed float           : 33
confirmed int             :  8
no strong evidence        : 10
```

So the rest of this table is independently confirmed.

Two caveats on the method:

- **An integer `mov` or `push` is not evidence of an integer.** Copying four
  bytes says nothing about what they mean, and integer movs are the normal way
  to pass a float by value. Counting them first made gravity and the friction
  multipliers look like integers.
- **The address must appear as a memory operand**, not a bare immediate.
  `cmp eax,0x60e028` is pointer arithmetic that merely mentions the address;
  `cmp eax,DWORD PTR ds:0x618d54` is a use of the contents. Before that
  distinction, `cfg_engine_inertia_factor`, `NativeSpring_Var6` and `Gravity`
  were all wrongly flagged.

The ten "no strong evidence" entries are listed in `cfgtype.txt` as `copy-only`
or `no-code-ref`. That verdict means the tool found nothing, **not** that the
value is a float. `cfg_mem_texture_max` lands there despite being a confirmed
integer, because the tool disassembles a fixed window that need not start on an
instruction boundary.
