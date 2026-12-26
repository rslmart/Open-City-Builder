// platform/HandOver.h and platform/WakeUp.h: what is pushed comes once and in its order, and who holds what both threads change makes nobody wait: the other's
// changes are made by it, right behind.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "held_look.h"
#include "platform/HandOver.h"
#include "platform/WakeUp.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
template <class Fn> void Elsewhere(Fn&& work) { std::thread(work).join(); }   // it comes back: so nothing there waited for this thread
struct Seen {
    std::vector<int> all;
};
}  // namespace

int main() {
    MarkMainThread();
    {
        HandOver<int> over;
        CHECK(over.Empty() && over.Take().empty());
        std::atomic<bool> done{false};
        std::thread other([&] {
            for (int i = 0; i < 100000; ++i) over.Push(i);
            done = true;
        });
        int next = 0;
        for (bool last = false; !last;) {
            last = done;
            for (const int i : over.Take()) CHECK(i == next++);
        }
        other.join();
        CHECK(next == 100000 && over.Empty());
        over.Push(1);   // not taken: it goes with it
    }
    {   // one side is put aside in the middle of it: the other goes on, sees its own changes, and loses none
        TwoSided<Seen> both;
        const auto add = [&](int i) { both.Do([i](Seen& seen, bool) { seen.all.push_back(i); }); };
        add(0);
        Elsewhere([&] { CHECK(both.See().all == std::vector<int>({0})); });
        CHECK(both.Try([&](Seen& seen) {
            Elsewhere([&] {
                CHECK(!both.Try([](Seen&) { CHECK(false); }));
                add(1);
                add(2);
                CHECK(both.Last().all == std::vector<int>({0, 1, 2}) && both.See().all == std::vector<int>({0, 1, 2}));
            });
            CHECK(seen.all == std::vector<int>({0}));
            seen.all.push_back(9);
        }));
        CHECK(both.See().all == std::vector<int>({0, 9, 1, 2}));
        Elsewhere([&] { CHECK(both.See().all == std::vector<int>({0, 9, 1, 2})); });
    }
    {   // both at once: every change is made once, in its side's order, and none stays behind
        TwoSided<Seen> both;
        constexpr int kEach = 2000;
        std::atomic<int> made{0};
        const auto side = [&](int from) {
            for (int i = 0; i < kEach; ++i) {
                both.Do([&made, n = from + i](Seen& seen, bool now) {
                    if (now) ++made;
                    if (seen.all.size() >= 32) seen.all.erase(seen.all.begin());   // (each look copies them)
                    seen.all.push_back(n);
                });
                CHECK(!both.Last().all.empty());
            }
        };
        std::vector<int> order[2];
        std::thread other(side, 1000000);
        side(0);
        other.join();
        CHECK(made == 2 * kEach);
        for (const int n : both.See().all) order[n >= 1000000].push_back(n);
        CHECK(both.See().all.back() % 1000000 == kEach - 1);
        for (const std::vector<int>& mine : order)
            for (std::size_t i = 1; i < mine.size(); ++i) CHECK(mine[i] == mine[i - 1] + 1);
    }
    {   // only the newest, and what nobody took comes back
        Newest<int> newest;
        auto next = std::make_unique<int>(1);
        CHECK(!newest.Take());
        newest.Put(next);
        CHECK(!next);
        next = std::make_unique<int>(2);
        newest.Put(next);
        CHECK(next && *next == 1);
        Elsewhere([&] { const auto taken = newest.Take(); CHECK(taken && *taken == 2 && !newest.Take()); });
        newest.Put(next);   // not taken: it goes with it
    }
    {   // a wake is not lost, whenever it comes: before the sleep, just as it begins or in it; and one that is forgotten ends no later sleep
        using Clock = std::chrono::steady_clock;
        const auto slept = [](WakeUp& wake, double ms) {
            const auto began = Clock::now();
            wake.Sleep(ms);
            return std::chrono::duration<double, std::milli>(Clock::now() - began).count();
        };
        WakeUp here, there;
        here.Wake(), here.Wake();
        CHECK(slept(here, -1) < 5000);
        here.Wake(), here.Wake();
        here.Forget();
        CHECK(slept(here, 20) >= 19 && slept(here, 0) < 1000);
        constexpr int kRounds = 20000;
        std::atomic<int> asked{0}, answered{0};
        int lost = 0;
        std::thread other([&] {
            for (int i = 1; i <= kRounds; ++i) {
                for (there.Forget(); asked < i; there.Forget()) there.Sleep(-1);
                answered = i;
                here.Wake();
            }
        });
        for (int i = 1; i <= kRounds; ++i) {
            asked = i;
            there.Wake();
            for (here.Forget(); answered < i; here.Forget()) lost += slept(here, 5000) >= 5000;   // as the simulation thread: it forgets, looks and sleeps
        }
        other.join();
        CHECK(lost == 0);
    }
    {   // Published: neither who looks nor who changes waits; a look keeps what it began with, whole; the old ones go, each once, when nobody looks
        static std::atomic<int> alive{0};
        struct Thing {
            Thing() { ++alive; }
            Thing(const Thing& other) : a(other.a), b(other.b) { ++alive; }
            ~Thing() { --alive; }
            int a = 0, b = 0;
        };
        {
            Published<Thing> thing;
            std::mutex mutex;
            const auto change = [&] {
                const std::lock_guard lock(mutex);
                thing.Change([](Thing& next) { ++next.a, ++next.b; });
            };
            const auto torn = [&] { return thing.Look([](const Thing& now) { return now.a != now.b; }); };
            CHECK(!torn() && alive == 1);
            change();
            CHECK(!torn() && alive == 1 && thing.Now().a == 1);   // one thread: the old one goes at once
            CHECK(thing.Look([&](const Thing& now) { change(); return now.a == 1 && thing.Now().a == 2; }) && alive == 2);   // a look that changes it
            try { thing.Look([](const Thing&) { throw 1; }); } catch (int) {}
            change();
            CHECK(alive == 1);
            CHECK(NobodyWaits(mutex, thing, [&] { CHECK(!torn()); }, [&] { for (int i = 0; i < 100; ++i) change(); CHECK(alive == 101); }));
            CHECK(thing.Now().a == 103 && alive == 1);
            std::atomic<bool> done{false};
            std::atomic<int> bad{0}, looks{0};
            std::vector<std::thread> lookers;
            for (int i = 0; i < 3; ++i) lookers.emplace_back([&] { while (!done) bad += torn(), ++looks; });
            for (int i = 0; i < 2000 || looks < 1000; ++i) change();
            done = true;
            for (auto& one : lookers) one.join();
            change();
            CHECK(bad == 0 && alive == 1);
        }
        CHECK(alive == 0);
    }
    std::printf(failures ? "%d failure(s)\n" : "ok\n", failures);
    return failures != 0;
}
