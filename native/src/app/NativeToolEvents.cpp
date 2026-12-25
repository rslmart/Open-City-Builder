// The city view's tools with the simulation thread (platform/ToolEvents.h), by the city's owner: the one entry that hands them what waits, and
// what the main thread may know of them without the city (app/NativeSimThread.h).
#include "app/NativeSimThread.h"

#include "app/NativeCityView.h"
#include "app/NativeCitySystems.h"
#include "app/NativeWinMgr.h"
#include "gz/cGZInputMessages.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/WinSC4App.h"

namespace native {

// Every caller has the city. With the simulation thread the view may have scrolled without it: the city's camera follows for the caller's own work,
// and before each event, so that nothing picks with the old one (the main thread posts where it scrolled to before it queues a click behind it).
// (In lockstep there is never any mail.)
void HandleToolEvents() {
    using enum platform::ToolEventKind;
    const bool threaded = platform::CityWorkerExists();   // else there is nothing to fetch and nobody to tell
    if (platform::OnMainThread()) platform::ToolReplyQueue().Run();   // what the tools said before comes first
    if (threaded) TakeCameraMail();
    bool pressed = false;
    platform::ToolEventQueue().Drain([&](const platform::ToolEvent& event) {
        if (threaded) TakeCameraMail();   // it may have come with this event, since the last one
        if (event.kind == Call) return event.call();
        sc4::cSC4View3DWin* view = CityView3DWin();
        if (!view) return;
        pressed = pressed || (event.Pressed() && !event.resting) || event.Key();
        view->ToolsHandle(event);
        if (event.kind > UpL || event.resting) return;   // (no right button's is sent without the city)
        // The rest of the window system's event (the host's SendCanvasMouseMessage): the application has noted it already. The view is
        // the whole screen.
        cRZAutoRefCount<gz::cGZMouseMessage> message(new gz::cGZMouseMessage());
        message->Initialize(event.kind == Move ? kGZMsgMouseMove : event.kind == DownL ? kGZMsgMouseDownL : kGZMsgMouseUpL, cRZPoint{event.x, event.y}, event.mods, 0);
        if (SL::spMS2) SL::spMS2->MessageSend(message.get());
    });
    // What a drag marks, or a key turns, is seen with the next step's picture: that step comes a picture's time after the last one.
    if (pressed && !platform::OnMainThread() && platform::CityStepsNow()) platform::CityLockData().pace.pressed = true;
    if (threaded) PublishToolState();   // an event may change what the tools take, and then it is finished (Unfinished)
}

std::string WhyHeld(WinMgr& mgr, sc4::cSC4View3DWin* view, const cGZMessage& message, double waitedMs) {
    const bool threaded = platform::CitySimThreadMode() == platform::SimThreadMode::Normal, move = message.type == kGZMsgMouseMove;
    if (!mgr.InputMayGo(move)) return kWaitsForEarlier;
    if (view && threaded && !mgr.ModalWindow() && view->PressWaits(message, waitedMs)) {
        if (!platform::OwnsCityLock()) mgr.PumpBefore();   // what was posted before it does not wait
        return kWaitsForView;
    }
    if (!message.type || !threaded) return {};   // (a middle button is only noted, NoteButtons, in its place)
    return mgr.PumpBefore() && mgr.InputMayGo(move) ? "" : kWaitsForEarlier;   // while this one is still in the line
}

void PublishToolState() {
    const sc4::cSC4View3DWin* view = CityView3DWin();
    platform::ToolEventQueue().Publish(view ? view->ToolsNow() : platform::ToolState{});
}

}  // namespace native
