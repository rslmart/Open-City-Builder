// The counted waits (platform/WaitProbe.h) on a mutex and for the city with the real simulation thread, seen while they go on: whoever is
// waited for goes on only when it has seen the other one's wait. And the count of frames that had the city (platform/CityLock.h).
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "platform/CityLock.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
bool Until(const std::function<bool()>& there) {   // false: it never came (the limit only ends a test that fails)
    for (const double end = PerfNowMs() + 10000; !there(); std::this_thread::sleep_for(std::chrono::milliseconds(1)))
        if (PerfNowMs() > end) return false;
    return true;
}
std::uint32_t Waits(CountedLockId id, bool mainSide) { return TakeLockWait(id, mainSide).count; }
bool Has(const std::string& line, const char* part) { return line.find(part) != std::string::npos; }

void SmallLocks() {
    constexpr CountedLockId kMail = CountedLockId::Mail;
    CountedMutex<std::recursive_mutex, kMail> mail;
    {   // free, or this thread's: no wait
        const std::lock_guard first(mail);
        const std::lock_guard again(mail);
    }
    CHECK(Waits(kMail, true) == 0 && Waits(kMail, false) == 0);
    std::atomic<bool> there{false}, seen{false};
    std::thread holder([&] {   // the main thread waits
        const std::lock_guard lock(mail);
        there = true;
        seen = Until([] { return Waits(kMail, true) == 1; });
    });
    CHECK(Until([&] { return there.load(); }));
    { const std::lock_guard lock(mail); }
    holder.join();
    CHECK(seen && Waits(kMail, true) == 1 && Waits(kMail, true) == 0 && Waits(kMail, false) == 0);   // over: in one more line, then in none
    std::thread other;   // another one waits
    {
        const std::lock_guard lock(mail);
        other = std::thread([&] { const std::lock_guard mine(mail); });
        CHECK(Until([] { return Waits(kMail, false) == 1; }));
        CHECK(Until([] { const LockWait wait = TakeLockWait(kMail, false); return wait.count == 1 && wait.longestMs >= 5; }));   // its time so far
    }
    other.join();
    const LockWait over = TakeLockWait(kMail, false);
    CHECK(over.count == 1 && over.longestMs >= 5 && Waits(kMail, false) == 0 && Waits(kMail, true) == 0);
    LockTallyOf(CountedLockId::Messages, true).End(LockTallyOf(CountedLockId::Messages, true).Begin() - 0.1004);   // the line's form, to the microsecond
    const std::string line = TakeLockWaitFields();
    CHECK(line.rfind(" mainwait=0/0.000 simwait=0/0.000 waitnamed=- contend=msg.main:1/0.", 0) == 0 && line.rfind('.') == line.size() - 4);
    CHECK(TakeLockWaitFields() == " mainwait=0/0.000 simwait=0/0.000 waitnamed=- contend=-");
}

struct Fake final : CityWorkerHooks {   // one tick, which keeps the city until it has seen the main thread wait (Count: at once)
    std::atomic<bool> go{false}, inTick{false}, seen{false};
    CountedLockId sees = CountedLockId::City;
    bool CanTick() override { return go; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        go = false;
        inTick = true;
        seen = sees == CountedLockId::Count || Until([this] { return Waits(sees, true) == 1; });
        return 1;
    }
    void Start(CountedLockId id) {   // the city is free: the tick has it when this returns
        sees = id;
        inTick = seen = false;
        go = true;
        citylock::Wake(CityLockData());
        CHECK(Until([this] { return inTick.load(); }));
    }
};

