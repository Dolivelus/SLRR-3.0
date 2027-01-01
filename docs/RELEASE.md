# SLRR 3.0 — alpha 0.23

<p align="center"><img src="https://raw.githubusercontent.com/Dolivelus/SLRR-3.0/main/assets/icon/slrr3-512.png" alt="SLRR 3.0" width="256"></p>

## What it is

SLRR 3.0 runs **your own copy** of *Street Legal Racing: Redline* on a new
64-bit platform. The game is the original: `Slrr_GI.exe` (build 606, as in
Miran Wichur Mod 2.2.1) is translated instruction by instruction into C++ and
compiled as a 64-bit program, so its physics, AI, traffic, scripts and renderer
behave as they always did. What is new is everything underneath:

| the 2003 game expects | SLRR 3.0 gives it |
|---|---|
| Direct3D 9 | OpenGL 3.3 (Windows, Linux) / OpenGL ES 3 (Android), on a render thread of its own |
| DirectSound | the host's mixer: 64 voices, interpolated, WAV/OGG/MP3 |
| DirectInput | keyboard, mouse, pads and wheels (force feedback) |
| Windows XP files, threads, timers | the host's own, on Windows 10/11, Linux and Android |

No game files are included. You need an SLRR install.

## How to install

### Windows

1. Back up your game folder.
2. Copy `slrr_vm.exe` and `steering.cfg` into the game folder (the one with
   `Slrr_GI.exe` and `sl\`).
3. Optional, **only for Miran Wichur Mod 2.2.1 (build 606)**: copy the `sl\`
   folder from `mwm-2.2.1` over the game folder. Back up the four `.class`
   files it replaces first (`GameLogic`, `OptionsDialog`, `Valocity`,
   `Painter` in `sl\Scripts\game`). Do not copy them onto another mod.
4. Double-click `slrr_vm.exe`. No .bat, no console window. The log is
   `slrr3.log` beside it.

To go back: delete `slrr_vm.exe` (and restore the `.class` files if you
copied them). `Slrr_GI.exe` is never changed.

### Android (8.0 or newer, arm64)

1. Install `SLRR3-alpha-0.23-android.apk` (it is signed; Play Protect may
   still ask, since it does not come from the store).
2. Copy your game folder to the phone, open **SLRR**, and point it at the
   folder (or use *App folder* after copying it to
   `Android/data/org.slrr.vm/files/slrr`).
3. **Full game**. The screen is the mouse: one finger moves and clicks, two
   fingers right-click, pinch zooms, three fingers switch to the driving zones,
   four show the keyboard. A Bluetooth pad works at the same time.

## How to use what is new

| | |
|---|---|
| Full screen / window | the game's own video options; **Alt+Enter** switches |
| Quit | **Alt+F4** or Exit game; both give the display and the wheel back |
| Wheel | `steering.cfg` (force feedback strength, direction, steering ratio); bind it in the game's controls menu |
| Chase camera (after 0.23) | hold the right mouse button to look around the car, the wheel for the distance, right stick on a pad; every number is in `camera.cfg` |
| Racers (after 0.23) | they see other cars, brake, go around them, and differ in skill and nerve; `SLRR_RACER=engine` for the original driver |
| Music | put songs in the game folder's `Music\Main_Menu`, `Music\Garage_Shop`, `Music\Roam_Ride` and `Music\Race_Chase` (sub-folders too) as **.wav, .ogg or .mp3** |
| Mod sounds | a sound a mod names as `.wav` can be WAV in any format (8/16/24/32-bit, float), OGG or MP3, or an `.ogg`/`.mp3` of the same name next to it |
| Paint | 1024x1024 per part (was 256): older paint jobs are scaled up once, then saved at 1024 |

Settings for the curious, as environment variables:

| variable | default | what |
|---|---|---|
| `SLRR_PAINT_RES` | 2048 (Android 1024) | paint texture size: 512, 1024, 2048, 4096 (slow), or 0 for the original (0.23: 1024) |
| `SLRR_SOUND_VOICES` | 64 | sounds at once (the original had 4 on any card since Windows Vista) |
| `SLRR_CITY` | 1 | Valo City's trees, signs and benches drawn by the host (faster) |

Converted files (paint, sound, textures) are kept in `%TEMP%\slrr3-textures`
(on Android, the app's own folder). Deleting that folder is always safe.

## Why it is built this way

- **Why translate the original instead of rewriting the game?** A rewrite
  plays differently: every mod, every car and every career depends on what the
  2003 engine actually does, bugs included. A translation keeps all of it and
  lets the platform underneath be replaced piece by piece. Engine functions
  are being rewritten as plain C++ one at a time, each checked against the
  translation.
- **Why 64-bit?** Headroom for big modded installs, no Windows DLLs inside the
  engine's 4 GB, and a game that still runs in 10 or 20 years. (The engine's
  own data is still 32-bit; moving it out is the long road ahead.)
- **Why OpenGL?** It runs on the same code on Windows, Linux and Android.
  Direct3D 9 calls are translated on the fly. A Vulkan option (DXVK) is planned
  for Windows later.
- **Why fix data at load time instead of editing the install?** Your files
  stay untouched. The bone files with the wrong line ends, the paint icon with
  the `.pyx` typo, the missing `.png` textures, 256x256 paint, sound formats:
  each is served corrected from a cached copy, and the original is what is on
  disk.

## What changed in 0.23

- Paint: 1024x1024; repainting works with every colour; decals stay where they
  were put; the whole-part fill covers the last row and column (no line of the
  old colour); the paint buttons go away after *Copy part paint*; the *paint
  whole parts* button has its icon.
- Sound: 64 voices instead of 4, interpolated mixing, music plays (it never did
  on this platform), WAV in any format, OGG and MP3.
- Loading: Valo City in about 5 s instead of 17.
- Garage, catalog and car dealer: a bought car shows up, the dealer no longer
  crashes, the career is saved when leaving the garage, the options at every
  scene change.
- Exit gives the display and the wheel back; Alt+F4 works; no console window.
- Shocks, springs, the driver and the walkers move again (bone names were cut
  short); GPS icons; touch lands where the finger is on phones with a camera
  cut-out.

The full record, with causes and how each was found, is
[progress.md](progress.md).

## Known issues

- This is an alpha. Please report problems with `slrr3.log` attached.
- A part never painted before starts at its original texture size until the
  career is saved and loaded again.
- Frame rate in the city drops near dense trees on slower machines.
- The engine's own memory is still limited to 4 GB.

## Credits

See [CREDITS.md](../CREDITS.md).
