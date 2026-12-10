// Direct3D 9 on OpenGL ES 3: draws what the translated engine sends to its
// D3D9 device (x86com) with the host's GL.
//
// The engine runs the game (decision B, docs/engine-physics-lift.md); its
// renderer talks fixed-function Direct3D 9. This file is the device's other
// half: it watches every device, texture, surface and buffer call through the
// COM observer, keeps the D3D state the way the runtime would, and on each
// draw builds the equivalent GL draw. The fixed-function pipeline (transform,
// lighting, texture coordinate generation, the texture stage combiner, fog,
// alpha test) is generated as GLSL per state combination and cached.
//
// The engine renders into a back buffer that is an FBO here; the host decides
// what to do with a finished frame (show it, read it back, compare it).
#pragma once
#include "x86com.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace slrr {
namespace d3d9gl {

// Needs a current OpenGL ES 3 context on the thread that runs the engine's
// renderer. Call once, before the engine creates its device.
bool init(std::string* err);

// The COM observer (x86::setComObserver). Chain to it from a host observer.
void observe(x86::M& m, uint32_t self, x86::ComInfo& ci, const char* method, const uint32_t* args);

// Called at each Present with the frame number; the frame is still in the
// back buffer (readFrame / backBufferTexture).
using PresentFn = void (*)(uint64_t frame, void* user);
void setPresentCallback(PresentFn f, void* user);

// The back buffer as RGBA rows, top row first.
bool readFrame(std::vector<uint8_t>& rgba, int& w, int& h);
unsigned backBufferTexture();
// Draw the back buffer into the default framebuffer (a window's own),
// w by h, the right way up; the caller swaps.
void presentToDefault(int w, int h);
// the pointer over the presented frame, its tip at (x, y) in window pixels from the top left
void drawPointer(int x, int y, int w, int h);
void backBufferSize(int& w, int& h);
// Where presentToDefault puts the frame in a w by h window: the largest
// rectangle with the back buffer's shape, centred (from the top left).
void fitRect(int w, int h, int& x, int& y, int& fw, int& fh);
// stretch: the frame fills the window instead (fitRect gives the whole window)
void setStretch(bool on);
// The engine created or reset its device with Windowed = FALSE.
bool wantsFullscreen();
// Draw the frames from now on (true) or only keep the state (false): for
// runs that look at a few frames only (state, textures and buffers still
// follow the engine; a frame drawn later is complete).
void setDrawing(bool on);

// The render thread. After init, GL can move to a thread of its own: release makes the context
// not current on the calling thread, acquire makes it current on the new one. The engine's calls
// are then recorded and run there a frame behind, overlapping the engine's next frame. False:
// it stays in place (SLRR_GL_THREAD=0, a debugging run, or the context would not move).
bool startThread(std::function<void()> release, std::function<bool()> acquire);
bool threaded();
// Run f where GL is. wait = false: in order with the engine's recorded calls (from the engine's
// thread while it has the CPU: presenting, the swap interval); wait = true: after everything
// handed over so far, and returns when f has run.
void runOnGl(std::function<void()> f, bool wait);
// The frame recorded so far goes to the GL thread (at Present, after the host's presenting).
void submitFrame();
// (the host's presenting, timed where GL is, for the [perf] line)
void notePresentMs(double ms);

// glMs: the engine's thread's time in here (in place: all of the GL work; with the render thread:
// recording, and waitMs of it waiting for the GL thread). threadMs: the GL thread's busy time.
struct Stats { uint64_t frames = 0, draws = 0, prims = 0, programs = 0, textureUploads = 0, unsupported = 0; double uploadMs = 0, glMs = 0, waitMs = 0, threadMs = 0; uint64_t syncs = 0; bool threaded = false;
               // the GL side's parts: draws (whole, with stateMs of it for state, uniforms and binds), buffer uploads, presenting
               double drawMs = 0, stateMs = 0, bufMs = 0, presentMs = 0;
               // programs made: compiled, or loaded from SLRR_SHADER_CACHE; the time both took
               uint64_t programsCompiled = 0, programsCached = 0, programsRejected = 0; double programMs = 0; };
Stats stats();

// The city's props (cityprops.cpp): drawn where GL is, in order with the engine's calls, with the
// scene's camera, fog and sun as the engine's last draws into the back buffer left them.
struct CityDetail { float eye[3]; float scale, base, maxDetail, nearSq, cut; };
// end = false: when the scene draws its first blended or screen-space thing; true: now, if not yet.
void drawCity(const CityDetail& det, bool end);

} // namespace d3d9gl
} // namespace slrr
