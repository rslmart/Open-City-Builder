// What a paint does not do itself (app/CityInbox.h, platform/Painting.h): the painting mark and a dialog opened by a paint, the calls
// that wait for the city's next turn, and the list of places that reach the city from a paint.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "app/CityInbox.h"
#include "app/NativeWinMgr.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct IdleHooks final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
};
}  // namespace

int main() {
    setenv("SC4_PAINTCHECK", "1", 1);
    platform::MarkMainThread();
    {   // a dialog opened by a paint: its frames do not paint, and the paint goes on when it ends
        native::WinMgr windows;
        int frames = 0;
        windows.modalPump = [&] {
            CHECK(!platform::Painting());
            ++frames;
            windows.PostWinMessage(gz::kWinMgrMsgEndModal, 0, 7, 0);
        };
        const platform::PaintScope painting(true);
        CHECK(windows.RunModalLoop(nullptr, nullptr, 0, 0) == 7 && frames == 1 && platform::Painting());
    }
    CHECK(!platform::Painting());

    std::string done;
    int paused = 0;
    const auto paint = [&](const char* name) {   // what a paint asks for, then a pause and its end
        const platform::PaintScope painting(true);
        native::AskCity([&, view = std::string(name)] {
            CHECK(!platform::Painting());
            done += view;
            native::AskCity([&] { done += '.'; });   // asked by a call: made inside it
        });
        native::AskCity([&] { ++paused; });
        native::AskCity([&] { --paused; done += paused ? '!' : '-'; });
    };
    paint("a");   // the mod off: made where it is asked
    CHECK(done == "a.-" && native::g_cityInbox.Waiting() == 0);
    IdleHooks hooks;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
    done.clear();
    paint("b");
    paint("c");
    CHECK(done.empty() && paused == 0);
    native::AskCity([&] { done += 'd'; });   // not from a paint: at once, after what waits
    CHECK(done == "b.-c.-d");
    paint("e");
    native::g_cityInbox.Drop();   // the city goes with its pause count: nothing is made, nothing stays paused
    native::g_cityInbox.Run();
    CHECK(done == "b.-c.-d" && paused == 0);

    {   // the check names a place once
        const platform::PaintScope painting(true);
        bool first = false, again = true;
        for (int i = 0; i < 2; ++i) (i ? again : first) = platform::NotePaintRead("the test's city");
        CHECK(first && !again);
    }
    platform::CityShutdownRelease();

    if (!failures) std::printf("city inbox: ok\n");
    return failures != 0;
}
