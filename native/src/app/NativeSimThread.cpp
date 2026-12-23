#include "app/NativeSimThread.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/NativeCity.h"
#include "app/NativeMods.h"
#include "app/ShownCity.h"
#include "gz/Win.h"
#include "gz/WinProc.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "platform/SimClock.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/ViewInputControl.h"

namespace native {

namespace {

// Every call is made with the city lock held (platform/CityLock.h's worker loop).
struct SimThreadHooks final : platform::CityWorkerHooks {
    std::uint32_t lastTickStart = 0;   // the simulator's clock (normal mode only: lockstep reads no clock of its own)
    bool ticked = false;

    bool CanTick() override {
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        return simulator && SimulatorServicesRegistered() && !simulator->IsHiddenPaused();
    }

    // The cadence rule: work due -> now; otherwise sleep until one tick period after the previous tick began, or the pace's next
    // day when that comes first (never an expired pace deadline while paused: NextPaceDueMs gives none then).
    double MsUntilTick() override {
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        if (!simulator || !ticked || simulator->WorkDue()) return 0.0;
        std::uint32_t pace = 0;
        const bool paceDue = simulator->NextPaceDueMs(pace);
        const std::uint32_t deadline = sc4::SimThreadWaitDeadline(lastTickStart, simulator->TickPeriodMs(), paceDue, pace);
        const std::int32_t left = static_cast<std::int32_t>(deadline - simulator->ClockMs());
        return left > 0 ? static_cast<double>(left) : 0.0;
    }

    std::uint32_t Tick(std::uint32_t number) override {
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        const std::uint32_t day = simulator ? simulator->GetSimDateNumber() : 0;
        if (simulator && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) {
            lastTickStart = simulator->ClockMs();
            ticked = true;
        }
        const double start = platform::PerfNowMs();
        TickSimulatorServices(number);
        g_shownCity.Publish();
        simulator = CitySimulatorObject();
        const std::uint32_t days = simulator ? simulator->GetSimDateNumber() - day : 0;
        if (platform::PerfLogOn() && simulator) {
            const platform::CityLockState& lock = platform::CityLockData();
            const sc4::cSC4Simulator::TickReport& r = simulator->LastTick();
            const double now = platform::PerfNowMs();
            platform::PerfNote("simthread tick: ms %.2f wait %.2f hold %.2f days %u budget %u end %s idle %u gaps %u/%u/%u/%u/%u/%u/%u/%u max %.2f seq %llu",
                               now - start, lock.workerWaitMs, now - lock.workerAcquiredAt, days, simulator->GetMaxMillisecondsPerTick(),
                               r.end == 'w' ? "wanted" : r.end == 'h' ? "hidden" : "budget", r.idleRounds, r.gaps[0], r.gaps[1], r.gaps[2],
                               r.gaps[3], r.gaps[4], r.gaps[5], r.gaps[6], r.gaps[7], r.gapMax,
                               static_cast<unsigned long long>(lock.acquisitions));
        }
        return days;
    }
};

// Windows, their procedures and the city view's tools: the main thread's, also while the simulation ticks.
bool IsWindowListener(cIGZMessageTarget2* target) {
    return dynamic_cast<cGZWin*>(target) || dynamic_cast<gz::cIGZWinProc*>(target) || dynamic_cast<sc4::cSC4ViewInputControl*>(target) ||
           dynamic_cast<ChangesWindows*>(target);
}

}  // namespace

void StartSimThread(bool rendererIsGL) {
    const bool modOn = BuiltinModOn("simthread");
    const char* lockstep = std::getenv("SC4_SIMTHREAD_LOCKSTEP");
    const bool lockstepWanted = lockstep && std::strcmp(lockstep, "1") == 0;
    const platform::SimThreadMode mode = platform::SimThreadModeFor(modOn, platform::FixedStep(), lockstepWanted, rendererIsGL);
    if (modOn) {
        if (mode == platform::SimThreadMode::Normal) std::printf("simthread: on\n");
        else if (mode == platform::SimThreadMode::Lockstep) std::printf("simthread: on (lockstep test mode)\n");
        else if (!rendererIsGL) std::printf("simthread: off (Vulkan renderer; the simulation thread runs with OpenGL only)\n");
        else std::printf("simthread: off (fixed step: the simulation ticks in the frame)\n");
    }
    if (auto* server = static_cast<cGZMessageServer2*>(SL::spMS2); server && mode == platform::SimThreadMode::Normal) server->HoldForWindows(&IsWindowListener);
    static SimThreadHooks hooks;
    platform::CityStartWorker(mode, &hooks);
}

}  // namespace native
