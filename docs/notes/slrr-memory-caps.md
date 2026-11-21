# The 20–60 minute death: the caches are configured for a 64-bit process

Three resource caches are each allowed to grow to **1000 MiB**, in a 32-bit
process with roughly 2 GB of usable address space. The eviction check is
`current >= max`, so at 1000 MiB it is unreachable: the process runs out of
address space long before any cache decides it is full.

This is reachable from script with no rebuild, and MethanolFuel's author
already wrote a fix for it and left it commented out.

## The values

```
| address    | value      | as MiB      | name                 |
| 0x00618D4C | 1048576000 | 1000        | cfg_mem_vertex_max   |
| 0x00618D50 | 0          | 0           | cfg_mem_vertex_min   |
| 0x00618D54 | 1048576000 | 1000        | cfg_mem_texture_max  |
| 0x00618D58 | 0          | 0           | cfg_mem_texture_min  |
| 0x00618D5C | 1000       | (a count)   | cfg_mem_instance_max |
| 0x00618D60 | 0          | 0           | cfg_mem_instance_min |
| 0x00618D64 | 1048576000 | 1000        | cfg_mem_sound_max    |
| 0x00618D68 | 0          | 0           | cfg_mem_sound_min    |
```

**A correction to my own earlier `config-block-map.md`:** it listed these as
float `0.25`. The bit pattern `0x3E800000` is *both* `0.25f` and `1048576000`,
and that file decoded the whole config block as float, so the wrong reading
looked reasonable. The access sites settle it — integer loads and an unsigned
compare, never `fld`:

```asm
mov eax, ds:0x65c234              ; texture_current
cmp eax, DWORD PTR ds:0x618d54    ; vs texture_max
jae 0x538029                      ; current >= max -> eviction path
```

```asm
mov ecx, DWORD PTR ds:0x65bd44    ; vertex_current
cmp ecx, DWORD PTR ds:0x618d4c    ; vs vertex_max
jae 0x53804e
```

So: unsigned byte counts, and the decision to evict is a single `>=`.

Note also that all three `min` values are **0**. There is no floor, which is
what makes capping `max` a working lever — the cache is allowed to be evicted
all the way down.

## Why it kills a 32-bit build

Vertex, texture and sound caches may hold 3000 MiB between them. The process
has about 2 GB of user address space (3 GB with `/LARGEADDRESSAWARE`), shared
with the script heap, the D3D device's own allocations and everything else. The
eviction branch never fires because `current` cannot reach 1000 MiB without the
allocator having already failed.

That is the mechanism behind dying after 20–60 minutes of play. It compounds
with DriftMonkey's `FinalizeDead` diagnosis — garbage identified but not freed
because the dead list is never empty under load — but it is a separate,
independent defect: one is a collector that does not release, this is a cache
that is never asked to.

**And it is a direct argument for your priority order.** These caps are sized
for a 64-bit address space. On x64 they are reasonable; on x86 they are three
times the available memory. The x64 port does not just make the problem less
likely, it makes the configuration correct.

## The fix that was already written

`Catalog.java`, which is the part-browsing screen and therefore where texture
and mesh churn is worst:

```java
public void enter( ... ) {
    ...
    // should fix crashes by pinning memory limits to 0
    //RawEdit.engine_help_ForceMinAllMemLimits();
    //old_mem_vertex_max  = RawEdit.GetIntFromRawAddress(RawEdit.Address_I_cfg_mem_vertex_max);
    //old_mem_texture_max = RawEdit.GetIntFromRawAddress(RawEdit.Address_I_cfg_mem_texture_max);
    //RawEdit.SetIntOnRawAddress(RawEdit.Address_I_cfg_mem_texture_max, 0);
    //RawEdit.SetIntOnRawAddress(RawEdit.Address_I_cfg_mem_vertex_max, 0);
}

public void exit( GameState next_state ) {
    ...
    // undoes the memory edits
    //RawEdit.engine_help_UnForceMinAllMemLimits();
    //RawEdit.SetIntOnRawAddress(RawEdit.Address_I_cfg_mem_texture_max, old_mem_texture_max);
    //RawEdit.SetIntOnRawAddress(RawEdit.Address_I_cfg_mem_vertex_max, old_mem_vertex_max);
}
```

The author's own comment names the problem. Setting `max` to 0 with `min` at 0
forces the cache to evict everything, then the original values are restored on
exit.

**Why it is probably disabled:** `engine_help_ForceMinAllMemLimits` and
`UnForceMinAllMemLimits` **do not exist in this build's native table.** Calling
a declared-but-unregistered native aborts, so the block could not have been
enabled as written. The two `SetIntOnRawAddress` lines work fine on their own —
those are real `.data` addresses — so the fix was likely abandoned because of
the missing helper rather than because it did not work.

The engine does have its own zeroing routine, at `0x00457DF5`:

```asm
xor eax,eax
mov ds:0x618d54,eax      ; texture_max = 0
mov ds:0x618d4c,eax      ; vertex_max  = 0
```

so the capability is there; only the script-facing native is absent.

## What to do

Three options, cheapest first.

**1. Lower the caps, globally.** One-line change wherever startup script runs:

```java
RawEdit.SetIntOnRawAddress( RawEdit.Address_I_cfg_mem_texture_max, 192*1024*1024 );
RawEdit.SetIntOnRawAddress( RawEdit.Address_I_cfg_mem_vertex_max,   96*1024*1024 );
RawEdit.SetIntOnRawAddress( RawEdit.Address_I_cfg_mem_sound_max,    64*1024*1024 );
```

352 MiB total instead of 3000. Eviction then actually happens. Expect more
streaming hitches and a lower steady-state memory figure — that is the trade,
and it is the right one for a 32-bit build that currently dies.

These are live values, so you can sweep them from script while playing to find
where hitching becomes noticeable.

**2. Re-enable the Catalog fix**, minus the missing native. Drop the two
`engine_help_*` lines and keep the four `SetIntOnRawAddress`/
`GetIntFromRawAddress` ones. That pins the caches to 0 only while the catalog
is open, which is narrower than option 1 and targets the worst churn.

**3. On x64, leave them alone.** 1000 MiB per cache is a sane number in a
64-bit address space. This is one of the defects the port fixes by definition
rather than by patching.

## What this does not claim

The code at `0x00538000` is reached through a jump table and is a resource
state machine; what it does past the `>=` comparison (which flag, which
eviction path) has not been traced. The comparison itself and its operands are
unambiguous, which is enough to establish that the limit is never reached. How
aggressively the engine evicts once it *is* reached is something to find by
lowering the caps and watching, not by reading further.
