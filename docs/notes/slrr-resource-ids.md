# Resource ids: the format, and why packs are relocatable

You flagged resource ids as questionable while describing the rpk/resconvert
side. `File.readResID` answers it, because it is the function that has to
interpret one.

## The format

A resource id is a packed 32-bit word:

```
   31           16 15            0
  +---------------+---------------+
  |     pack      |     entry     |
  +---------------+---------------+
```

Two values of the pack half are special: `0x0000` and `0xFFFF` both mean "not
a cross-pack reference".

## readResID does not return what is stored

`readResID` at `0x00485EA0` reads a `u32` and then **remaps** it through one of
two fixup tables carried on the File object, chosen by the high half:

| high half | table | keyed by | result |
| --- | --- | --- | --- |
| not `0x0000`, not `0xFFFF` | `file+0x14` | the **pack** half | `(mapped_pack << 16) \| entry` — entry passes through untouched |
| `0x0000` or `0xFFFF` | `file+0x34` | the **low 16 bits** | the node's whole stored id |
| no match in either | — | — | logs `ERROR! Unsaved resource!`, returns `0` |

Both tables are singly-linked lists with the same node shape:

```
+0x04   next
+0x0C   key
+0x10   mapped pack      (used by the cross-pack table)
+0x1C   mapped id        (used by the local table)
```

The decisive detail is the error string. `ERROR! Unsaved resource!` means
these tables are built at **save time**: a miss is a resource that was
referenced but never written into the file. They are not a lookup index into
the pack, they are a fixup map for one file's references.

## Why this matters for mods

The cross-pack path rewrites the pack half and leaves the entry half alone.
That is exactly what makes a `.rpk` **relocatable**: it can load at a
different pack index than it was authored at, and every reference into it
still resolves, because only the pack number is rewritten on the way in.

So the id in a file on disk is not an absolute address. It is a reference
that is meaningful only together with that file's fixup table. Two
consequences:

- **Reading ids without the table gives you authoring-time pack numbers**, not
  the numbers the game will use. If resconvert reports ids that don't line up
  with what the game loads, this is why.
- **Cross-version mod support has a real mechanism to build on.** A mod that
  ships its own pack does not need to claim a fixed index, because the pack
  half is remapped per file. Making mods relocatable across builds is a matter
  of writing the fixup table correctly, not of coordinating pack numbers
  between mods.

## What this does not settle

Whether an entry index is pack entry order is still open — that needs a real
`frontend.rpk` to check against. The fixup tables tell you how a reference is
rewritten, not how the entry half is assigned in the first place.

## In the host

`readResID` is implemented with the above logic. With no fixup tables loaded
it passes ids through unchanged rather than reporting every read as unsaved,
since pass-through is what a freshly authored file means and erroring would
make every read look broken.
