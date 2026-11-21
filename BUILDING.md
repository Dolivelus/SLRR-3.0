# Building slrr_vm

One executable, 34 translation units, C++17. The only hard dependency is
**zlib** (used in exactly four calls, all of them PNG read/write in
`src/texture.cpp`). Everything else is optional and the build degrades
cleanly without it.

| | needed for | without it |
|---|---|---|
| zlib | PNG in and out | required |
| threads | the multithreaded rasteriser | required |
| X11 *(Linux)* | `--play` opens a window | `--play` records PNG frames |
| Win32 GDI *(Windows)* | `--play` opens a window | always present |
| EGL + GLES2 | `--play hw`, `--view … gl` | software rasteriser only |

## Linux

```
sudo apt install build-essential cmake zlib1g-dev libx11-dev \
                 libegl-dev libgles-dev
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

`cmake` prints which optional pieces it found:

```
-- X11 found: --play can open a window
-- EGL/GLES found: --glview available
```

Or without CMake at all:

```
g++ -O2 -std=c++17 -Isrc src/*.cpp -o slrr_vm -lz -lpthread \
    -DSLRR_HAVE_X11 -lX11 -DSLRR_HAVE_GL -lEGL -lGLESv2
```

## Windows — MSVC + vcpkg

```
vcpkg install zlib:x64-windows
cmake -B build -DCMAKE_TOOLCHAIN_FILE=<vcpkg>/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

The window backend is Win32 + GDI and needs nothing installed; CMake links
`gdi32` and `user32` itself and prints

```
-- Win32 window: --play can open a window
```

This is the better of the two window backends for this project. SLRR's
control sets are keyed by **DirectInput scan codes**, and a Windows key
message carries the hardware scan code in bits 16–23 of its `lParam` — so the
player's own bindings reach the axis table with no translation table in
between, where X11 needs a keysym map that has to be kept correct by hand.

### Hardware rendering on Windows

The GL backend is OpenGL ES 3.0 through EGL, which on Windows means
**ANGLE** (it translates to D3D11 underneath). Put `libEGL.dll`,
`libGLESv2.dll` and their import libraries somewhere CMake can see — or set
`CMAKE_PREFIX_PATH` at an ANGLE install — and configure again. ANGLE ships
with Chrome and with the Windows ARM64 SDK, and prebuilt binaries are easy to
come by. Without it, `cmake` prints

```
-- EGL/GLES not found: --glview will report it was built out
```

and the software rasteriser is the only renderer, which is a working game,
just a slower one.

## Windows — MSYS2 / MinGW

```
pacman -S mingw-w64-x86_64-gcc mingw-w64-x86_64-cmake mingw-w64-x86_64-zlib
cmake -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

For a redistributable binary with no DLLs beside it, add
`-static-libgcc -static-libstdc++ -static`.

## WSL2 / Hyper-V Ubuntu

The Linux instructions apply unchanged. Two things to know:

- **`--play`'s window** needs WSLg (Windows 11, on by default) or an X server
  on the Windows side with `DISPLAY` set. Without either, `--play` quietly
  records frames to a directory instead, which is often what you want anyway
  for a repeatable run.
- **`--play hw` works headless**, because the GL context comes from EGL's
  surfaceless platform and not from the window. On WSL2 Mesa will pick
  `d3d12` if the GPU driver exposes it and `llvmpipe` otherwise; `--view …
  gl` prints which one it got.

Paths: the game directory can be a Windows path through `/mnt/c/...`, but the
install is read tens of thousands of times during a load and `/mnt/c` is slow.
Copying it into the Linux filesystem is worth the disk.

## Android

See `android/README.md`. The short version:

```
export ANDROID_NDK=/path/to/android-ndk-r27c
export ANDROID_SDK_BUILD_TOOLS=/path/to/build-tools/34.0.0
export ANDROID_JAR=/path/to/platforms/android-34/android.jar
./android/build-apk.sh
```

Everything the NDK needs is already in its sysroot - zlib, EGL, GLES3 - which
is why the GL backend was written against OpenGL ES rather than desktop GL in
the first place.

## Build-time switches

Both are set by CMake when it finds the libraries, and can be forced:

- `SLRR_HAVE_X11` — compile the X11 window backend.
- `SLRR_HAVE_GL` — compile the EGL/GLES backend.

Neither changes behaviour beyond adding a capability; a build without both is
a complete, headless, software-rendered host.

## Run-time switches

Environment variables, all diagnostics:

- `SLRR_CLEAR=r,g,b` — paint the background a colour nothing in the scene
  uses, so a hole in the geometry is unmistakable.
- `SLRR_NO_SKY=1` — leave the skydome out.
- `SLRR_GL_NOMIP=1` — pin **both** renderers to mip level 0, which is how the
  GL-vs-software comparison is isolated from mip selection. See `docs/gl.md`.
- `SLRR_BIGTRI`, `SLRR_PROGRESS`, `SLRR_NATTRACE` — rasteriser and
  interpreter tracing.

## A note on `dist/slrr_vm.exe`

That binary predates the renderer, collision and GL work in this tree. Build
from source for anything current.
