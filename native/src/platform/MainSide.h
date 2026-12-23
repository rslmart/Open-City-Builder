// A listener that belongs to the main thread though it is no window, window procedure or tool (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's turn
// (gz/cGZMessageServer2.h, app/NativeSimThread.cpp).
#pragma once

namespace platform {
struct MainSide {
protected:
    virtual ~MainSide() = default;
};
}  // namespace platform
