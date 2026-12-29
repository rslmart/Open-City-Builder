// The height of the bar along the bottom of the city in the look "Modern" (app/UiPlaces.h). 0: every window stands where the
// original has it. Set on the main thread before a city's first window is made.
#pragma once
#include <atomic>

namespace gz { inline std::atomic<int> g_lowBar{0}; }
