// What the main thread does with the city in a frame that goes by turns and has none (built-in mod "simthread", port; platform/CityLock.h): the
// questions the simulation thread asks (app/ToolDialog.h), the input that no free path takes (Frame()), and the script server's tick. A script's commands reach the city and the windows, so the tick is the
// main thread's: it takes the city for the tick alone, only while a script waits to go on. In a turn, and in every other frame, the script server
// ticks in its old place.
#pragma once

#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"

namespace native {

// `work` with the city, taken by name and in no turn. Ahead of it, as in a turn: events (what the main thread queued for the city) and what
// `messages` holds for a turn (the camera's moves), then what that left for the city. over: the last of it with the city; true if the city's view
// went, and then this thread keeps the city, as after such a turn (platform::CityKeepTurn), and the answer is false. Where this thread has the city
// already it is the same work, and nothing is over.
template <class Events, class Work, class Over>
bool TakeCityFor(const char* name, Events&& events, cGZMessageServer2* messages, Work&& work, Over&& over) {
    const bool had = platform::OwnsCityLock();
    platform::CityExclusive city(name);
    events();
    if (messages) messages->SendHeld();
    events();
    work();
    if (had || !over()) return true;
    city.Keep();   // decided in here: the simulation thread does not have it in between
    return false;
}

// waits: a script waits to go on. held: input still waits, and is handled first. wanted: the frame asked for the city in vain; the take clears that
// ask, so it is made again.
template <class Waits, class Events, class Tick, class Over>
void TickScriptsWithoutTurn(bool wanted, bool held, Waits&& waits, Events&& events, cGZMessageServer2* messages, Tick&& tick, Over&& over) {
    if (!waits() || held) return;
    const auto work = [&] { if (!platform::CityLockData().asking) tick(); };   // a question that came just now comes first: the next frame shows it
    if (TakeCityFor("script", events, messages, work, over) && wanted) platform::CityAskTurn();
}

}  // namespace native
