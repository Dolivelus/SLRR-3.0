// The input devices behind java.io.Input (see hostinput.cpp).
#pragma once
#include <string>

namespace slrr {

class Window;

// Give the natives a window to read (and, on Windows, open DirectInput for
// the game controllers). Without one - a headless run - the natives answer
// from the control-set file as before and every axis is neutral.
void hostInputAttach(Window* w);
bool hostInputLive();
bool hostInputCenterCursor();               // RawEdit.CentCur
void hostInputPoll();                       // once a frame

int         hostInputDevices();
std::string hostInputDeviceName(int device);    // "" past the end
float       hostInputAxis(int device, int axis);
int         hostInputActive(int device);        // -1: nothing moving
std::string hostInputAxisName(int device, int axis);

} // namespace slrr
