// WithoutCity: for its scope the city is its owner's, the simulation thread's (platform/CityLock.h), as between two frames; then this thread's again,
// if it has not taken it meanwhile (a load, a leave).
// Nothing where there is no such thread, or this one has not the city.
// AsTheOwner: for its scope this thread is the simulation's, with the city, as far as OwnsCityLock tells; no lock is taken.
// LetTheOwner: waits, without the city, until its owner has done what the test names. False after 5 s.
#pragma once

#include <chrono>
#include <thread>

#include "platform/CityLock.h"

class WithoutCity {
public:
    WithoutCity() : open_(platform::CityRunsAlone() && platform::OwnsCityLock()) {
        if (open_) platform::citylock::GiveMain(platform::CityLockData());
    }
    ~WithoutCity() {
        if (!open_ || platform::OwnsCityLock()) return;
        const platform::CityNamedScope named;
        platform::citylock::AcquireMain(platform::CityLockData());
    }
    bool Open() const { return open_; }
    WithoutCity(const WithoutCity&) = delete;
    WithoutCity& operator=(const WithoutCity&) = delete;

private:
    const bool open_;
};

class AsTheOwner {
public:
    AsTheOwner() : before_(platform::CityLockData().owner.exchange(std::this_thread::get_id())) {}
    ~AsTheOwner() { platform::CityLockData().owner = before_; }
    AsTheOwner(const AsTheOwner&) = delete;
    AsTheOwner& operator=(const AsTheOwner&) = delete;

private:
    const std::thread::id before_;
};

template <class Done> bool LetTheOwner(Done done) {
    const WithoutCity window;
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
