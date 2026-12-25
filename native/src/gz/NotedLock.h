// A guard of a lock that another thread may hold while it reads game files. Free, it is an ordinary lock guard. When the main thread waits
// for it without the city (built-in mod "simthread") for 1 ms or longer, the perf log says for how long and for which record.
#pragma once
#include <mutex>

#include "gz/cGZPersistResourceKey.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"

class NotedLock {
public:
    NotedLock(std::recursive_mutex& mutex, const char* what, const cGZPersistResourceKey& key) : lock_(mutex, std::try_to_lock) {
        if (lock_.owns_lock()) return;
        const double asked = platform::PerfNowMs();
        lock_.lock();
        const double ms = platform::PerfNowMs() - asked;
        if (ms >= 1.0 && platform::PerfLogOn() && platform::OnMainThread() && !platform::OwnsCityLock())
            platform::PerfNote("resource wait: %.1f ms for %s, %08x/%08x/%08x", ms, what, key.type, key.group, key.instance);
    }

private:
    std::unique_lock<std::recursive_mutex> lock_;
};
