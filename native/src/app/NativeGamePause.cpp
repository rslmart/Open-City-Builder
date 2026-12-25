// SC4GamePause's services on the native build. The original SC4GamePause (i386 0x000248cc):
//   graphics:  cRZSysServPtr<cIGZGraphicSystem, 0xc416025c> vslot 0x48 PauseDraw / 0x4c UnpauseDraw (a counter at +0x64; Draw
//              returns at once while it is not 0, i386 0x0043237c)
//   animation: cRZSysServPtr<cISC4AnimationTickManager, 0x86ad10ec> vslot 0x30 PauseAnimationSystem(pause)
//   simulator: cRZSysServPtr<cISC4Simulator, 0x46956659> vslot 0x28 HiddenPause / 0x34 HiddenResume
//   clock:     cRZSysServPtr<cISC4App> vslot 0x94 GetCity, city vslot 0x158 Get24HourClock, clock vslot 0x68 HiddenPause(pause)
// Each is skipped when it is not there (no city, no registered tick manager). SC4_PAUSEDEBUG=1 prints every call and the counts
// it leaves.
#include "app/NativeGamePause.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include <SDL3/SDL.h>

#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "gz/GZFramework.h"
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

int g_drawPauseCount = 0;   // cGZGraphicSystem +0x64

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
                g_drawPauseCount, atm ? (atm->IsAnimationSystemPaused() ? "paused" : "running") : "none",
                simulator ? (simulator->IsHiddenPaused() ? "yes" : "no") : "none", clock ? (clock->IsHiddenPaused() ? "yes" : "no") : "none");
}

}  // namespace

InputQueue<SDL_Event>& HeldInput() {
    static InputQueue<SDL_Event> queue;
    return queue;
}

bool InputHeld() { return !HeldInput().Empty(); }
void DropInputForPicture() {   // the window's focus and the keys' releases stay
    HeldInput().DropForPicture([](const SDL_Event& e) { return e.type >= SDL_EVENT_KEY_DOWN && e.type != SDL_EVENT_KEY_UP; });
}

std::uint16_t InputMods() {
    static_assert(SDL_KMOD_SHIFT == 0x3 && SDL_KMOD_CTRL == 0xc0 && SDL_KMOD_ALT == 0x300);   // platform::HandledKeys
    if (platform::OnSimThread()) return platform::HandledKeys(platform::ToolEventQueue().keys);
    const auto* held = HeldInput().Current();
    return platform::HandledKeys(held ? static_cast<std::uint16_t>(held->mods) : SDL_GetModState());
}

bool GraphicsDrawPaused() { return g_drawPauseCount != 0; }

// cGZCanvasW32::FlushInputMessageQueue (Windows 0x0098cdb0), reached through RZ::WM() vslot 0x4c (cGZWinMgrW32 0x009da98d: the
// canvas the window manager keeps from Init 0x009daa1c). Windows takes up to 1,024 queued keyboard messages (PeekMessageA,
// 0x100..0x108, PM_REMOVE), walks them newest first, drops every character message and every key-up together with the nearest
// earlier key-down of the same key (the search stops at any other key-up, which keeps the pair), then posts the rest back in
// order. The same on the SDL queue: text input = the character messages, the scancode = the virtual key. The events the city view's
// input queue holds are the older part of the same queue; what stays of them goes back there as it was held.
void FlushInputMessageQueue() {
    std::vector<SDL_Event> events(1024);
    auto held = HeldInput().Take(events.size(), [](const SDL_Event& e) { return e.type >= SDL_EVENT_KEY_DOWN && e.type <= SDL_EVENT_TEXT_INPUT; });
    const int own = static_cast<int>(held.size());
    for (int i = 0; i < own; ++i) events[i] = held[i].event;
    const int count = own + std::max(0, SDL_PeepEvents(events.data() + own, static_cast<int>(events.size()) - own, SDL_GETEVENT,
                                                       SDL_EVENT_KEY_DOWN, SDL_EVENT_TEXT_INPUT));
    if (count <= 0) return;
    std::vector<bool> dropped(static_cast<std::size_t>(count), false);
    for (int i = count - 1; i >= 0; --i) {
        if (dropped[i]) continue;
        if (events[i].type == SDL_EVENT_TEXT_INPUT) {
            dropped[i] = true;
            continue;
        }
        if (events[i].type != SDL_EVENT_KEY_UP) continue;
        for (int j = i - 1; j >= 0; --j) {
            if (dropped[j]) continue;
            if (events[j].type == SDL_EVENT_KEY_UP) break;
            if (events[j].type == SDL_EVENT_KEY_DOWN && events[j].key.scancode == events[i].key.scancode) {
                dropped[j] = true;
                dropped[i] = true;
                break;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        if (dropped[i]) continue;
        if (i < own) HeldInput().Hold(std::move(held[i]));
        else SDL_PeepEvents(&events[i], 1, SDL_ADDEVENT, 0, 0);
    }
}

void InstallGamePauseServices() {
    GamePauseServices& s = GetGamePauseServices();
    s.graphics = [](bool pause) {
        if (pause) ++g_drawPauseCount;
        else --g_drawPauseCount;
        Report("graphics", pause);
    };
    s.animation = [](bool pause) {
        if (cSC4AnimationTickManager* atm = TickManagerService()) atm->PauseAnimationSystem(pause);
        Report("animation", pause);
    };
    s.simulator = [](bool pause) {
        if (cSC4Simulator* simulator = CitySimulatorObject()) pause ? simulator->HiddenPause() : simulator->HiddenResume();
        Report("simulator", pause);
    };
    s.clock = [](bool pause) {
        if (cSC424HourClock* clock = CityClock()) clock->HiddenPause(pause);
        Report("clock", pause);
    };
    s.flushInput = [] { platform::ToolReplyQueue().Make([] { FlushInputMessageQueue(); }); };
}

}  // namespace native
