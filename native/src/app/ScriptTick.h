// The script server's tick in a frame that goes by turns and has none (built-in mod "simthread", port; platform/CityLock.h). A script's
// commands reach the city and the windows, so the tick is the main thread's, with the city: it takes it for the tick alone, only while a
// script waits to go on. In a turn, and in every other frame, the script server ticks in its old place.
#pragma once

#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"

namespace native {

// waits: a script waits to go on. held: input still waits for a turn, which handles it and ticks behind it. wanted: the frame asked for the
// city in vain; the take clears that ask, so it is made again. Ahead of the tick, as in a turn: events (what the main thread queued for the
// city) and what `messages` holds for a turn (the camera's moves, a tool's dialog), then what that left for the city. over: the last of it with the city; true if the city's view
// went, and then this thread keeps the city, as after such a turn (platform::CityKeepTurn).
template <class Waits, class Events, class Tick, class Over>
void TickScriptsWithoutTurn(bool wanted, bool held, Waits&& waits, Events&& events, cGZMessageServer2* messages, Tick&& tick, Over&& over) {
    if (!waits() || held) return;
    {
        platform::CityExclusive city("script");
        events();
        if (messages) messages->SendHeld();
        events();   // a tool's dialog may have been shown just now: its answer changes the city ahead of the script
        if (!platform::CityLockData().asking) tick();   // a tool's dialog comes first
        if (over()) return city.Keep();   // decided in here: the simulation thread does not have it in between
    }
    if (wanted) platform::CityAskTurn();
}

}  // namespace native
