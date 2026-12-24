// Waits, without the city, until its owner (the simulation thread, platform/CityLock.h) has done what the test names. False after 5 s.
#pragma once

#include <chrono>
#include <thread>

#include "platform/CityLock.h"

template <class Done> bool LetTheOwner(Done done) {
    platform::CityReleaseWindow window;
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
