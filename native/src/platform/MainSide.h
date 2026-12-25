// A listener that belongs to the main thread though it is no window, window procedure or tool (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's turn
// (gz/cGZMessageServer2.h, app/NativeSimThread.cpp).
#pragma once

#include <cstdint>

class cIGZMessage2;
struct cGZMessage;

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
// The player's input (a window's mouse messages, a button's commands, the focus) for a window's procedure or message filter that hears of it:
// whether what it does with this one needs no city. One without this gets all input in a turn (gz/Win.h, TakesFree). Asked before the
// message is sent, on the main thread without the city.
struct HearsInput {
    virtual bool HearsFree(const cGZMessage& message) const = 0;
    // ... and of a key or a character, in all its forms (cGZWin::IsKey). Asked apart, for one that hears all clicks freely may not mean the keys.
    virtual bool HearsKeysFree(const cGZMessage& message) const { (void)message; return false; }

protected:
    virtual ~HearsInput() = default;
};
// A window above the city view with commands of its own for keys (cWinSC4App). Asked on the main thread without the city, as a key is sent
// to the view's tools: one that no tool takes and that has no shortcut goes to the windows above only then (sc4/View3DWin.cpp).
struct KeyCommands {
    virtual std::uint32_t Command(std::uint32_t key, std::uint32_t modifiers, bool down) = 0;   // 0: none

protected:
    virtual ~KeyCommands() = default;
};
// The other way round: a listener of the city's that has a window procedure too (the situation manager, a sim's balloon). It hears the simulation thread at
// once and is ticked in the city's step; what it has for windows it hands on to the turn itself.
struct CitySide {
protected:
    virtual ~CitySide() = default;
};
// What a listener on the main thread's side needs a turn for (platform/TurnCause.h), as it says itself. Every one says it: the message server
// fails the thread check for one without. The rule: what the simulation thread sends it asks for a turn only if it changes something the player must see now (Now). A
// figure, a bar or a map that follows the simulation is Later: the message rides along with the next turn, which comes after 250 ms if
// nothing else asks for one (TurnCause::Later), in the order it was sent. Idle rides along too, but asks for no turn of its own: a tick
// that posts itself again and has nothing to do yet. What the listener would ignore is No and is not kept. The city's own listeners are
// not asked: they hear every message inside the send. Needs is called on the simulation thread, with the city lock held; for a
// message posted to one target again at the end of each step while it waits: an Idle or a Later may become Now.
// Free: the handler uses the message's numbers (data 1 to 4) and the figures of app/ShownCity.h, and nothing else of the city. It gets a copy of the
// message, without text or object, in the main thread's next frame, turn or none, once the figures of that moment are published; before what
// waits for a turn. Whether a message is Free may depend on the message alone: the main thread asks again, without the city.
// City: the handler only notes what the city's owner keeps for the next picture, must hear it at once for the step that runs (the
// renderer's zoom and rotation), or works on the city alone (the application lets go of what is unused). It hears the message as the
// city's listeners do, at once on the thread that sends it, and not again in a turn. It too depends on the message alone.
struct TurnNeeds {
    enum class Need { No, Free, Idle, Later, Now, City };
    virtual Need Needs(cIGZMessage2* message) const = 0;
protected:
    virtual ~TurnNeeds() = default;
};
// The listeners that no slice has put on a side yet: a turn for all that another thread sends them. A closed list, each goes with the slice
// that reads it; nothing new takes this.
struct HeardInTurn : TurnNeeds {
    Need Needs(cIGZMessage2*) const override { return Need::Now; }
};
}  // namespace platform
