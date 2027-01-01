cmake_minimum_required(VERSION 3.10)
project(slrr_vm C CXX)   # C is for the NDK's native_app_glue.c
# SLRR_VERIFY (checking native rewrites against the translation) needs every
# store recorded; that costs a test on each store, so it has a build of its own
# the engine's 4 GB space at a fixed host address (64 GB): the translated code
# then addresses it with constants instead of a base pointer (x86rt.h)
option(SLRR_FIXED_ARENA "the translated engine's memory at a fixed address" OFF)
if(SLRR_FIXED_ARENA AND CMAKE_SIZEOF_VOID_P EQUAL 8)
  add_compile_definitions(X86_FIXED_BASE=0x1000000000ull)
endif()
option(SLRR_VERIFY_BUILD "record stores so SLRR_VERIFY can compare native rewrites" OFF)
if(SLRR_VERIFY_BUILD)
  add_compile_definitions(X86_WLOG)
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(SLRR_SOURCES
  src/main.cpp
  src/winlaunch.cpp
  src/tufa.cpp
  src/vm.cpp
  src/pacejka.cpp
  src/wheel.cpp
  src/tyredata.cpp
  src/natives.cpp
  src/natives_core.cpp
  src/natives_sys.cpp
  src/natives_gen.cpp
  src/vmsched.cpp
  src/ground.cpp
  src/traffic.cpp
  src/ped.cpp
  src/spline.cpp
  src/drive.cpp
  src/damage.cpp
  src/bot.cpp
  src/render.cpp
  src/scene.cpp
  src/dyno.cpp
  src/dyno_model.cpp
  src/skeleton.cpp
  src/compiler.cpp
  src/compile_host.cpp
  src/gc.cpp
  src/misc.cpp
  src/parts_rest.cpp
  src/rest.cpp
  src/rpk.cpp
  src/rpkwrite.cpp
  src/scx.cpp
  src/map.cpp
  src/objlib.cpp
  src/texture.cpp
  src/raster.cpp
  src/uirender.cpp
  src/car.cpp
  src/window.cpp
  src/hostinput.cpp
  src/audio.cpp
  src/third_party/stb_vorbis_impl.cpp
  src/glrender.cpp
  src/cityprops.cpp
  src/androidmain.cpp
  src/progress.cpp
  src/gl_api.cpp
  src/enginehost.cpp
)

# Android loads a shared library from a NativeActivity; everywhere else this
# is a program with a main().
if(ANDROID)
  add_library(slrr_vm SHARED ${SLRR_SOURCES})
else()
  # Windows: the icon (assets/icon/slrr3.ico, tools/make_icons.py), when there is one
  if(WIN32 AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/assets/icon/slrr3.ico)
    enable_language(RC)
    list(APPEND SLRR_SOURCES src/slrr3.rc)
  endif()
  add_executable(slrr_vm ${SLRR_SOURCES})
endif()

find_package(Threads REQUIRED)
target_link_libraries(slrr_vm PRIVATE Threads::Threads)
# Windows: a GUI program, so playing opens no console window (Delo). Its output goes where it is
# redirected, or to a log file it opens itself when started on its own (main.cpp).
if(WIN32)
  target_link_options(slrr_vm PRIVATE -mwindows)
endif()

# zlib is the only hard dependency, and it is four calls, all of them PNG. On
# Linux and in the NDK it is already there. On Windows it is not, and making
# people install vcpkg or MSYS2 for four functions is a poor trade - so a
# copy of the source in third_party/zlib is built in when the system has
# none. Nothing else is vendored and nothing else needs to be.
find_package(ZLIB QUIET)
if(ZLIB_FOUND AND NOT SLRR_BUNDLED_ZLIB)
  target_link_libraries(slrr_vm PRIVATE ZLIB::ZLIB)
  message(STATUS "zlib: system")
