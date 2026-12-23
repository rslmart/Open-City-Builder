// A listener that belongs to the main thread though it is no window, window procedure or tool (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's turn
// (gz/cGZMessageServer2.h, app/NativeSimThread.cpp).
#pragma once

namespace platform {
struct MainSide {
protected:
    virtual ~MainSide() = default;
};
// The other way round: a listener of the city's that has a window procedure too (the situation manager). It hears the simulation thread at
// once and is ticked in the city's step; what it has for windows it hands on to the turn itself.
struct CitySide {
protected:
    virtual ~CitySide() = default;
};
}  // namespace platform
