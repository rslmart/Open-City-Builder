// A listener that belongs to the main thread though it is no window or window procedure (built-in mod "simthread"): the
// application, the renderer, the key tables, the tutorial. What the simulation thread sends it waits for the main thread's next frame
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
// A window whose animation tick needs no city, as every one that is ticked while the simulation thread runs: it is ticked in each frame, on the
// main thread (sc4/AnimationTickManager.h, TickFree).
struct TicksWithoutCity {
protected:
    virtual ~TicksWithoutCity() = default;
};
// The player's input (a window's mouse messages, a button's commands, the focus) for a window's procedure or message filter that hears of it:
// whether what it does with this one needs no city. For one without this the city is taken by name (gz/Win.h, TakesFree). Asked before the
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
// once and is ticked in the city's step; what it has for windows it hands on to the main thread itself.
struct CitySide {
protected:
    virtual ~CitySide() = default;
};
// How a listener on the main thread's side hears what the simulation thread sends, as it says itself. Every one that the simulation
// thread sends anything says it: the message server fails the thread check for one without. Those without hear the main thread alone: the
// pick-a-sim dialog (it has the city, by name, as long as it is there), the tutorial's (a tutorial city hides the simulation thread,
// CityHideWorker). What the listener would ignore is No and is not kept. The city's own listeners are not asked: they hear every message inside
// the send. Needs is called on the simulation thread, with the city lock held.
// Free: the handler uses the message's numbers (data 1 to 4) and the figures of app/ShownCity.h, and nothing else of the city. It gets a copy of the
// message, without text or object, in the main thread's next frame, once the figures of that moment are published. Whether a message is Free
// may depend on the message alone: the main thread asks again, without the city.
// City: the handler only notes what the city's owner keeps for the next picture, must hear it at once for the step that runs (the
// renderer's zoom and rotation), or works on the city alone (the application lets go of what is unused). It hears the message as the
// city's listeners do, at once on the thread that sends it, and not again later. It too depends on the message alone.
struct TurnNeeds {
    enum class Need { No, Free, City };
    virtual Need Needs(cIGZMessage2* message) const = 0;
protected:
    virtual ~TurnNeeds() = default;
};
}  // namespace platform