elseif(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib/zlib.h)
  add_library(slrr_z STATIC
    third_party/zlib/adler32.c third_party/zlib/compress.c
    third_party/zlib/crc32.c   third_party/zlib/deflate.c
    third_party/zlib/gzclose.c third_party/zlib/gzlib.c
    third_party/zlib/gzread.c  third_party/zlib/gzwrite.c
    third_party/zlib/infback.c third_party/zlib/inffast.c
    third_party/zlib/inflate.c third_party/zlib/inftrees.c
    third_party/zlib/trees.c   third_party/zlib/uncompr.c
    third_party/zlib/zutil.c)
  target_include_directories(slrr_z PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib)
  if(MSVC)
    # zlib is older than these warnings and uses the names MSVC deprecated.
    target_compile_definitions(slrr_z PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(slrr_z PRIVATE /wd4267 /wd4244 /wd4996)
  endif()
  target_link_libraries(slrr_vm PRIVATE slrr_z)
  message(STATUS "zlib: bundled (third_party/zlib)")
else()
  message(FATAL_ERROR "no zlib: install one, or put the zlib source in third_party/zlib")
endif()

# Android: one shared library loaded by a NativeActivity, not an executable.
# EGL, GLES3 and zlib are all in the NDK sysroot, so nothing has to be fetched
# or cross-built by hand - which is the reason the backend was written against
# OpenGL ES in the first place.
if(ANDROID)
  set_target_properties(slrr_vm PROPERTIES OUTPUT_NAME slrr_vm)
  target_sources(slrr_vm PRIVATE
    ${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c)
  target_include_directories(slrr_vm PRIVATE
    ${ANDROID_NDK}/sources/android/native_app_glue)
  # The glue starts android_main - which runs the game, the translated engine's main thread
  # included - on a thread with bionic's default 1 MB stack. Its pthread_create goes through
  # slrrPthreadCreateBig (androidmain.cpp) instead, which asks for 64 MB, like the desktop builds'
  # main threads have room to spare.
  set_source_files_properties(${ANDROID_NDK}/sources/android/native_app_glue/android_native_app_glue.c
    PROPERTIES COMPILE_DEFINITIONS "pthread_create=slrrPthreadCreateBig")
  target_compile_definitions(slrr_vm PRIVATE SLRR_HAVE_GL)
  target_link_libraries(slrr_vm PRIVATE android log EGL GLESv3 aaudio z)
  # The glue's ANativeActivity_onCreate must survive --gc-sections, which the
  # NDK turns on by default; without this the app starts and immediately dies
  # with "unable to find ANativeActivity_onCreate".
  target_link_options(slrr_vm PRIVATE -u ANativeActivity_onCreate)
  # A shared library may carry undefined symbols by default, and on Android
  # that turns a link-time mistake into "cannot locate symbol" at launch, on
  # the device, with the app already on screen. Refuse them here instead.
  target_link_options(slrr_vm PRIVATE -Wl,--no-undefined)
  message(STATUS "Android ${ANDROID_ABI}: building libslrr_vm.so for a NativeActivity")
endif()

# What --play opens its window on. On Windows that is Win32 + GDI, which is
# always there; elsewhere it is X11, and X11 is optional - without it the
# build still works and --play records frames instead of showing them.
if(WIN32)
  target_link_libraries(slrr_vm PRIVATE gdi32 user32 dinput8 dxguid winmm)
  message(STATUS "Win32 window: --play can open a window")
endif()
find_package(X11)
if(X11_FOUND AND NOT WIN32)
  target_compile_definitions(slrr_vm PRIVATE SLRR_HAVE_X11)
  target_include_directories(slrr_vm PRIVATE ${X11_INCLUDE_DIR})
  target_link_libraries(slrr_vm PRIVATE ${X11_LIBRARIES})
  message(STATUS "X11 found: --play can open a window")
else()
  message(STATUS "X11 not found: --play will record frames only")
endif()

# The hardware backend. EGL + OpenGL ES 3.0, so one path covers desktop
# (Mesa/llvmpipe here, a real driver elsewhere) and Android. Optional in the
# same way X11 is: without it the software rasteriser is the only renderer.
# On Windows this is ANGLE: drop libEGL.dll/libGLESv2.dll and their import
# libraries beside the build, or point CMAKE_PREFIX_PATH at an ANGLE install,
# and the same backend runs on D3D11 underneath.
# Desktop OpenGL instead of OpenGL ES. On Windows this is the only option
# that needs nothing installed - straight to the vendor driver, no ANGLE, no
# DLLs to ship. Elsewhere it is how the same shaders get checked against a
# second, independent GL implementation.
option(SLRR_GL_DESKTOP "Use desktop OpenGL 3.3 core instead of OpenGL ES" OFF)
if(SLRR_GL_DESKTOP)
  target_compile_definitions(slrr_vm PRIVATE SLRR_GL_DESKTOP)
endif()

# Desktop GL on Windows needs no EGL at all: WGL comes out of opengl32.dll
# and gdi32, both of which every Windows has. That is the whole point of the
# desktop path here - nothing to find, nothing to ship.
if(WIN32 AND SLRR_GL_DESKTOP)
  target_compile_definitions(slrr_vm PRIVATE SLRR_HAVE_GL)
  target_link_libraries(slrr_vm PRIVATE opengl32)
  message(STATUS "WGL: --glview available, no DLLs needed")
endif()

find_library(SLRR_EGL NAMES EGL libEGL)
find_library(SLRR_GLES NAMES GLESv2 libGLESv2)
if(WIN32 AND SLRR_GL_DESKTOP)
  # already handled above
elseif(SLRR_EGL AND SLRR_GLES)
  target_compile_definitions(slrr_vm PRIVATE SLRR_HAVE_GL)
  if(SLRR_GL_DESKTOP AND NOT WIN32)
    find_library(SLRR_GL NAMES GL)
    target_link_libraries(slrr_vm PRIVATE ${SLRR_EGL} ${SLRR_GL})
  else()
    target_link_libraries(slrr_vm PRIVATE ${SLRR_EGL} ${SLRR_GLES})
  endif()
  message(STATUS "EGL/GLES found: --glview available")
else()
  message(STATUS "EGL/GLES not found: --glview will report it was built out")
endif()

if(MSVC)
  target_compile_options(slrr_vm PRIVATE /O2 /W4)
  # /fp:precise keeps float arithmetic from being reassociated, which the
  # validation pass against the published Java sources depends on.
  target_compile_options(slrr_vm PRIVATE /fp:precise)
else()
  target_compile_options(slrr_vm PRIVATE -O2 -Wall -Wextra)
  # Same reason: no -ffast-math, no reassociation. --validate compares against
  # float32 transcriptions of the real sources and will drift if these go.
  target_compile_options(slrr_vm PRIVATE -fno-fast-math -ffp-contract=off)
endif()

# The original engine, translated (tools/lift.py -> src/gen/engine_*.cpp), and
# the platform it runs on: its Win32/COM imports (x86*.cpp) and its Direct3D 9
# device drawn with GL (d3d9gl.cpp). --engine runs the game on it. The
# generated code is half a million lines, so it is a library of its own,
# built once, at -O2 and without warnings; it needs exact floating point
# (the x87 is emulated in double), so no contraction either.
file(GLOB SLRR_ENGINE_GEN ${CMAKE_CURRENT_SOURCE_DIR}/src/gen/engine_*.cpp)
option(SLRR_ENGINE "Build the translated engine (--engine)" ON)
if(SLRR_ENGINE AND SLRR_ENGINE_GEN AND (ANDROID OR (SLRR_EGL AND SLRR_GLES) OR (WIN32 AND SLRR_GL_DESKTOP)))
  add_library(slrr_engine STATIC ${SLRR_ENGINE_GEN})
  target_include_directories(slrr_engine PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  # each block records its address in the machine's ring, so a crash report
  # can say which engine code ran last (two stores per block)
  option(SLRR_ENGINE_TRACE_PC "record the last engine blocks for crash reports" ON)
  if(SLRR_ENGINE_TRACE_PC)
    target_compile_definitions(slrr_engine PRIVATE X86_TRACE_PC)
  endif()
  if(MSVC)
    target_compile_options(slrr_engine PRIVATE /O2 /fp:precise /bigobj /w)
  else()
    target_compile_options(slrr_engine PRIVATE -O2 -w -fno-fast-math -ffp-contract=off)
    if(WIN32)
      target_compile_options(slrr_engine PRIVATE -Wa,-mbig-obj)
    endif()
  endif()
  target_sources(slrr_vm PRIVATE src/x86host.cpp src/x86files.cpp src/x86threads.cpp
                 src/x86win.cpp src/x86com.cpp src/x86dinput.cpp src/steering.cpp src/physics_rate.cpp src/tyre_model.cpp src/nodebeam_tyre.cpp src/tyre_squeal.cpp src/engine_model.cpp src/drivetrain.cpp src/aero.cpp src/impact_damage.cpp src/softbeam.cpp src/car_fx.cpp
    src/ground_mesh.cpp src/hshifter.cpp src/x86dsound.cpp src/d3d9gl.cpp src/x86verify.cpp)
  # native rewrites of engine functions (src/native/README.md)
  file(GLOB SLRR_NATIVE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/native/*.cpp
                            ${CMAKE_CURRENT_SOURCE_DIR}/src/native/gh/*.cpp)   # decompiled (tools/ghidra2native.py)
  target_sources(slrr_vm PRIVATE ${SLRR_NATIVE_SRC})
  # decompiled C relies on what the x86 does: signed arithmetic wraps, and memory is read through
  # whatever type the code names. Without these the optimiser may take an overflow as impossible,
  # and the result then depends on how a function happened to be inlined.
  if(NOT MSVC)
    set_source_files_properties(${SLRR_NATIVE_SRC} PROPERTIES COMPILE_OPTIONS "-fwrapv;-fno-strict-aliasing")
  endif()
  target_compile_definitions(slrr_vm PRIVATE SLRR_HAVE_ENGINE)
  target_link_libraries(slrr_vm PRIVATE slrr_engine)
  message(STATUS "translated engine: --engine available")
endif()
