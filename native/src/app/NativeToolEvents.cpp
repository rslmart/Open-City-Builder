// The city view's tools with the simulation thread (platform/ToolEvents.h), by the city's owner: the one entry that hands them what waits, and
// what the main thread may know of them without the city (app/NativeSimThread.h).
#include "app/NativeSimThread.h"

#include "app/NativeCityView.h"
#include "app/NativeCitySystems.h"
#include "app/NativeZoneTool.h"
#include "gz/WinMgrBase.h"
#include "gz/cGZInputMessages.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "platform/ToolEvents.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"

#include <cstdio>

namespace native {

// Every caller has the city. With the simulation thread the view may have scrolled without it: the city's camera follows for the caller's own work,
// and before each event, so that nothing picks with the old one (the main thread posts where it scrolled to before it queues a click behind it).
// (Only turns scroll so, and only normal mode takes turns: in lockstep there is never any mail.)
void HandleToolEvents() {
    using enum platform::ToolEventKind;
    const bool threaded = platform::CityWorkerExists();   // else there is nothing to fetch and nobody to tell
    if (platform::OnMainThread()) platform::ToolReplyQueue().Run();   // a turn: what the tools said before comes first
    if (threaded) TakeCameraMail();
    const auto takes = [threaded](const platform::ToolEvent& event) {
        if (threaded) TakeCameraMail();   // it may have come with this event, since the last one
        const sc4::cSC4View3DWin* view = platform::OnMainThread() || event.kind == Call ? nullptr : CityView3DWin();
        if (!view || view->ToolsTake(event)) return true;
        platform::ToolEventQueue().Refused(view->LeftName(event));
        return false;
    };
    bool pressed = false;
    platform::ToolEventQueue().Drain(takes, [&](const platform::ToolEvent& event) {
        if (event.kind == Call) return event.call();
        sc4::cSC4View3DWin* view = CityView3DWin();
        if (!view) return;
        pressed = pressed || event.Pressed() || event.Key();
        view->ToolsHandle(event);
        if (!event.Mouse()) return;
        // The rest of the window system's event (the host's SendCanvasMouseMessage): the application has noted it already. The view is
        // the whole screen.
        cRZAutoRefCount<gz::cGZMouseMessage> message(new gz::cGZMouseMessage());
        message->Initialize(event.kind == Move ? kGZMsgMouseMove : event.kind == DownL ? kGZMsgMouseDownL : kGZMsgMouseUpL, cRZPoint{event.x, event.y}, event.mods, 0);
        if (SL::spMS2) SL::spMS2->MessageSend(message.get());
    });
    // What a drag marks, or a key turns, is seen with the next step's picture: that step comes now if the last one is a picture's time ago.
    platform::CityLockState& city = platform::CityLockData();
    if (pressed && !platform::OnMainThread() && city.stepsAlone && platform::PerfNowMs() >= city.pace.stepAt + platform::kStepMs) city.stepAsked = true;
    if (threaded) PublishToolState();   // an event may give a tool's tick something to do, and the main thread asks for that without the city
}

std::string WhyHeld(gz::cGZWinMgrBase& mgr, sc4::cSC4View3DWin& view, const cGZMessage& message, const std::function<bool()>& pumpFree) {
    const auto windowName = [](const cIGZWin* window) {
        char name[24];
        std::snprintf(name, sizeof name, "window:%08x", window ? window->GetID() : 0u);
        return std::string(name);
    };
    const platform::ToolState tools = platform::ToolEventQueue().State();
    const auto named = [](const char* tool, const char* generic) { return std::string(tool ? tool : generic); };
    if (message.type == kGZMsgKeyDown || message.type == kGZMsgKeyUp || message.type == kGZMsgCharacter) {
        if (!tools.keys) return tools.router ? "tutorial" : named(tools.noKeys, "keys");
        if (!pumpFree()) return "posted";
        if (const cIGZWin* focus = mgr.GZGetFocus(); focus != view.AsIGZWin()) return windowName(focus);
        return {};   // into the tools' queue, behind what is there
    }
    if (tools.router) return "tutorial";
    if (!pumpFree()) return "posted";
    if (const cIGZWin* window = mgr.NeedsCity(message)) {
        if (window != view.AsIGZWin()) return windowName(window);
        if (!view.HoversFree(static_cast<int>(message.param1), static_cast<int>(message.param2))) return "scroll";
        const bool pressed = message.type != kGZMsgMouseMove || (message.param3 >> 16 & 0x70) != 0;
        return named(pressed ? tools.noPress : tools.noHover, "tools");
    }
    // Free. What the view gets goes into the tools' queue, or behind it (the wheel); all else waits for what is there.
    if (platform::ToolEventQueue().Unfinished() && mgr.CursorWindow(message) != view.AsIGZWin()) return kWaitsForEarlier;
    return {};
}

bool HeldMayGo(const gz::cGZWinMgrBase& mgr) {
    return !platform::CityWorkerExists() || !platform::ToolEventQueue().Unfinished() || mgr.ModalWindow();
}

void PublishToolState() {
    const sc4::cSC4View3DWin* view = CityView3DWin();
    platform::ToolState state = view ? view->ToolsNow() : platform::ToolState{};
    state.tick = ToolTicks();
    platform::ToolEventQueue().Publish(state);
}

}  // namespace native
