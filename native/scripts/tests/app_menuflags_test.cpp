// What the vehicle, day / night and signs menus show and change (app/MenuFlagsHost.h): the city's owner asks the city; the main thread without
// it (built-in mod "simthread") gets the published values, and its change is queued for the city.
#include <cstdio>

#include "app/MenuFlagsHost.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct City {
    bool indicator = false, signs = true;
    int timeMode = 0;
} g_city;
struct Seam {   // the slots of IView3DWinHost that it fills
    virtual ~Seam() = default;
    virtual bool CitySituationIndicatorVisible() = 0;
    virtual void SetCitySituationIndicatorVisible(bool visible) = 0;
    virtual int VisualTimeMode() = 0;
    virtual bool SignsAndLabelsVisible() = 0;
};
struct Flags final : native::MenuFlagsHost<Seam> {
    bool LiveIndicator() override { return g_city.indicator; }
    void SetLiveIndicator(bool visible) override { g_city.indicator = visible; }
    int LiveVisualTimeMode() override { return g_city.timeMode; }
    bool LiveSignsAndLabels() override { return g_city.signs; }
};
struct Worker final : platform::CityWorkerHooks {   // it takes none of the main thread's events: they stay until a turn
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void HandleToolEvents() override {
        if (platform::OnMainThread()) platform::ToolEventQueue().Drain([](const auto&) { return true; }, [](const platform::ToolEvent& e) { e.call(); });
    }
};
}  // namespace
native::ShownCity native::g_shownCity([](native::CityFigures& out) {
    out.situationIndicator = g_city.indicator;
    out.signsVisible = g_city.signs;
    out.visualTimeMode = g_city.timeMode;
});

int main() {
    platform::MarkMainThread();
    Flags flags;
    Worker worker;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &worker);
    g_city = {true, false, 2};
    native::g_shownCity.Publish();
    g_city = {false, true, 1};   // the city since then
    CHECK(!flags.CitySituationIndicatorVisible() && flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 1);
    {
        const platform::CityReleaseWindow free;
        CHECK(flags.CitySituationIndicatorVisible() && !flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 2);
        flags.SetCitySituationIndicatorVisible(true);
        CHECK(!g_city.indicator && !platform::ToolEventQueue().Empty());
    }
    worker.HandleToolEvents();
    CHECK(g_city.indicator);
    flags.SetCitySituationIndicatorVisible(false);   // with the city: at once
    CHECK(!g_city.indicator && platform::ToolEventQueue().Empty());
    platform::CityShutdownRelease();
    std::printf("%s\n", failures ? "FAILED" : "menu flags: all checks passed");
    return failures ? 1 : 0;
}
