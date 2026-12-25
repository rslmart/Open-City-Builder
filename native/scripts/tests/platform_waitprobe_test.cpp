// The counted waits (platform/WaitProbe.h) on a mutex and for the city with the real simulation thread, seen while they go on: whoever is
// waited for goes on only when it has seen the other one's wait. And the count of frames that had the city (platform/CityLock.h), the log's
// records from two threads and the verb `stall`'s count of frames.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include <unistd.h>

#include "platform/CityLock.h"
#include "city_owner.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct platform::CountedLocksTest {
    static bool Free(LockTally& tally) {   // another thread would get the tally's lock now
        bool free = false;
        std::thread([&] {
            if ((free = tally.mutex_.try_lock())) tally.mutex_.unlock();
        }).join();
        return free;
    }
};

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
    LockTally tally;   // two at once, the older one comes last and ends first: what goes on is never shown shorter than it is
    const auto at = [](double ms) { return [ms] { return ms; }; };
    tally.Begin(105.0), tally.Begin(100.0), tally.End(100.0, 106.0);
    LockWait wait = tally.Take(at(107.0));
    CHECK(wait.count == 2 && wait.longestMs == 7.0);
    wait = tally.Take(at(108.0));
    CHECK(wait.count == 1 && wait.longestMs == 8.0);   // the younger one's 3 ms would be too short
    tally.End(105.0, 109.0);
    CHECK(tally.Take(at(110.0)).longestMs == 4.0 && tally.Take(at(111.0)).count == 0);
    std::atomic<bool> begun{false};   // the clock is read in the tally's lock: a wait that begins meanwhile is not in this line
    CHECK(tally.Take([&] {
        other = std::thread([&] { tally.Begin(120.0); begun = true; });
        CHECK(!CountedLocksTest::Free(tally) && !begun);
        return 112.0;
    }).count == 0);
    other.join();
    CHECK(tally.Take(at(121.0)).longestMs == 1.0);
    StallArm(StallAt::Draw, [] { CHECK(false); });
    StallDisarm(StallAt::Draw);
    StallPoint(StallAt::Draw);
    LockTally& messages = LockTallyOf(CountedLockId::Messages, true), &tools = LockTallyOf(CountedLockId::Tools, false);
    messages.End(messages.Begin(0.0), 0.1004), tools.End(tools.Begin(0.0), 0.10001);   // the line: nothing cut off, the rest rounded up
    CHECK(TakeLockWaitFields() == " mainwait=0/0.0000 simwait=0/0.0000 waitnamed=- contend=msg.main:1/0.1004,tools.sim:1/0.1001");
    CHECK(TakeLockWaitFields() == " mainwait=0/0.0000 simwait=0/0.0000 waitnamed=- contend=-");
}

// Two threads write notes at once: every record is in the file, whole and on its own line.
void Notes() {
    constexpr int kNotes = 3000;
    const std::string filler(300, 'x');
    std::atomic<int> here{0};
    const auto write = [&](char who) {
        for (++here; here < 2;) std::this_thread::yield();
        for (int i = 0; i < kNotes; ++i) PerfNote("note %c %04d %s end", who, i, filler.c_str());
    };
    std::thread other(write, 'b');
    write('a');
    other.join();
    std::ifstream log(std::getenv("SC4_PERFLOG"));
    std::string line;
    int next[2] = {}, broken = 0;
    while (std::getline(log, line)) {
        const std::size_t at = line.find("note ");
        if (at == std::string::npos && line.find('x') == std::string::npos && line.find(" end") == std::string::npos) continue;
        const char who = at == 12 && line.size() > at + 5 ? line[at + 5] : '?';
        if (who != 'a' && who != 'b') { ++broken; continue; }
        char record[400];
        std::snprintf(record, sizeof record, "note %c %04d %s end", who, next[who - 'a'], filler.c_str());
        if (line.compare(at, std::string::npos, record) == 0) ++next[who - 'a'];
        else ++broken;
    }
    CHECK(broken == 0 && next[0] == kNotes && next[1] == kNotes);
}

