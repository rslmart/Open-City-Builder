// The camera's messages while a paint must not touch the city (built-in mod "simthread", port).
#pragma once

#include <algorithm>
#include <array>
#include <initializer_list>
#include <vector>

#include "app/CityInbox.h"
#include "gz/cGZMessageServer2.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CameraControl.h"

namespace native {

// The drawing's own listeners are called here, at once and by hand: the message server's table would take a reference to every
// listener, the city's too, and apply waiting subscriptions. They ignore the types they did not subscribe to. Everybody else, windows
// too (the city view hands a camera move on to its tools as a mouse move), hears a copy from the city's owner (app/CityInbox.h). Several
// moves are not merged: a move ends camera following and loads models along its way.

// The message with before / after views of its own. The controller uses its message and views again, and a window hears it later.
inline cRZAutoRefCount<cIGZMessage2> OwnCameraMessage(cIGZMessage2Standard* message) {
    using View = sc4::CameraZoomRotation;
    struct Copy final : cRZMessage2Standard { View before, now; };
    const auto view = [](const void* from) { return from ? *static_cast<const View*>(from) : View{}; };
    auto* copy = new Copy();
    copy->SetType(message->GetType());
    copy->before = view(message->GetVoid1());
    copy->now = view(message->GetVoid2());
    copy->SetVoid1(&copy->before);
    copy->SetVoid2(&copy->now);
    return cRZAutoRefCount<cIGZMessage2>(copy);
}

// ... and for a window that hears it without the city: views that last (cGZMessageServer2's `carry`).
inline void CopyViewForWindows(cIGZMessage2Standard& from, cIGZMessage2Standard& copy) {
    if (from.GetType() != sc4::kMsgCameraZoomRotationDone) return;
    static const auto views = [] {
        std::array<sc4::CameraZoomRotation, 8 * 4> all;
        for (int i = 0; i < 8 * 4; ++i) all[static_cast<std::size_t>(i)] = {i / 4, i % 4};
        return all;
    }();
    const auto lasting = [](const void* view) {
        const auto* at = static_cast<const sc4::CameraZoomRotation*>(view);
        return at ? const_cast<sc4::CameraZoomRotation*>(&views[static_cast<std::size_t>((at->zoom & 7) * 4 + (at->rotation & 3))]) : nullptr;
    };
    copy.SetVoid1(lasting(from.GetVoid1()));
    copy.SetVoid2(lasting(from.GetVoid2()));
}

// The simulation thread's camera message, to all but `drawn` (app/NativeCityView.cpp). The city hears it here, a window in a turn.
inline void SendCameraMessage(cIGZMessage2Standard* message, cGZMessageServer2* server, cIGZMessageTarget2* drawn) {
    const cRZAutoRefCount<cIGZMessage2> own = server->HoldsCallsHere() ? OwnCameraMessage(message) : cRZAutoRefCount<cIGZMessage2>();
    server->MessageSendTo(own ? own.get() : message, [drawn](cIGZMessageTarget2* target) { return target != drawn; });
}

inline void MailCameraMessage(cIGZMessage2Standard* message, cGZMessageServer2* server, std::initializer_list<cIGZMessageTarget2*> drawing) {
    for (cIGZMessageTarget2* target : drawing)
        if (target) target->DoMessage(message);
    if (message->GetType() == sc4::kMsgCameraChangedBy) return;   // carries the camera control itself; the renderer alone listens
    AskCity([server, later = OwnCameraMessage(message), listeners = std::vector<cIGZMessageTarget2*>(drawing)] {
        server->MessageSendTo(later.get(), [listeners](cIGZMessageTarget2* target) { return std::find(listeners.begin(), listeners.end(), target) == listeners.end(); });
    });
}

}  // namespace native
