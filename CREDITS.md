# Credits

**SLRR 3.0** is by Sokuros.

## The game and its mods

- **Street Legal Racing: Redline**: Invictus Games, published by Activision
  Value. SLRR 3.0 contains none of its files; it runs the player's own copy.
- **Miran Wichur Mod (MWM) 2.2.1**: Miran Wichur and the SLRR community. The
  scripts in `game/` are MWM's, changed (see `game/README.md`).

## Reverse engineering and sources we learned from

- **Elias ("malongo", EliasFD3S)**:
  - [OpenSLRR](https://github.com/EliasFD3S/openslrr): the reference for drawing
    the city fast, the native-function audit, the recovered Pacejka values and
    the dyno model, and the idea of moving far cars less often. By Elias, Ihor
    Volokhovych and antomys, who allow SLRR 3.0 to use their work.
    The idea of one settings file for the chase camera is Elias's.
  - [slrr-reverse](https://github.com/EliasFD3S/slrr-reverse): engine reverse
    engineering.
  - The IDA database of the engine: its function names are the names in the
    translated code.
- **ImageCode** (formerly RAXAT): the game's Java sources,
  [imagecode-git/slrr-javas](https://github.com/imagecode-git/slrr-javas), and
  changes in the Steam 2.3.1 scripts (with EvilMcSheep).
- **open-SL**: the game's own Java sources (MWM 2.2.1 and vanilla 2.2.1);
  the street racer change starts from its `Valocity.java`.
- **[nedobylskiy/SLRR_rev](https://github.com/nedobylskiy/SLRR_rev)**: another
  reimplementation, audited against.
- **DriftMonkey** (SLRR Unbound): findings on the engine's memory and garbage
  collector.
- **SlrrExhaustive Bits**: its engine fixes and notes.
- **Paint Booth Enhancement** (Steam Workshop 1275915127) and the Steam
  2.3.1 paint scripts by ImageCode and EvilMcSheep: the reference for the
  paint mode.

## Code and data included

- [zlib](https://zlib.net) by Jean-loup Gailly and Mark Adler (zlib license).
- [stb_vorbis](https://github.com/nothings/stb) by Sean Barrett (public domain / MIT).
- [minimp3](https://github.com/lieff/minimp3) by lieff (CC0).
- Tyre data in `tyres/racer/` taken from freely distributed car packages of
  [Racer](https://www.racer.nl).

## Tools

[Ghidra](https://ghidra-sre.org) (decompilation), IDA (Elias's database),
MinGW-w64, the Android NDK.