void StallScript() {
    StallFrames seen;
    seen.Add(false, false, 5.0);   // as it is
    seen.armed = true;
    seen.Add(false, false, 100.0);   // the stall has not begun: not one of either
    seen.Add(true, false, 20.0);
    seen.Add(true, true, 10.0);
    seen.Add(false, true, 30.0);   // the click's, after it is over
    CHECK(seen.frames[0] == 1 && seen.longest[0] == 5.0 && seen.frames[1] == 3 && seen.longest[1] == 30.0);
    CHECK(!StallRefusal("sim", 100, false, false) && !StallRefusal("draw", 100, false, false) && !StallRefusal("sim", 100, true, false));
    CHECK(Has(StallRefusal("draw", 100, true, false), "stall draw takes no click"));
    CHECK(StallRefusal("sim", 100, true, true) && StallRefusal("sim", 0, false, false) && StallRefusal("both", 100, false, false));
}

struct Fake final : CityWorkerHooks {   // one tick, which keeps the city until it has seen the main thread wait, and standsMs more
    std::atomic<bool> go{false}, inTick{false}, seen{false};
    CountedLockId sees = CountedLockId::City;
    int standsMs = 0;
    bool CanTick() override { return go; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        go = false;
        inTick = true;
        seen = Until([this] { return Waits(sees, true) == 1; });
        std::this_thread::sleep_for(std::chrono::milliseconds(standsMs));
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
    const auto counted = [&](bool ordinary, const std::function<void()>& body) {
        const std::uint64_t before = s.unnamedFrames;
        const NestScope nest;
        const CityFrameCheck check(ordinary);
        body();
        CityEndFrame();
        check.Ends();
        return s.unnamedFrames - before;
    };
    CityStartWorker(SimThreadMode::Normal, &fake, false);
    CHECK(Until([] { return Waits(Exclusive, false) == 1; }));   // the worker stands at the lock, which the main thread has as there is no city
    {   // that is a name, and so is a load until its hand-over: no take of these is counted. A frame that has the loaded city is, and one after
        // the hand-over is not, nor the one that the city was loaded and handed over in
        const CityLoop loop;
        const auto stays = [&] { return counted(true, [] { CHECK(CityBeginFrame(true)); }) == 0 && OwnsCityLock() && CityWaitId(s) == Exclusive; };
        CHECK(stays());
        for (int i = 0; i < 2; ++i) {
            const auto load = [] { const CityExclusive whole("load"); SetCityUp(true); };
            const auto gives = [] { CHECK(CityHandOver([] {})); };
            if (i == 0) {
                load();
                CHECK(counted(true, [] { CHECK(CityBeginFrame(true)); }) == 1 && OwnsCityLock() && CityWaitId(s) == Exclusive);
                const NestScope nest;
                gives();
            } else {
                CHECK(counted(true, [&] { CHECK(CityBeginFrame(false)); load(); gives(); }) == 0);
            }
            CHECK(!OwnsCityLock() && counted(true, [] { CHECK(!CityBeginFrame(true)); }) == 0);
            if (i == 0) { const CityExclusive leave("leave"); SetCityUp(false); }
            CHECK(i == 1 || stays());
        }
        CHECK(s.mainTakes == 2 && s.unnamedTakes == 0 && Waits(City, false) == 0);
    }
    CHECK(CityWaitId(s) == City && s.unnamedTakes == 1);   // the loop's end takes it by no name
    {
        CityReleaseWindow window;
        CHECK(Until([] { return Waits(City, false) == 0; }));   // it sleeps: no wait
        {
            const CityExclusive whole("dialog");
            citylock::Wake(s);
            CHECK(Until([] { return Waits(Exclusive, false) == 1; }) && Waits(City, false) == 0);
        }
        CHECK(Until([] { return Waits(Exclusive, false) == 0; }));
    }
    // the label of the hold follows a named scope where this thread has the city already, and is afterwards what it was
    CHECK(CityWaitId(s) == City);
    {
        const CityExclusive whole("save");
        { const CityExclusive inner("dialog"); }
        CHECK(CityWaitId(s) == Exclusive);
    }
    CHECK(CityWaitId(s) == City);
    {   // the wake mutex counts when a sleep ends and takes it again: the day wait, woken by one who keeps the mutex until that is seen
        CityReleaseWindow window;
        std::atomic<bool> seen{false};
        std::thread waker([&] {
            Until([] { return Waits(Script, true) == 1; });   // the day wait has begun: the mutex is free once it sleeps
            const std::lock_guard lock(s.wakeMutex);
            ++s.days;
            s.progress.notify_all();
            seen = Until([] { return Waits(Wake, true) == 1; });
        });
        window.WaitForDay(20000);
        waker.join();
        CHECK(seen);
    }
    {
        CityReleaseWindow window;
        fake.Start(Script);
        window.WaitForDay(20000);
    }
    CHECK(fake.seen);
    TakeLockWaitFields();
    std::optional<CityLoop> loop(std::in_place);
    const auto free = [] { CityBeginFrame(true); };
    const auto turn = [] { CHECK(CityTurn()); };
    CHECK(OwnsCityLock() && counted(true, free) == 1);   // the loop's first too: it began with the city
    CHECK(!OwnsCityLock() && counted(true, free) == 0 && counted(true, turn) == 1);
    CHECK(counted(false, turn) == 0);   // a dialog's or a verb's
    { const CityExclusive whole("dialog"); CHECK(counted(true, [] {}) == 1); }   // a name that lasts over the frame
    CHECK(counted(true, [] { const CityExclusive whole("dialog"); }) == 1);   // ... or only in between, by a name
    // an ordinary wait, then a named one and a frame inside it, whose line has no waits: they are the outer one's
    TakeLockWaitFields();
    const std::uint64_t takes = s.unnamedTakes;
    std::string line;
    CHECK(counted(true, [&] {
        free();
        fake.Start(City);
        CityNeed(CityNeedReason::Store);
        CHECK(fake.seen);
        CityEndFrame();
        fake.Start(Exclusive);
        const CityExclusive whole("dialog");
        CHECK(fake.seen && counted(false, [&] { line = CityWaitFields(); }) == 0 && line.empty());
        line = CityWaitFields();
    }) == 1);
    CHECK(Has(line, " mainwait=1/") && Has(line, "excl.main:1/") && Has(line, (" unnamed=" + std::to_string(s.unnamedFrames - 1) + '/' + std::to_string(takes + 1)).c_str()));
    // the log gives a named take's wait for the city and its hold apart
    fake.standsMs = 100;
    fake.Start(Exclusive);
    { const CityExclusive apart("apart"); }
    fake.standsMs = 0;
    {
        std::ifstream log(std::getenv("SC4_PERFLOG"));
        double wait = -1, hold = -1;
        for (std::string note; std::getline(log, note);)
            if (const std::size_t at = note.find("excl=apart "); at != std::string::npos) std::sscanf(note.c_str() + at, "excl=apart wait=%lf ms=%lf", &wait, &hold);
        CHECK(wait >= 99 && hold >= 0 && hold < 50);
    }
    // the game ends: the loop's end waits for a tick, the simulation thread for the main thread, which then waits for its end
    const std::uint64_t unnamed = s.unnamedTakes;
    fake.Start(Quit);
    TakeLockWaitFields();   // the last frame's line
    CityGameEnds();
    loop.reset();
    CHECK(fake.seen && OwnsCityLock() && s.unnamedTakes == unnamed && Until([] { return Waits(Quit, false) == 1; }));
    LockTally& tools = LockTallyOf(Tools, true);
    tools.End(tools.Begin(0.0), 2.0);   // since the last frame's line
    CityShutdownRelease();
    std::ifstream log(std::getenv("SC4_PERFLOG"));
    std::string last;
    while (std::getline(log, line)) last = line;
    CHECK(Has(last, "  end mainwait=0/0.0000 simwait=0/0.0000 waitnamed=quit.main:2/") && Has(last, ",quit.sim:1/") && Has(last, " contend=tools.main:1/2.0000"));
    CHECK(Has(last, (" unnamed=" + std::to_string(s.unnamedFrames) + '/' + std::to_string(unnamed)).c_str()));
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
    CHECK(Has(TakeLockWaitFields(), " mainwait=0/0.0000 simwait=0/0.0000 waitnamed=lockstep.main:"));
}
}  // namespace

int main() {
    const std::string log = (std::filesystem::temp_directory_path() / ("ocb-waitprobe-" + std::to_string(getpid()) + ".log")).string();
    setenv("SC4_PERFLOG", log.c_str(), 1);   // waits are counted with the log on only
    MarkMainThread();
    SmallLocks();
    Notes();
    StallScript();
    City();
    Lockstep();
    CityShutdownRelease();
    std::remove(log.c_str());
    if (failures == 0) std::printf("platform_waitprobe: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
