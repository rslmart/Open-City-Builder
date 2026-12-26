#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

#include "platform/CityDialog.h"
#include "sc4/SmallWinProcs.h"
#include "city_owner.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
struct Sim final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 1.0; }
    std::uint32_t Tick(std::uint32_t) override { return 1; }
    void HandleToolEvents() override { platform::ToolEventQueue().DrainCalls(); }
};

// Without the city (built-in mod "simthread") the options bar's buttons take it themselves, each by its name; the photo's opens a frame alone.
void TestWithoutCity(const std::string& log) {
    platform::MarkMainThread();
    Sim sim;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &sim);
    int with = 0, runs = 0;
    GetPanelServices().executeCommand = [&](std::uint32_t) { ++runs, with += platform::OwnsCityLock(); };
    {
        cSC4PanelUIWinProc panel;
        const WithoutCity free;
        for (const std::uint32_t button : {0x26c10a3du, 0x26c10a3eu, 0x8a1da655u, 0xca1da670u, 0xc98f4f48u}) {
            cGZMessage m{kGZMsgCommand, 0x287259f6, button, 0};
            CHECK(panel.HearsFree(m) && panel.DoWinProcMessage(nullptr, m) && !platform::OwnsCityLock());
        }
    }
    CHECK(runs == 5 && with == 4);
    platform::PerfLogWrite();
    std::ifstream in(log);
    std::string names;
    for (std::string word; in >> word;)
        if (word.starts_with("excl=")) names += word + " ";
    CHECK(names == "excl=save excl=quit excl=photo excl=leave ");
    platform::CityShutdownRelease();
}
}  // namespace

int main() {
    const std::string log = (std::filesystem::temp_directory_path() / "sc4_smallwinprocs.log").string();
    setenv("SC4_PERFLOG", log.c_str(), 1);
    std::uint32_t last = 0;
    bool view = true;
    PanelServices& s = GetPanelServices();
    CHECK(s.nowMs);                                                 // the clock exists before any screen's host runs
    s.hasView3D = [&] { return view; };
    s.executeCommand = [&](std::uint32_t c) { last = c; };
    cSC4PanelUIWinProc panel;
    cGZMessage m; m.type = kGZMsgCommand; m.param1 = 0x287259f6; m.param2 = 0x26c10a3e;
    CHECK(panel.DoWinProcMessage(nullptr, m) && last == 0x6a935e3c);
    m.param2 = 0xc98f4f48;
    CHECK(panel.DoWinProcMessage(nullptr, m) && last == 0x6a935e39);
    last = 0; m.param2 = 0x1;
    CHECK(!panel.DoWinProcMessage(nullptr, m) && last == 0);
    view = false; m.param2 = 0x8a1da655;
    CHECK(!panel.DoWinProcMessage(nullptr, m) && last == 0);        // no 3D view: nothing happens
    m.param1 = 0x77; view = true;
    CHECK(!panel.DoWinProcMessage(nullptr, m));
    void* iface = nullptr;
    CHECK(panel.QueryInterface(0x22e85d8e, &iface));
    cSC4RegionSignpostAnimatorWinProc signpost;
    cGZMessage tick; tick.type = kMessageSignpostTick;
    CHECK(!signpost.DoWinProcMessage(nullptr, tick));              // no child: nothing to move
    view = true;
    TestWithoutCity(log);
    std::filesystem::remove(log);
    if (failures == 0) std::puts("sc4_smallwinprocs: all passed");
    return failures ? 1 : 0;
}
