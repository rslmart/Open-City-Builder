#include "app/NativeCityView.h"
#include "app/NativeSimThread.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "app/NativeAnimationTicks.h"
#include "app/NativeAudioDirector.h"
#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeCitySystems.h"
#include "app/NativeEffects.h"
#include "app/NativeGroundScene.h"
#include "app/NativeInput.h"
#include "app/NativeLighting.h"
#include "app/NativeModelMaker.h"
#include "app/NativeMods.h"
#include "app/NativeSceneTextures.h"
#include "app/CameraMail.h"
#include "app/ScriptView.h"
#include "app/NativeZoneTool.h"
#include "app/ShownCity.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "platform/PerfLog.h"
#include "platform/SimClock.h"
#include "platform/ToolEvents.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/App.h"
#include "sc4/ModelMaker.h"
#include "sc4/Render3D.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ShownAdvice.h"
#include "sc4/Simulator.h"
#include "sc4/View3DWin.h"

namespace native {

sc4::cSC4AnimationTickManager::Longest LongestAnimationTick();   // app/NativeAnimationTicks.cpp

namespace {

// The step ticks the city's objects. The windows are ticked in the main thread's frames (TickWindows), without the city.
bool TickedInFrames(cIGZMessageTarget2* target) {
    if (!IsMainSide(target)) return false;
#if defined(OCB_THREADCHECK)
    if (!dynamic_cast<platform::TicksWithoutCity*>(target)) platform::ThreadCheckFail("an animated window that nobody ticks (platform/MainSide.h, TicksWithoutCity)");
#endif
    return true;
}

// Every call is made with the city lock held (platform/CityLock.h's worker loop).
struct SimThreadHooks final : platform::CityWorkerHooks {
    std::uint32_t lastTickStart = 0;   // the simulator's clock (normal mode only: lockstep reads no clock of its own)
    bool ticked = false;
    double lastStep = 0;
    void (*cityServices)() = nullptr;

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

    bool Behind() override { return CanTick() && CitySimulatorObject()->WorkDue(); }

    // Today's pump of a frame, here: at once to the city, what is for the windows waits.
    void Pump() {
        if (cSC4App* app = BootApplication()) app->RunMessageServer2Pump(0, 64, 4);
        if (SL::spMS2) SL::spMS2->OnTick(16);   // posted to one target
    }

    // First what the first picture of a view left out: behind that picture, ahead of the ticks (cSC43DRender::SendRest). Then
    // the model loader's slice, cut into pieces (sc4/ModelBackgroundLoader.h), then the walk for a changed view filter
    // (sc4/ModelMaker.h): between two of its pieces a tick that is due goes first. After a turn the walk that takes the old models goes ahead of
    // the loader, but for the slice that the turn's picture waits for; so does a changed filter's, until the view has it (HoldsPicture).
    // A pass of the loader that has only come due does not follow another before a tick that is due: with a slice as long as the
    // load thread's sleep the loader would else have the thread until the load is over. Not where the worker counts that itself (CityPace::lends).
    bool walked = false, passed = false;   // since the last tick
    bool loads = false;                    // HasWork's choice for Work: a tick may come due between the two
    bool LoaderHasWork() {
        return NativeModelLoaderPiecesWaiting() && !(passed && !platform::CityLockData().pace.lends && NativeModelLoaderMsUntilPass() == 0.0 && CanTick() && MsUntilTick() <= 0.0);
    }
    bool rests = false;                    // ... too
    bool HasWork() override {
        rests = CityRenderer() && CityRenderer()->RestWaits();
        if (rests) return true;
        const sc4::cSC4ModelMaker* maker = CityModelMaker();
        const bool first = maker && (maker->TurnWaits() || maker->ViewFilterWaits()), holds = NativeModelLoaderHoldsPicture();
        loads = (!first || holds) && LoaderHasWork();
        return loads || (maker && maker->FilterWalkWaiting() && !(first && holds) && !(walked && CanTick() && MsUntilTick() <= 0.0));
    }
    double MsUntilWork() override { return NativeModelLoaderMsUntilPass(); }
    void Work() override {
        if (rests) return CityRenderer()->SendRest(5.0);
        if (loads) {
            passed = passed || NativeModelLoaderMsUntilPass() == 0.0;
            return NativeModelLoaderPiece();
        }
        walked = true;
        if (CityModelMaker()->FilterWalkPiece(20.0, WalkReach()) && CityRenderer()) CityRenderer()->ForceFullRedraw();   // as when the walk was one
    }
    static int WalkReach() {
        constexpr int kTowers = 20;   // cells: one that stands below the view may reach into it
        return CityRenderer() ? CityRenderer()->PictureReach() + kTowers : 0;
    }
    // A picture now would show a load's first slice, or a changed view filter, half made: the one from before stays.
    static bool HoldsPicture() { return NativeModelLoaderHoldsPicture() || (CityModelMaker() && CityModelMaker()->ViewFilterWaits()); }
    bool HoldsSteps() override { return HoldsPicture(); }