void City() {
    using enum CountedLockId;
    CityLockState& s = CityLockData();
    Fake fake;
    CityStartWorker(SimThreadMode::Normal, &fake);
    CHECK(Until([] { return Waits(City, false) == 1; }) && s.unnamedTakes == 1);   // the worker stands at the lock, which the main thread took by no name
    {
        CityReleaseWindow window;
        CHECK(Until([] { return Waits(City, false) == 0; }));   // it sleeps: no wait
        {
            const CityExclusive whole("dialog");
            citylock::Wake(s);
            CHECK(Until([] { return Waits(Exclusive, false) == 1; }) && Waits(City, false) == 0);
        }
        CHECK(Until([] { return Waits(Exclusive, false) == 0; }));
        CityAskTurn();   // a tick leaves the city free for a turn, and nobody comes
        fake.Start(Count);
        CHECK(Until([&] { return s.asked == 0; }) && Waits(City, false) == 1 && Until([] { return Waits(City, false) == 0; }));
        std::thread waker;
        {
            const auto lock = s.wakeMutex.Hold();
            waker = std::thread([&] { citylock::Wake(s); });
            CHECK(Until([] { return Waits(Wake, false) >= 1; }));
        }
        waker.join();
    }
    {
        CityReleaseWindow window;
        fake.Start(Script);
        window.WaitForDay(20000);
    }
    CHECK(fake.seen);
    TakeLockWaitFields();
    const CityLoop loop;
    const auto counted = [&](bool ordinary, bool cityUp, const std::function<void()>& body) {
        const std::uint64_t before = s.unnamedFrames;
        const NestScope nest;
        const CityFrameCheck check(ordinary, cityUp);
        body();
        CityEndFrame();
        check.Ends();
        return s.unnamedFrames - before;
    };
    const auto free = [] { CityBeginFrame(true, false); };
    const auto turn = [] { CHECK(Until([] { return CityBeginFrame(true, true); })); };
    CHECK(OwnsCityLock() && counted(true, true, free) == 0);   // the loop's first: the city is its caller's
    CHECK(!OwnsCityLock() && counted(true, true, free) == 0 && counted(true, true, turn) == 1);
    CHECK(counted(false, true, turn) == 0 && counted(true, false, turn) == 0);   // a dialog's or a verb's; no city
    { const CityExclusive whole("dialog"); CHECK(counted(true, true, [] {}) == 1); }   // a name that lasts over the frame
    std::optional<CityExclusive> stays;
    CHECK(counted(true, true, [&] { free(); stays.emplace("dialog"); }) == 1);
    CHECK(counted(true, true, [&] { stays.reset(); }) == 1);   // it had the city when it began
    // an ordinary wait, then a named one and a frame inside it, whose line has no waits: they are the outer one's
    TakeLockWaitFields();
    const std::uint64_t takes = s.unnamedTakes;
    std::string line;
    CHECK(counted(true, true, [&] {
        free();
        fake.Start(City);
        CityNeed(CityNeedReason::Store);
        CHECK(fake.seen);
        CityEndFrame();
        fake.Start(Exclusive);
        const CityExclusive whole("dialog");
        CHECK(fake.seen && counted(false, true, [&] { line = CityWaitFields(); }) == 0 && line.empty());
        line = CityWaitFields();
    }) == 1);
    CHECK(Has(line, " mainwait=1/") && Has(line, "excl.main:1/") && Has(line, (" unnamed=" + std::to_string(s.unnamedFrames - 1) + '/' + std::to_string(takes + 1)).c_str()));
}

void Lockstep() {   // both sides wait, and no wait is an ordinary one
    CityLockState& s = CityLockData();
    s.quit = false;
    s.parkDepth = 0;
    TakeLockWaitFields();
    Fake fake;
    fake.sees = CountedLockId::Lockstep;
    CityStartWorker(SimThreadMode::Lockstep, &fake);
    CHECK(Until([] { return Waits(CountedLockId::Lockstep, false) == 1; }));
    CHECK(CityLockstepTick(1, true) && fake.seen);
    CHECK(Has(TakeLockWaitFields(), " mainwait=0/0.000 simwait=0/0.000 waitnamed=lockstep.main:"));
}
}  // namespace

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // waits are counted with the log on only
    MarkMainThread();
    SmallLocks();
    City();
    CityShutdownRelease();
    Lockstep();
    CityShutdownRelease();
    if (failures == 0) std::printf("platform_waitprobe: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
