// The city view's tools with the simulation thread (platform/ToolEvents.h), by the city's owner: the one entry that hands them what waits, and
// what the main thread may know of them without the city (app/NativeSimThread.h).
#include "app/NativeSimThread.h"

#include "app/NativeCityView.h"
#include "app/NativeCitySystems.h"
#include "app/NativeWinMgr.h"
#include "gz/cGZInputMessages.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/PerfLog.h"
#include "platform/ToolEvents.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CameraControl.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/WinSC4App.h"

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
        if (!view || event.resting || view->ToolsTake(event)) return true;
        platform::ToolEventQueue().Refused(view->LeftName(event));
        return false;
    };
    bool pressed = false;
    platform::ToolEventQueue().Drain(takes, [&](const platform::ToolEvent& event) {
        if (event.kind == Call) return event.call();
        sc4::cSC4View3DWin* view = CityView3DWin();
        if (!view) return;
        if (event.resting && !platform::OnMainThread() && !view->ToolsTake(event)) {   // a tool that needs a turn: the view hears of its move again there
            cRZAutoRefCount<cRZMessage2Standard> moved(new cRZMessage2Standard());
            moved->SetType(sc4::kMsgCameraTargetDone);
            moved->SetData1(1);   // asks for the turn (View3DWin's Needs). No reference to the window is taken here: its count is the main thread's
            static_cast<cGZMessageServer2*>(SL::spMS2)->MessageSendTo(moved.get(), [view](cIGZMessageTarget2* target) { return target == view; });
            return;
        }
        pressed = pressed || (event.Pressed() && !event.resting) || event.Key();
        view->ToolsHandle(event);
        if (event.kind > UpL || event.resting) return;   // (no right button's is sent without the city)
        // The rest of the window system's event (the host's SendCanvasMouseMessage): the application has noted it already. The view is
        // the whole screen.
        cRZAutoRefCount<gz::cGZMouseMessage> message(new gz::cGZMouseMessage());
        message->Initialize(event.kind == Move ? kGZMsgMouseMove : event.kind == DownL ? kGZMsgMouseDownL : kGZMsgMouseUpL, cRZPoint{event.x, event.y}, event.mods, 0);
        if (SL::spMS2) SL::spMS2->MessageSend(message.get());
    });
    // What a drag marks, or a key turns, is seen with the next step's picture: that step comes now if the last one is a picture's time ago.
    platform::CityLockState& city = platform::CityLockData();
    if (pressed && !platform::OnMainThread() && city.stepsAlone && platform::PerfNowMs() >= city.pace.stepAt + platform::kStepMs) city.stepAsked = true;
    if (threaded) PublishToolState();   // an event may change what the tools take, and then it is finished (Unfinished)
}

std::string WhyHeld(WinMgr& mgr, sc4::cSC4View3DWin* view, const cGZMessage& message, double waitedMs) {
    const auto windowName = [](const cIGZWin* window) {
        constexpr std::uint32_t kBridgeChooser = 0x0c525b9e;   // what is in it has numbers that other windows use too: it goes by the chooser's name
        std::uint32_t id = window ? window->GetID() : 0;
        for (; window; window = window->GetParentWin())
            if (window->GetID() == kBridgeChooser) id = kBridgeChooser;
        char name[24];
        std::snprintf(name, sizeof name, "window:%08x", id);
        return std::string(name);
    };
    const auto named = [](const char* tool, const char* generic) { return std::string(tool ? tool : generic); };
    const bool move = message.type == kGZMsgMouseMove;
    if (!mgr.InputMayGo(move)) return kWaitsForEarlier;
    if (view && !mgr.ModalWindow() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal && view->PressWaits(message, waitedMs)) {
        if (!platform::OwnsCityLock()) mgr.PumpFree();   // what was posted before it does not wait, nor want a turn for that
        return kWaitsForView;
    }
    if (platform::OwnsCityLock()) {
        if (!message.type || platform::CitySimThreadMode() != platform::SimThreadMode::Normal) return {};
        mgr.Pump();   // while this one is still in the line
        return mgr.InputMayGo(move) ? "" : kWaitsForEarlier;
    }
    if (!message.type) return {};   // a middle button: only noted (NoteButtons), in its place
    const platform::ToolState tools = platform::ToolEventQueue().State();
    if (tools.tutorial) return "tutorial";
    const bool pumped = mgr.PumpFree();
    if (!mgr.InputMayGo(move)) return kWaitsForEarlier;   // for a posted one
    if (pumped && message.type == sc4::kWinSC4AppMsgFocusChange) return {};   // one that pauses the game: by calls (app/NativeGamePause.cpp)
    const cGZMessage* before = pumped ? nullptr : mgr.PostedInput();   // a posted one before it that wants the city, by whom that is for
    const cGZMessage& m = before ? *before : message;
    const bool key = m.type == kGZMsgKeyDown || m.type == kGZMsgKeyUp || m.type == kGZMsgCharacter;
    const cIGZWin* window = !pumped && !before ? mgr.PostedNeedsCity() : key ? mgr.KeyNeedsCity(m) : mgr.NeedsCity(m);
    if (key && !window && m.param3) window = mgr.KeyNeedsCity({kGZMsgCharacter, m.param3, 0, 0});   // sent behind it
    if (!window) return pumped ? "" : kWaitsForEarlier;
    if (!view || window != view->AsIGZWin()) return windowName(window);
    if (!pumped && !before) return "tools";
    if (key) return named(tools.noKeys, "tools");
    if (m.type == kGZMsgMouseWheel) return "view";
    const bool pressed = m.type == kGZMsgMouseDownL || m.type == kGZMsgMouseUpL || (m.param3 >> 16 & 0x10) != 0;
    return named(pressed ? tools.noPress : tools.noHover, "tools");
}

void PublishToolState() {
    const sc4::cSC4View3DWin* view = CityView3DWin();
    platform::ToolEventQueue().Publish(view ? view->ToolsNow() : platform::ToolState{});
}

}  // namespace native
