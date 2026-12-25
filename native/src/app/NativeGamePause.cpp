// SC4GamePause's services on the native build. The original SC4GamePause (i386 0x000248cc):
//   graphics:  cRZSysServPtr<cIGZGraphicSystem, 0xc416025c> vslot 0x48 PauseDraw / 0x4c UnpauseDraw (a counter at +0x64; Draw
//              returns at once while it is not 0, i386 0x0043237c)
//   animation: cRZSysServPtr<cISC4AnimationTickManager, 0x86ad10ec> vslot 0x30 PauseAnimationSystem(pause)
//   simulator: cRZSysServPtr<cISC4Simulator, 0x46956659> vslot 0x28 HiddenPause / 0x34 HiddenResume
//   clock:     cRZSysServPtr<cISC4App> vslot 0x94 GetCity, city vslot 0x158 Get24HourClock, clock vslot 0x68 HiddenPause(pause)
// Each is skipped when it is not there (no city, no registered tick manager). SC4_PAUSEDEBUG=1 prints every call and the counts
// it leaves.
#include "app/NativeGamePause.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeInput.h"
#include "gz/GZFramework.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/AutoHelpers.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Simulator.h"
#include "sc4/cSC424HourClock.h"
#include "sc4/cSC4City.h"

namespace native {
namespace {
using namespace sc4;

std::atomic<int> g_drawPauseCount{0};   // cGZGraphicSystem +0x64

bool Trace() {
    static const bool on = std::getenv("SC4_PAUSEDEBUG") != nullptr;
    return on;
}

// SL::ATM(): the tick manager as a framework service (registered by its Init), as cRZSysServPtr finds it.
cSC4AnimationTickManager* TickManagerService() {
    cGZFramework* framework = BootFramework();
    void* raw = nullptr;
    if (!framework || !framework->GetSystemService(kAnimationTickManagerServiceId, kGZIID_cISC4AnimationTickManager, &raw) || !raw) return nullptr;
    auto* atm = static_cast<cSC4AnimationTickManager*>(static_cast<cISC4AnimationTickManager*>(raw));
    atm->Release();   // GetSystemService AddRefs; the manager stays held by the framework
    return atm;
}

cSC424HourClock* CityClock() {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(CityComponent::Clock24Hour) : nullptr;
    if (!object) return nullptr;
    if (auto* clock = dynamic_cast<cSC424HourClock*>(object)) return clock;
    void* raw = nullptr;
    if (!object->QueryInterface(kGZIID_PlainObject, &raw) || !raw) return nullptr;
    return static_cast<cSC424HourClock*>(raw);
}

void Report(const char* what, bool pause) {
    if (!Trace()) return;
    cSC4AnimationTickManager* atm = TickManagerService();
    cSC4Simulator* simulator = CitySimulatorObject();
    cSC424HourClock* clock = CityClock();
    std::printf("game pause: %s %s -> draw %d animation %s simulator hidden %s clock hidden %s\n", what, pause ? "pause" : "resume",
                g_drawPauseCount.load(), atm ? (atm->IsAnimationSystemPaused() ? "paused" : "running") : "none",
                simulator ? (simulator->IsHiddenPaused() ? "yes" : "no") : "none", clock ? (clock->IsHiddenPaused() ? "yes" : "no") : "none");
}

// Port (built-in mod "simthread"): all but the graphics is the city's. The window's focus comes without it: in the line then, behind the input before.
template <class Call>
void WithCity(Call&& call) { platform::OwnsCityLock() ? call() : platform::CityCall(call); }

}  // namespace

bool GraphicsDrawPaused() { return g_drawPauseCount != 0; }

void InstallGamePauseServices() {
    GamePauseServices& s = GetGamePauseServices();
    s.graphics = [](bool pause) {
        if (pause) ++g_drawPauseCount;
        else --g_drawPauseCount;
        WithCity([pause] { Report("graphics", pause); });
    };
    s.animation = [](bool pause) {
        WithCity([pause] {
            if (cSC4AnimationTickManager* atm = TickManagerService()) atm->PauseAnimationSystem(pause);
            Report("animation", pause);
        });
    };
    s.simulator = [](bool pause) {
        WithCity([pause] {
            if (cSC4Simulator* simulator = CitySimulatorObject()) pause ? simulator->HiddenPause() : simulator->HiddenResume();
            Report("simulator", pause);
        });
    };
    s.clock = [](bool pause) {
        WithCity([pause] {
            if (cSC424HourClock* clock = CityClock()) clock->HiddenPause(pause);
            Report("clock", pause);
        });
    };
    s.flushInput = [] { platform::ToolReplyQueue().Make([] { FlushInputMessageQueue(); }); };
}

}  // namespace native
