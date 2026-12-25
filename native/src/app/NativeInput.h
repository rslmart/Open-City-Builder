// The window system's input on its way to the game's windows. With the built-in mod "simthread" (port) it goes through one line while a city view
// is up (platform/ToolEvents.h): every event is copied when it arrives and handled in order, each whole, with the keys and buttons it had. Without
// the mod it is handled as it is polled.
#pragma once

#include <cstdint>
#include <string>

#include "app/InputQueue.h"
#include "platform/CityLock.h"

union SDL_Event;
struct cGZMessage;
namespace sc4 { class cSC4View3DWin; }

namespace native {

// The line; empty while the mod is off.
InputQueue<SDL_Event>& HeldInput();
bool InputHeld();       // whether it has any
bool HeldWantsCity();   // ... whose oldest the city must be taken for: it does not only wait for an earlier one, or for a picture
// The mouse buttons that are down (SDL_MouseButtonFlags) as of the last event that was handled, or dropped below. Main thread only.
inline std::uint32_t g_buttons = 0;
void NoteButtons(const SDL_Event& e);   // the handler's first step with a mouse event
// The city view goes: what the player did in the city is not for what comes after it. The focus of the game's window, the keys' releases and a
// button's whose press was handled stay, and so does which buttons are down.
void DropHeldInput();
void FlushInputMessageQueue();
// SDL's modifier keys (SDL_Keymod) and mouse buttons for a live question: those of the input that is handled (platform/InputKeys.h), else as now. The
// buttons of now are the caller's, by reference: the simulation thread does not read them, its now is that of the last poll.
std::uint16_t InputMods();
std::uint32_t InputButtons(const std::uint32_t& now);

inline bool FreeOfCity() { return platform::CityLockData().turns && !platform::OwnsCityLock(); }   // between two frames that go by turns

inline std::string g_heldFor;    // why the oldest event that is held waits (native::WhyHeld)
inline std::string g_moveHeld;   // ... in this frame, for the perf log

struct InputPump {
    sc4::cSC4View3DWin* (*view)();
    cGZMessage (*message)(const SDL_Event&);   // in ProcessMouseMessage's form; type 0: another event
    void (*handle)(const SDL_Event&);
    void (*timed)(const SDL_Event*) = nullptr;   // SC4_PERFLOG: an event leaves the line; null, what may go has gone

    void Pump() const;      // the window system's events, and what may go of the line
    void Drain() const;     // with the city: what the tools have waiting, then the line
    void Release() const;   // the line
private:
    void Poll(bool free) const;
    void GiveUpClicks() const;
};
// Whether input is still on its way: what a test script's verbs wait for (app/ScriptView.h).
bool InputPending();

}  // namespace native
