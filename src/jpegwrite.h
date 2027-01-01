// A baseline JPEG (4:2:0, the standard tables) of RGB pixels, on the worker threads: strips between restart
// markers. `step` is the bytes from one pixel to the next, `quality` libjpeg's 1 to 100.
#pragma once
#include <cstdint>
#include <vector>
namespace slrr { void writeJpeg(const uint8_t* rgb, int step, int w, int h, int quality, std::vector<uint8_t>& out); }
