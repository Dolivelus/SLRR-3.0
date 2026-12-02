# SLRR on Android

The host builds for `arm64-v8a` as a single shared library loaded by a
**NativeActivity**. There is no Java beyond the manifest, no Gradle, and no
Android Studio project: `build-apk.sh` goes from source to a signed APK in
four commands.

Target for the work so far is a **Redmi C61 (Unisoc Tiger T612)** — 2×A75 +
6×A55, Mali-G57 MP1, OpenGL ES 3.2.

## The full game (touch screen as the mouse)

The launcher's first mode, **Full game**, runs the translated original game
(`--engine`), the same one the PC build runs. It needs `Slrr_GI.exe` in the
game folder. The screen is the mouse:

| Touch | Does |
|---|---|
| one finger | the pointer goes where it lands; the left button is held while the finger is down (tap = click, drag = drag) |
| a second finger | the right button |
| pinch | the mouse wheel (the garage camera's zoom) |
| three fingers at once | switch to the driving zones (steer left, throttle and brake right, as below) and back |
| four fingers at once | show or hide the on-screen keyboard (the profile name) |
| Back | Escape |

A Bluetooth pad or keyboard works at the same time: the d-pad is the arrows,
A is Enter, B is Escape, X is the handbrake, and the shoulders change gear.
The sound goes through AAudio, so the minimum is Android 8 (API 26). The app
can be sent to the background and brought back.

## Build

```
export ANDROID_NDK=/path/to/android-ndk-r27c
export ANDROID_SDK_BUILD_TOOLS=/path/to/build-tools/34.0.0
export ANDROID_JAR=/path/to/platforms/android-34/android.jar
export R8_JAR=/path/to/r8-8.9.35.jar     # build-tools 34's own dexer crashes on the launcher
./android/build-apk.sh
```

Out comes `build-android/slrr.apk`, about 22 MB (the translated engine is most
of it): the stripped library, the launcher and a manifest.

## Install and run

```
adb install -r build-android/slrr.apk
```

Then open **SLRR** and point it at your game folder. The game is **not** in
the APK — it is 686 MB and it is your copy.

Two places it can live:

- **Anywhere on the device.** Browse to it in the launcher. Android needs
  *All files access* for this, which the launcher offers a button for. That
  permission is not laziness: the host opens these files directly, tens of
  thousands of times during a load, and the document picker hands back a
  `content://` URI that C++ cannot `fopen`. The alternatives were copying
  686 MB into app storage or routing every read through JNI.
- **The app's own folder**, which needs no permission at all:
  `adb push "C:\Hry\SLRR" /sdcard/Android/data/org.slrr.vm/files/slrr`,
  then press *App folder* in the launcher.

The launcher checks the folder before it lets you start: a valid install has
`system.rpk` in it, and the picker ticks folders that qualify as you browse.

### What the launcher offers

**Free drive**, **quick race**, **attract demo**, and a **self test**. Render
size is a dropdown — the game draws at that size and the display scales it up,
so lower is a lot faster and barely softer.

The **self test** is the one to run first on a device nobody has tried. It
draws the same frame twice, once with the software rasteriser (the reference
renderer) and once on the phone's GPU, and prints how far apart they are:

```
gl: OpenGL ES 3.2 Mesa ... on Mali-G57
gl: textures 242 as compressed blocks, 1 as RGBA8
gl vs software: mean |d| 0.43/255, worst 132; 99.1% of pixels within 4
```

That answers in one run whether the driver takes the game's own compressed
textures, whether the shader behaves on this GPU, and whether the whole thing
loads at all. Both PNGs are written beside the log.

### The load, and the bug it exposed

The first run on the test bench took **886 seconds to reach placement 4,001 of
10,168** — about forty minutes projected, against six seconds on a desktop.
440x, far more than the CPU gap, and memory was flat at 396 MB, so it was not
pressure.

It was `resolveCaseInsensitive`. SLRR's data is full of Windows paths, and
resolving one on a case-sensitive filesystem means listing each directory and
matching without case. Done as it was — an `opendir` plus a full `readdir` per
path component, **per call**, with `cachedTexture` resolving before it checked
its own cache, so even a hit paid for it — one load performed **50,781
directory enumerations**.

On a desktop the kernel's dentry cache makes that nearly free, which is why it
survived the whole project unnoticed. On Android, external storage is served
by a userspace FUSE daemon and every one of those is a round trip to it.

Each directory is now enumerated once and each resolution remembered:
**50,781 scans become 106**. The desktop load dropped from 6.2 s to 1.2 s as a
side effect — even there, 84% of the object loop was path resolution.

The progress line reports the running scan count, so a regression here is
visible rather than silent.

### If the screen stays black

It is loading, and the loading screen says what it is doing — which pack,
which placement, elapsed time, resident memory. If that line stops changing,
the memory figure on it is the thing to look at: an out-of-memory kill shows
as the number climbing and the log ending mid-load.

### Output

Everything the host prints goes to logcat under the tag `slrr` **and** to
`last-run.log` in the app's folder, which the launcher shows on the way back.
A launch that fails explains itself on the phone, not only over adb.

```
adb logcat -s slrr      # the full stream while it runs
```

### Changing what it runs by hand

The launcher writes `launch.cfg` into the app's external files directory and
the native side reads it. It is plain text and can be edited or pushed
directly:

```
root=/storage/emulated/0/Games/SLRR
args=--play quickrace hw size 960 540
```

Anything the desktop command line accepts works in `args`. With no
`launch.cfg` at all it falls back to free drive at roughly 720x405.

## Why it renders smaller than the screen

`ANativeWindow_setBuffersGeometry` asks the compositor to scale, so the game
renders at its own resolution and the panel stretches it. On a 1600×720 phone
with a one-core Mali, filling the panel natively costs four times the
fragments for a difference nobody can see at arm's length. It is the cheapest
frame-rate control available and it costs nothing. Override it with
`size W H` in `args.txt`.

## Touch layout

Landscape, thumbs at the edges, nothing in the middle where the car is.

```
+-------------------------------------------------------+
| reset |                             | sh dn | shift up|
|-------+                             +-------+---------|
| LEFT  | RIGHT |                     | brake | throttle|
|       |       |      handbrake      |       |         |
+-------------------------------------------------------+
```

Every zone resolves to the **DirectInput scan code** a keyboard would have
sent, so the control set, the axis table and the bot see no difference
between a thumb and a key. An attached gamepad or keyboard works at the same
time, through the same path.

## Build notes

`build-apk.sh` needs `R8_JAR` pointing at a standalone `r8.jar` if your
build-tools are old: r34's R8 crashes with a `NullPointerException` when it
dexes **any anonymous inner class** — their `InnerClasses` entry has a null
simple name and it calls `.length()` on it — and a UI written in listeners is
mostly anonymous classes. Any recent build-tools, or
`com.android.tools:r8:8.9.35` from Google's Maven, is fine.

## What the port had to fix

Three things, all found before any device was involved:

1. **`src/sched.h` shadowed the C library's `<sched.h>`.** Any build with
   `src` on an include path — which is what the NDK does — fails deep inside
   `<mutex>` with no mention of the file responsible. Renamed `vmsched.h`.
2. **`-ffp-contract=off` is load-bearing on ARM.** Without it the compiler
   contracts `a*b+c` into an FMA, the rasteriser's edge functions round
   differently, and triangle acceptance drifts — 325,364 triangles instead of
   325,308 on the same frame. With the flag the counts match exactly. CMake
   sets it for every non-MSVC build, so the NDK inherits it.
3. **`-Wl,--no-undefined`.** A shared library is allowed to carry unresolved
   symbols, and on Android that turns a link-time mistake into "cannot locate
   symbol" at launch, on the device, with the app already on screen.

What was checked and found clean: **char signedness** (ARM's `char` is
unsigned, x86's is signed, and this code parses binary formats — every
harness and a full rendered frame are byte-identical under
`-funsigned-char`), and the rest of the aarch64 build, which under qemu
differs from x86 in exactly one place: the sign bit of a NaN from `sqrt(-x)`,
in a probe harness whose job is to characterise host behaviour.

## What the device still has to tell us

- **Memory.** The host peaks around 670 MB with GL on a desktop, and
  llvmpipe inflates that because it keeps its own copies of everything. On
  Mali the driver's copy *is* the GPU memory, so on-device should land nearer
  560 MB. On a 3–4 GB phone that fits, without much room. The next saving is
  the CPU-side vertex data: 99 MB, kept only because world collision reads
  the geometry around the car every frame, and a positions-only copy would
  be a quarter of that.
- **S3TC.** 242 of 243 textures upload as the DDS blocks they already were,
  which is a quarter to an eighth of the bytes and a third of the load time.
  Mali guarantees ASTC and ETC2 but *not* S3TC. If the Unisoc driver does not
  expose `GL_EXT_texture_compression_s3tc` the host says so at startup and
  falls back to RGBA8 — correct, but 92 MB heavier. If that happens, the fix
  is an offline transcode to ASTC, not a code change here.
- **Frame rate.** Nothing measured here predicts it. llvmpipe is a software
  GL driver and its numbers say only that the backend is not doing anything
  structurally stupid.