    void Step() override {
        const double start = platform::PerfNowMs();
        TakeCameraMail();
        if (sc4::cSC43DRender* render = CityRenderer()) render->TakeViewMail();
        const double mailed = platform::PerfNowMs();
        PumpStepTicks(static_cast<int>(std::clamp(start - std::exchange(lastStep, start), 1.0, platform::kStepMaxMs)));
        if (const double ms = platform::PerfNowMs() - mailed; ms > 0.05 && platform::PerfLogOn()) platform::PerfNote("stepwork ms=%.2f", ms);
        TickLighting();
        const double lit = platform::PerfNowMs();
        TickAnimation(&TickedInFrames);
        const double animated = platform::PerfNowMs();
        TickAudio();
        cityServices();
        const double heard = platform::PerfNowMs();
        Pump();
        NativeModelLoaderFinishCell();   // the model maker's animation tick (above) may have cut one: without its rest this step would show nothing
        const double pumped = platform::PerfNowMs();
        RecordEffects();
        const double moved = platform::PerfNowMs();
        LoadWantedTextures();   // what the drawing asked for in vain
        g_modelsIn = NativeModelLoaderViewCovered();   // before the picture: who waits for both reads this with it (app/ScriptView.h)
        if (!HoldsPicture()) {
            if (sc4::cSC4ModelMaker* maker = CityModelMaker(); maker && maker->FilterWalkWaiting()) maker->WalkAroundView(WalkReach());
            PublishStepPicture();
        }
        ReleaseTexturesInStep();
        if (platform::PerfLogOn()) {
            CountSceneMemory();
            const auto slowest = LongestAnimationTick();
            const auto [loaderMs, loaderCells] = NativeModelLoaderTakePieceStats();
            platform::PerfNote("simthread step: light %.2f anim %.2f (%s %.2f of %u) sound %.2f pump %.2f effects %.2f publish %.2f wait %.2f loader %.2f of %u",
                               lit - start, animated - lit, slowest.type, slowest.ms, slowest.ticked, heard - animated, pumped - heard, moved - pumped, platform::PerfNowMs() - moved,
                               platform::CityLockData().workerWaitMs, loaderMs, loaderCells);
        }
    }

    std::uint32_t Tick(std::uint32_t number) override {
        if (platform::CityRunsAlone()) Pump();   // the city hears of the tools' and the last tick's work before its next tick
        sc4::cSC4Simulator* simulator = CitySimulatorObject();
        const std::uint32_t day = simulator ? simulator->GetSimDateNumber() : 0;
        if (simulator && platform::CitySimThreadMode() == platform::SimThreadMode::Normal) {
            lastTickStart = simulator->ClockMs();
            ticked = true;
        }
        walked = passed = false;
        const double start = platform::PerfNowMs();
        TickSimulatorServices(number);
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

    void HandleToolEvents() override { native::HandleToolEvents(); }
    void EndPart() override {
        PublishToolState();
        g_shownCity.Publish();   // a message of a step changes the figures as well, also while the game is paused
        if (SL::spMS2) static_cast<cGZMessageServer2*>(SL::spMS2)->ReleaseFree();   // the windows show them in the next frame
    }
};

}  // namespace

void StartSimThread(bool rendererIsGL, void (*cityServices)()) {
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
    if (auto* server = static_cast<cGZMessageServer2*>(SL::spMS2); server && mode == platform::SimThreadMode::Normal) server->HoldForWindows(&IsMainSide, [](cIGZMessage2Standard& from, cIGZMessage2Standard& copy) {
        sc4::CopyAdviceForWindows(from, copy);
        CopyViewForWindows(from, copy);
    });
    if (mode == platform::SimThreadMode::Normal) platform::ToolEventQueue().dropInput = &DropHeldInput;
    static SimThreadHooks hooks;
    hooks.cityServices = cityServices;
    platform::CityStartWorker(mode, &hooks, false);   // the start-up screens have no city
}

}  // namespace native
