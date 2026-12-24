// The camera's messages while a paint must not touch the city (built-in mod "simthread", port).
#pragma once

#include <algorithm>
#include <initializer_list>
#include <vector>

#include "app/CityInbox.h"
#include "gz/cGZMessageServer2.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CameraControl.h"

namespace native {

// The drawing's own listeners are called here, at once and by hand: the message server's table would take a reference to every
// listener, the city's too, and apply waiting subscriptions. They ignore the types they did not subscribe to. Everybody else, windows
// too (the city view hands a camera move on to its tools as a mouse move), hears a copy from the city's owner (app/CityInbox.h). Several
// moves are not merged: a move ends camera following and loads models along its way.

// The copy keeps its own before / after views: a window hears it later, in a turn, and reads them then.
struct CameraMessageCopy final : cRZMessage2Standard {
    sc4::CameraZoomRotation before, now;
};

inline void MailCameraMessage(cIGZMessage2Standard* message, cGZMessageServer2* server, std::initializer_list<cIGZMessageTarget2*> drawing) {
    using View = sc4::CameraZoomRotation;
    for (cIGZMessageTarget2* target : drawing)
        if (target) target->DoMessage(message);
    const std::uint32_t type = message->GetType();
    if (type == sc4::kMsgCameraChangedBy) return;   // carries the camera control itself; the renderer alone listens
    const auto copy = [](const void* view) { return view ? *static_cast<const View*>(view) : View{}; };
    AskCity([server, type, listeners = std::vector<cIGZMessageTarget2*>(drawing), before = copy(message->GetVoid1()),
             now = copy(message->GetVoid2())] {
        auto* later = new CameraMessageCopy();
        later->AddRef();
        later->SetType(type);
        later->before = before;
        later->now = now;
        later->SetVoid1(&later->before);
        later->SetVoid2(&later->now);
        server->MessageSendTo(later, [listeners](cIGZMessageTarget2* target) { return std::find(listeners.begin(), listeners.end(), target) == listeners.end(); });
        later->Release();
    });
}

}  // namespace native
