// The chase camera's settings (camera.cfg) and the hand on it, between the host's window and
// src/native/camera.cpp.
#pragma once
namespace slrr {
// since the last call: the mouse's way in pixels while the look button was held, the wheel's notches
struct LookInput { float dx = 0, dy = 0, wheel = 0; bool held = false; };
void cameraMouse(float dx, float dy, float wheel, bool lookButton);
LookInput takeLook();
}
