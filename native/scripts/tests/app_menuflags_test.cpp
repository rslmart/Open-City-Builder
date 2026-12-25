// What the vehicle, day / night and signs menus show and the panel buttons ask (app/MenuFlagsHost.h): the city's owner asks the city; the main thread without
// it (built-in mod "simthread") gets the published values.
#include <cstdio>

#include "app/MenuFlagsHost.h"
#include "city_owner.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct City {
    bool indicator = false, signs = true, established = false;
    int timeMode = 0;
} g_city;
struct Seam {   // the slots of IView3DWinHost that it fills
    virtual ~Seam() = default;
    virtual bool CitySituationIndicatorVisible() = 0;
    virtual int VisualTimeMode() = 0;
    virtual bool SignsAndLabelsVisible() = 0;
    virtual bool CanInvokeZoningTool() = 0;
};
struct Flags final : native::MenuFlagsHost<Seam> {
    bool LiveIndicator() override { return g_city.indicator; }
    int LiveVisualTimeMode() override { return g_city.timeMode; }
    bool LiveSignsAndLabels() override { return g_city.signs; }
    bool LiveEstablished() override { return g_city.established; }
};
struct Worker final : platform::CityWorkerHooks {
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
};
}  // namespace
native::ShownCity native::g_shownCity([](native::CityFigures& out) {
    out.situationIndicator = g_city.indicator;
    out.signsVisible = g_city.signs;
    out.visualTimeMode = g_city.timeMode;
    out.established = g_city.established;
});

int main() {
    platform::MarkMainThread();
    Flags flags;
    Worker worker;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &worker);
    g_city = {true, false, true, 2};
    native::g_shownCity.Publish();
    g_city = {false, true, false, 1};   // the city since then
    CHECK(!flags.CitySituationIndicatorVisible() && flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 1 && !flags.CanInvokeZoningTool());
    {
        const WithoutCity free;
        CHECK(flags.CitySituationIndicatorVisible() && !flags.SignsAndLabelsVisible() && flags.VisualTimeMode() == 2 && flags.CanInvokeZoningTool());
    }
    platform::CityShutdownRelease();
    std::printf("%s\n", failures ? "FAILED" : "menu flags: all checks passed");
    return failures ? 1 : 0;
}
