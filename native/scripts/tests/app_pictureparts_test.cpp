// The log's line of a long picture (app/PictureParts.h): which part took how long, what lies between the parts, and whether the thread ran or stood.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "app/PictureParts.h"

using native::PictureParts;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);
    PictureParts parts;
    CHECK(parts.Start({1000, 10, 50, 1}).empty());   // none before it
    parts.Part("plot", {1007, 16, 60, 1});
    parts.Part("uploads", {1008, 16.5, 61, 1});
    parts.Part("refresh", {1108, 16.75, 70, 1});
    parts.Part("uploads", {1109, 17, 71, 1});
    CHECK(parts.Start({1112, 18, 72, 3.5}) ==
          "long picture 112.0 ms (ran 8.0, all threads 22.0, wrote the log 2.5): refresh 100.0/0.2 plot 7.0/6.0 between 3.0/1.0 uploads 2.0/0.8");
    parts.Part("plot", {1161, 60, 200, 4});
    CHECK(parts.Start({1161.9, 60, 200, 4}).empty());   // not long, and nothing of the one before in it
    parts.Part("plot", {1212, 100, 300, 4});
    CHECK(parts.Start({1212.2, 100, 300, 4}) == "long picture 50.3 ms (ran 40.0, all threads 100.0, wrote the log 0.0): plot 50.1/40.0");
    parts.Presented();
    CHECK(!parts.Start({1300, 100, 300, 4}).empty());   // shown once, as every picture
    parts.Presented();
    parts.Presented();
    CHECK(parts.Start({1400, 100, 300, 4}).empty());   // a dialog's loop showed several
    CHECK(!parts.Start({1500, 100, 300, 4}).empty());

    // The machine's clocks. A thread that sleeps does not run; one that computes does, as far as the machine lets it (so no upper limit here).
    const auto before = PictureParts::Clocks::Now();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    const auto slept = PictureParts::Clocks::Now();
    CHECK(slept.wall - before.wall >= 59 && slept.own - before.own < 30);
    for (volatile unsigned n = 0; PictureParts::Clocks::Now().own - slept.own < 20;) n = n + 1;   // ends: it ran
    std::thread([] {
        const double end = PictureParts::Clocks::Now().own + 20;
        while (PictureParts::Clocks::Now().own < end) {}
    }).join();
    const auto ran = PictureParts::Clocks::Now();
    CHECK(ran.own - slept.own < ran.all - slept.all - 15);   // another thread's time is in all, not in this one's

    const double wrote = platform::PerfLogMs();
    for (int i = 0; i < 1000; ++i) platform::PerfNote("note");
    CHECK(platform::PerfLogMs() > wrote);
    std::printf(failures ? "%d FAILED\n" : "app_pictureparts: OK\n", failures);
    return failures != 0;
}
