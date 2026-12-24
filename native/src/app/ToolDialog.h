// What the simulation thread asks the player (a tool's dialog, a mission's; platform/ToolEvents.h, Ask) is shown at a frame's input boundary, with
// or without a turn (built-in mod "simthread", port): the main thread takes the city for it by name, as for any dialog.
#pragma once

#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"

namespace native {

// wanted, events, messages, over: as in app/ScriptTick.h. What the city said before the question comes first: the tools' replies and answers
// (events), then the messages for the windows.
template <class Events, class Over>
void ShowAskedDialogs(bool wanted, Events&& events, cGZMessageServer2* messages, Over&& over) {
    if (!platform::CityLockData().asking) return;
    const bool turn = platform::OwnsCityLock();
    {
        platform::CityExclusive city("dialog");
        events();
        if (messages) messages->SendHeld();
        platform::ToolEventQueue().ShowAsked();
        if (!turn && over()) return city.Keep();
    }
    if (wanted && !turn) platform::CityAskTurn();
}

}  // namespace native
