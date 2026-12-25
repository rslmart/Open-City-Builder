// The city view's simulator: the hidden pause of a view that moves, and the speed buttons (sc4/View3DWin.h ISimulatorPauseSink).
#pragma once

#include <cstdint>
#include <functional>
#include <utility>

#include "app/HiddenPause.h"
#include "app/ShownCity.h"
#include "platform/ToolEvents.h"
#include "sc4/View3DWin.h"

namespace native {

sc4::cSC4View3DWin* CityView3DWin();   // app/NativeCitySystems.h

// SL::spSimulator as the view sees it (+0x238): the city's cSC4Simulator. The view's hidden pause is the simulator's HiddenPause
// (vslots 0x50 / 0x68), the speed buttons its Pause / Resume / SetSimSpeed.
class SimulatorView final : public sc4::ISimulatorPauseSink {
public:
    explicit SimulatorView(sc4::cSC4Simulator* (*simulator)()) : simulator_(simulator) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }   // static: the view's reference never frees it
    std::uint32_t Release() override { return 1; }
    void Pause() override { AskHiddenPause(simulator_, true); }
    void Resume() override { AskHiddenPause(simulator_, false); }
    int Speed() override { return speed_ >= 0 ? speed_ : g_shownCity.Now().speed; }
    bool IsPaused() override {
        if (paused_ >= 0) return paused_ != 0;
        const auto now = g_shownCity.Now();
        return !now.simulator || now.paused;
    }
    void UserPause() override {
        if (platform::OwnsCityLock()) { if (auto* s = simulator_()) s->Pause(); return; }
        Wish(paused_, 1, [](sc4::cSC4Simulator& s) { if (!s.IsPaused()) s.Pause(); });
    }
    void UserResume() override {
        if (platform::OwnsCityLock()) { if (auto* s = simulator_()) s->Resume(); return; }
        Wish(paused_, 0, [](sc4::cSC4Simulator& s) { if (s.IsPaused()) s.Resume(); });
    }
    void SetSpeed(int speed) override {
        if (platform::OwnsCityLock()) { if (auto* s = simulator_()) s->SetSimSpeed(speed); return; }
        Wish(speed_, speed, [speed](sc4::cSC4Simulator& s) { s.SetSimSpeed(speed); });
    }
    void Forget() { speed_ = paused_ = -1; ++wish_; }   // what is shown is the simulator's own again
private:
    // A click without the city (built-in mod "simthread"): the buttons show what it asks for at once, the simulation thread does it between two
    // ticks, and in the next frame they show what the simulator then has (an emergency refuses a change of the speed).
    void Wish(int& shown, int value, std::function<void(sc4::cSC4Simulator&)> call) {
        shown = value;
        platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = [this, wish = ++wish_, call = std::move(call)] {
            if (auto* s = simulator_()) call(*s);
            g_shownCity.Publish();
            platform::ToolReplyQueue().Make([this, wish] {
                if (wish != wish_) return;   // a later click
                Forget();
                if (sc4::cSC4View3DWin* view = CityView3DWin()) view->ShowSpeedAndPause();
            });
        }});
    }
    sc4::cSC4Simulator* (*const simulator_)();   // the city's; asked by who has the city
    int speed_ = -1, paused_ = -1;   // asked for and not done yet; main thread only
    std::uint32_t wish_ = 0;
};

}  // namespace native
