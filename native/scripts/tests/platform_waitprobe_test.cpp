// The counted lock waits (platform/WaitProbe.h) on a mutex and on the city lock with the real simulation thread, and the thread check's count
// of frames that had the city by no name (platform/CityLock.h).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

#include "platform/CityLock.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
constexpr double kHeldMs = 100, kWaitedMs = 50;   // the holder keeps it that long; the wait is at least that
void Sleep(double ms) { std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms)); }

struct Fake final : CityWorkerHooks {
    std::atomic<bool> go{false}, inTick{false};   // go: one tick, which keeps the city for kHeldMs
    bool CanTick() override { return go; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        go = false;
        inTick = true;
        Sleep(kHeldMs);
        return 0;
    }
};

void SmallLocks() {
    CountedMutex<std::recursive_mutex, CountedLockId::Mail> mail;
    const auto count = [](bool mainSide) { return TakeLockWait(CountedLockId::Mail, mainSide); };
    {   // not contended: not counted, a re-entry neither
        const std::lock_guard first(mail);
        const std::lock_guard again(mail);
    }
    std::thread([&] { const std::lock_guard lock(mail); }).join();
    CHECK(count(true).count == 0 && count(false).count == 0);

    std::atomic<bool> there{false};   // the main thread waits
    std::thread holder([&] {
        const std::lock_guard lock(mail);
        there = true;
        Sleep(kHeldMs);
    });
    while (!there) Sleep(1);
    { const std::lock_guard lock(mail); }
    holder.join();
    const LockWait main = count(true);
    CHECK(main.count == 1 && main.longestMs >= kWaitedMs && count(false).count == 0);
    CHECK(count(true).count == 0);   // taken once

    there = false;   // another thread waits
    std::thread other;
    {
        const std::lock_guard lock(mail);
        other = std::thread([&] {
            there = true;
            const std::lock_guard mine(mail);
        });
        while (!there) Sleep(1);
        Sleep(kHeldMs);
    }
    other.join();
    const LockWait sim = count(false);
    CHECK(sim.count == 1 && sim.longestMs >= kWaitedMs && count(true).count == 0);

    // the frame line's form
    CHECK(TakeLockWaitFields() == " mainwait=0/0.00 simwait=0/0.00 contend=-");
    LockTallyOf(CountedLockId::Messages, true).count = 2;
    LockTallyOf(CountedLockId::Messages, true).longestUs = 1500;
    LockTallyOf(CountedLockId::Timers, false).count = 1;
    CHECK(TakeLockWaitFields() == " mainwait=0/0.00 simwait=0/0.00 contend=msg.main:2/1.50,timers.sim:1/0.00");
}

void CityAndNames() {
    CityLockState& s = CityLockData();
    Fake fake;
    const auto waits = [](bool mainSide) { return TakeLockWait(CountedLockId::City, mainSide); };
    CityStartWorker(SimThreadMode::Normal, &fake);
    Sleep(kHeldMs);   // the worker stands at the lock, which the main thread has
    CHECK(waits(false).count == 0);   // a wait is counted when it is over
    {
        CityReleaseWindow window;
        Sleep(kHeldMs);
    }
    const LockWait first = waits(false);
    CHECK(first.count == 1 && first.longestMs >= kWaitedMs && waits(true).count == 0);
    {   // the worker wakes, finds the city free and sleeps again: neither side waits
        CityReleaseWindow window;
        Sleep(kHeldMs);
    }
    CHECK(waits(false).count == 0 && waits(true).count == 0);
    {   // the main thread comes back in the middle of a tick
        fake.go = true;
        CityReleaseWindow window;
        for (int i = 0; i < 5000 && !fake.inTick; ++i) Sleep(1);
    }
    const LockWait back = waits(true);
    CHECK(back.count == 1 && back.longestMs >= kWaitedMs);

    // the thread check: frames of the ordinary loop with a city view up
    {
        const CityLoop loop;
        const auto frame = [&](bool cityUp, const auto& body) {
            const NestScope nest;
            CityCheckFrameBegins(cityUp);
            body();
            CityEndFrame();
            CityCheckFrameEnds();
        };
        const auto counted = [&](bool cityUp, const auto& body) {
            const std::uint64_t before = s.unnamedFrames;
            frame(cityUp, body);
            return s.unnamedFrames - before;
        };
        const auto turn = [](bool wants) {   // a turn that is wanted is had, when the simulation thread has let go
            for (int i = 0; !CityBeginFrame(true, wants) && wants && i < 5000; ++i) Sleep(1);
        };
        CHECK(OwnsCityLock() && counted(true, [&] { turn(false); }) == 1);   // it keeps the city into the frame
        CHECK(!OwnsCityLock() && counted(true, [&] { turn(false); }) == 0);
        CHECK(counted(true, [&] { turn(true); CHECK(OwnsCityLock()); }) == 1);   // it takes it for a turn
        CHECK(counted(true, [&] { turn(false); const CityExclusive whole("dialog"); CHECK(OwnsCityLock()); }) == 0);   // by a name
        CHECK(!OwnsCityLock() && counted(false, [&] { turn(true); }) == 0);   // no city view
        CHECK(counted(true, [&] {   // a frame inside a frame (a dialog's pump) neither counts nor ends the count of the outer one
            turn(true);
            const CityExclusive whole("dialog");
            frame(true, [] {});
        }) == 1);
        { const CityExclusive load("load"); SetCityUp(true); }   // the frame after a load: the city is kept until its first picture
        CHECK(OwnsCityLock() && counted(true, [&] { CHECK(CityBeginFrame(true, true)); }) == 0 && OwnsCityLock());
    }
    CityShutdownRelease();
}
}  // namespace

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // waits are counted with the log on only
    MarkMainThread();
    SmallLocks();
    CityAndNames();
    if (failures == 0) std::printf("platform_waitprobe: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
