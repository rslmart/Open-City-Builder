// CityTurn: a frame that goes by turns and has the city, as the loop's first (a frame itself takes nothing).
// LetTheOwner: waits, without the city, until its owner (the simulation thread, platform/CityLock.h) has done what the test names. False after 5 s.
#pragma once

#include <chrono>
#include <thread>

#include "platform/CityLock.h"

inline bool CityTurn() {
    if (platform::CityLockState& s = platform::CityLockData(); !platform::OwnsCityLock()) {
        const bool turns = std::exchange(s.turns, false);   // as CityExclusive: no picture waits for it (waits=)
        platform::citylock::AcquireMain(s);
        s.turns = turns;
    }
    return platform::CityBeginFrame(true);
}

template <class Done> bool LetTheOwner(Done done) {
    platform::CityReleaseWindow window;
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
