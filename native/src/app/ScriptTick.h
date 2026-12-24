// The script server's tick in a frame that goes by turns and has none (built-in mod "simthread", port; platform/CityLock.h). A script's
// commands reach the city and the windows, so the tick is the main thread's, with the city: it takes it for the tick alone, only while a
// script waits to go on. In a turn, and in every other frame, the script server ticks in its old place.
#pragma once

#include "platform/CityLock.h"

namespace native {

// waits: a script waits to go on. held: input still waits for a turn, which handles it and ticks behind it. wanted: the frame asked for the
// city in vain; the take clears that ask, so it is made again. first: what the main thread queued for the city, ahead of the tick.
// True: the city was taken.
template <class Waits, class First, class Tick>
bool TickScriptsWithoutTurn(bool wanted, bool held, Waits&& waits, First&& first, Tick&& tick) {
    if (!waits() || held) return false;
    {
        const platform::CityExclusive city("script");
        first();
        if (!platform::CityLockData().asking) tick();   // a tool's dialog comes first: the turn that shows it ticks
    }
    if (wanted) platform::CityAskTurn();
    return true;
}

}  // namespace native
