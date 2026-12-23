// A listener that belongs to the main thread though it is no window, window procedure or tool (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's turn
// (gz/cGZMessageServer2.h, app/NativeSimThread.cpp).
#pragma once

class cIGZMessage2;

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
// What a listener on the main thread's side needs a turn for (platform/TurnCause.h), as it says itself. The rule: what the simulation thread
// sends it asks for a turn only if it changes something the player must see now (Now: also what every listener without this gets). A
// figure, a bar or a map that follows the simulation is Later: the message rides along with the next turn, which comes after 250 ms at the
// latest (kServicesMs), in the order it was sent. What the listener would ignore is No and is not kept. The city's own listeners are not
// asked: they hear every message inside the send. The same goes for a listener that is ticked: NeedsTick, false while a tick would
// do nothing that cannot wait for the next turn. Needs is called on the simulation thread, with the city lock held.
struct TurnNeeds {
    enum class Need { No, Later, Now };
    virtual Need Needs(cIGZMessage2* message) const = 0;
    virtual bool NeedsTick() const { return true; }
protected:
    virtual ~TurnNeeds() = default;
};
template <class Target>
TurnNeeds::Need NeedOf(Target* target, cIGZMessage2* message) {
    const auto* needs = dynamic_cast<const TurnNeeds*>(target);
    return needs ? needs->Needs(message) : TurnNeeds::Need::Now;
}
template <class Target>
bool NeedsTick(Target* target) {
    const auto* needs = dynamic_cast<const TurnNeeds*>(target);
    return !needs || needs->NeedsTick();
}
}  // namespace platform
