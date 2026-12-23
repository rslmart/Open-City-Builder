// platform/RefreshWait: an early frame waits for the display's next refresh, a late one does not wait, and a display that stops
// refreshing (screen off) does not stop the game.
#include <cstdio>
#include <thread>
#include <unistd.h>

#include "platform/RefreshWait.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    alarm(60);   // a wait without a limit ends the test, not the suite
    platform::RefreshWait refresh;

    refresh.Tick();   // late: refreshes passed while the frame was drawn
    refresh.Tick();
    CHECK(refresh.Next(0ms));
    CHECK(!refresh.Next(0ms));   // the two count once

    std::thread display([&] { std::this_thread::sleep_for(50ms); refresh.Tick(); });
    CHECK(refresh.Next(30s));   // early: until the next refresh
    display.join();

    const auto start = Clock::now();
    CHECK(!refresh.Next(100ms));   // the display stopped: the wait ends, and not at once (no busy loop)
    CHECK(Clock::now() - start >= 90ms);

    refresh.Tick();   // the display came back
    CHECK(refresh.Next(0ms));

    std::printf(failures ? "%d FAILED\n" : "platform_refreshwait: OK\n", failures);
    return failures != 0;
}
