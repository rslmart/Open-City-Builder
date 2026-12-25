#include "app/NativeCheetahSpeed.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "app/NativeCity.h"
#include "app/NativeMods.h"
#include "app/ShownCity.h"
#include "gz/WinHTML.h"
#include "rz/cRZString.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "platform/ToolEvents.h"

namespace native {
namespace {

constexpr std::uint32_t kMsgCityInitDone = 0x26d31ec1, kMsgDay = 0x66956814;

class CheetahTarget final : public cIGZMessageTarget2, public platform::MainSide, public platform::ListenerNeeds {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    Need Needs(cIGZMessage2*) const override { return Need::Free; }   // it shows published figures; a step of the pace is the city's
    bool DoMessage(cIGZMessage2* message) override {
        const std::uint32_t type = message->GetType();
        // the toolbar is patched when a city opens, so the mod's state is taken then too and holds until the next city
        if (type == kMsgCityInitDone) modOn_ = BuiltinModOn("fastcheetah");
        if (!modOn_) return true;
        if (type == kMsgDay) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch());
            double measured = 0;
            if (!rate_.OnDay(static_cast<cIGZMessage2Standard*>(message)->GetData1(), static_cast<std::uint32_t>(now.count()), measured)) return true;
            measured_ = measured;
        } else {
            if (type == kMsgCityInitDone) {
                auto* view = dynamic_cast<sc4::cSC4View3DWin*>(SL::spView3DWin);
                if (cIGZWinKeyAccelerator* keys = view ? view->GetKeyAccelerator() : nullptr) {
                    keys->RegisterAccelerator(kKeyCheetahFaster, kCommandCheetahFaster);
                    keys->RegisterAccelerator(kKeyCheetahSlower, kCommandCheetahSlower);
                }
                shown_.clear();
                position_ = -1;
            } else if (type == kCommandCheetahFaster || type == kCommandCheetahSlower) {
                const int step = type == kCommandCheetahFaster ? 1 : -1;
                if (platform::OwnsCityLock()) StepSelector(CitySimulatorObject(), step);
                else platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [step] {
                    if (StepSelector(CitySimulatorObject(), step)) g_shownCity.Publish();
                }});
            }
            // a new pace starts a new measurement; a hidden pause (a menu, a scroll) keeps the last figure meanwhile
            rate_.Reset();
        }
        const CityFigures city = g_shownCity.Take();
        if (type == kMsgDay && city.paceMs) measured_ = std::min(measured_, 2000.0 / city.paceMs);   // never above what the set pace allows (delivery jitter)
        ShowReadout(city);
        return true;
    }

private:
    void ShowReadout(const CityFigures& city) {
        const platform::ShowScope shown(true);
        if (!city.simulator) return;
        const int position = SelectorPosition(city.paused, city.speed, city.cheetahFactor);
        if (position != position_) {   // another position (or a city just opened): no figure until it has been measured
            position_ = position;
            measured_ = kSelectorNotMeasured;
            rate_.Reset();
        }
        const std::string caption = SelectorCaption(position, measured_);
        if (caption == shown_) return;
        shown_ = caption;
        auto* view = dynamic_cast<sc4::cSC4View3DWin*>(SL::spView3DWin);
        cIGZWin* panel = view ? view->PanelWindow() : nullptr;
        // the texts are in the inset (absent in a tutorial)
        cIGZWin* readout = panel ? panel->GetChildWindowFromIDRecursive(kSelectorReadoutId) : nullptr;
        cIGZWin* bracket = panel ? panel->GetChildWindowFromIDRecursive(kSelectorMeasuredId) : nullptr;
        if (readout) readout->SetCaption(cRZString(SelectorSetCaption(position).c_str()));
        if (bracket) bracket->SetCaption(cRZString(SelectorMeasuredCaption(position, measured_).c_str()));
        if (std::getenv("SC4_SIMDEBUG"))
            std::fprintf(stderr, "speed selector: position %d \"%s\" (speed %d, cheetah x%d, %u ms per day, readout %s)\n", position,
                         caption.c_str(), city.speed, city.cheetahFactor, city.paceMs,
                         readout ? "shown" : "absent");
    }

    SelectorRate rate_;
    double measured_ = kSelectorNotMeasured;
    int position_ = -1;
    bool modOn_ = false;   // the mod's state when the city opened
    std::string shown_;
} g_cheetahTarget;

}  // namespace

void InstallCheetahSpeed() {
    if (!SL::spMS2) return;
    for (std::uint32_t type : {kMsgCityInitDone, kCommandCheetahFaster, kCommandCheetahSlower, kMsgDay, sc4::kMessageSimSpeedChanged,
                               sc4::kMessagePauseChanged, sc4::kMessageHiddenPauseChanged})
        SL::spMS2->AddNotification(&g_cheetahTarget, type);
}

}  // namespace native
