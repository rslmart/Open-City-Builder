// WithoutCity: for its scope the city is its owner's, the simulation thread's (platform/CityLock.h), as between two frames; then this thread's again,
// if it has not taken it meanwhile (a load, a leave).
// Nothing where there is no such thread, or this one has not the city.
// AsTheOwner: for its scope this thread is the simulation's, with the city, as far as OwnsCityLock tells. Where a simulation thread runs the city is really
// taken, or that one would write itself in as the owner meanwhile; not where the main thread has it, which waits for this one then.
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
    AsTheOwner() : takes_(s_.thread.joinable() && s_.owner.load() != s_.mainId && !platform::OwnsCityLock()) {
        if (takes_) platform::citylock::Take(s_);
        else before_ = s_.owner.exchange(std::this_thread::get_id());
    }
    ~AsTheOwner() {
        if (takes_) platform::citylock::Give(s_);
        else s_.owner = before_;
    }
    AsTheOwner(const AsTheOwner&) = delete;
    AsTheOwner& operator=(const AsTheOwner&) = delete;

private:
    platform::CityLockState& s_ = platform::CityLockData();
    const bool takes_;
    std::thread::id before_;
};

template <class Done> bool LetTheOwner(Done done) {
    const WithoutCity window;
    for (int i = 0; i < 5000 && !done(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return done();
}
