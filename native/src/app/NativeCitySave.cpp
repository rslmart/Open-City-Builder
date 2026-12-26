#include "app/NativeCitySave.h"

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "app/NativeBoot.h"
#include "app/SaveBeside.h"
#include "app/SimulatorView.h"
#include "platform/PerfLog.h"

namespace native {

namespace {
struct Wish {
    bool announce = false, alternate = false;
    std::shared_ptr<sc4::CityAside> next = std::make_shared<sc4::CityAside>();   // the save's until it is written
};
SaveBeside gBeside;
std::optional<Wish> gWish, gAgain;   // on its way; asked for meanwhile
bool gWorked = false;

// It is written: it becomes the city's file, and the player is told. The simulation stands while that dialog is open.
void Finish(const Wish& wish, const SaveBeside::Written& written) {
    const platform::CityLockState& lock = platform::CityLockData();
    const double waited = lock.mainWaitAllMs;
    const platform::CityExclusive whole("save");
    const double began = platform::PerfNowMs();
    gWorked = BootApplication()->PutCityInPlace(*wish.next);
    platform::PerfNote("city save: written by the simulation thread in %.1f ms, put in its place in %.1f ms, the main thread waited %.1f ms", written.ms,
                       platform::PerfNowMs() - began, written.waited + lock.mainWaitAllMs - waited);
    if (wish.announce || !gWorked) BootApplication()->TellSaved(gWorked);
}

// cSC4App's: the city goes, or a newer save of the player's begins, which holds all that this one would.
bool PlayersSave(bool closes) {
    if (!gWish) return false;
    const platform::CityExclusive whole("save");   // one that is being written is waited for ...
    gBeside.Wait();   // ... and one that is being packed: never two of them for one file
    Wish wish = *std::exchange(gWish, std::nullopt);
    const std::optional<Wish> again = std::exchange(gAgain, std::nullopt);
    if (const auto written = gBeside.Take()) {   // it is whole: it takes its place, whatever becomes of the one behind it
        const bool last = closes && !again;
        Wish first = wish;
        first.announce = wish.announce && last;   // else one message for both, but for a failure
        Finish(first, *written);
        if (last) return false;
    } else gBeside.Cancel();
    wish.announce = wish.announce || (again && again->announce);
    if (closes) gWorked = BootApplication()->RequestSaveCity(wish.announce, wish.alternate && (!again || again->alternate));
    return wish.announce;
}
}  // namespace

bool SavesBeside() {
    const cSC4App* const app = BootApplication();
    return app && platform::CityRunsAlone() && !g_shownCity.Now().saveDisabled;
}

void SavePlayersCity(bool announce, bool alternate) {
    cSC4App* const app = BootApplication();
    if (!app) return;
    if (gWish) {
        if (gAgain) announce = announce || gAgain->announce, alternate = alternate && gAgain->alternate;
        gAgain = Wish{.announce = announce, .alternate = alternate};
        return;
    }
    if (SavesBeside()) {
        app->CityHooks().playersSave = PlayersSave;
        gWish = Wish{.announce = announce, .alternate = alternate};
        // An alternate save keeps the pictures of the city's file. A first one has none to keep: it gets the stock one, and they are drawn when the city goes.
        const auto pictures = alternate && app->CityFileHasPictures() ? sc4::SavePictures::Alternate : sc4::SavePictures::AllOfFile;
        gBeside.Ask({.write = [app, pictures, next = gWish->next]() -> SaveBeside::Rest {   // that it failed shows in `next`
            std::function<bool()> rest;
            app->WriteCityAside(pictures, *next, rest);
            if (!rest) return {};
            return [rest = std::move(rest)] { return rest() ? "" : "the city"; };
        }});
        return;
    }
    const double began = platform::PerfNowMs();
    gWorked = app->RequestSaveCity(announce, alternate);
    if (platform::CityRunsAlone()) platform::PerfNote("city save: by the main thread in %.1f ms", platform::PerfNowMs() - began);
}

bool PlayersSaveWaits() { return gWish.has_value(); }
bool PlayersSaveWorked() { return gWorked; }

void TickPlayersSave() {
    // Its message opens no dialog under a drag or in another dialog's frame, so it is put in its place behind them too.
    if (!gWish || platform::CityLockData().asking || platform::OwnsCityLock() || platform::ToolEventQueue().dialogWaits) return;
    const auto written = gBeside.Take();
    if (gBeside.OnItsWay()) return;
    const Wish wish = *std::exchange(gWish, std::nullopt);
    std::optional<Wish> again = std::exchange(gAgain, std::nullopt);
    if (written) Finish(wish, *written);
    else again = Wish{.announce = wish.announce || (again && again->announce), .alternate = wish.alternate && (!again || again->alternate)};   // it could not be saved then
    if (again) SavePlayersCity(again->announce, again->alternate);
}

}  // namespace native
