// A listener that belongs to the main thread though it is no window, window procedure or tool (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's turn
// (gz/cGZMessageServer2.h, app/NativeSimThread.cpp).
#pragma once

namespace platform {
struct MainSide {
protected:
    virtual ~MainSide() = default;
};
// A window whose animation tick needs no city: with the simulation thread on it is ticked in every frame, without a turn. Where a tick
// now and then does read the city, TickNeedsCity says so for the next one (milliseconds: the time that it would be given), and that tick
// waits for a turn (sc4/AnimationTickManager.h, TickFree). Asked on the main thread without the city: it reads the window's own state only.
struct TicksWithoutCity {
    virtual bool TickNeedsCity(float milliseconds) const { (void)milliseconds; return false; }

protected:
    virtual ~TicksWithoutCity() = default;
};
// The other way round: a listener of the city's that has a window procedure too (the situation manager). It hears the simulation thread at
// once and is ticked in the city's step; what it has for windows it hands on to the turn itself.
struct CitySide {
protected:
    virtual ~CitySide() = default;
};
}  // namespace platform
