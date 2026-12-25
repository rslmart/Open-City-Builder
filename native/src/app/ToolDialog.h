// What the simulation thread asks the player (a tool's dialog, a mission's; platform/ToolEvents.h, Ask) is shown at a frame's input boundary, with
// or without the city (built-in mod "simthread", port): the main thread takes the city for it by name, as for any dialog.
#pragma once

#include "app/ScriptTick.h"
#include "platform/ToolEvents.h"

namespace native {

// events, messages, over: TakeCityFor's. What the city said before the question comes first: the tools' replies and answers (events), then the
// messages for the windows. True: one was shown, and it may have left the city.
template <class Events, class Over>
bool ShowAskedDialogs(Events&& events, cGZMessageServer2* messages, Over&& over) {
    if (!platform::ToolEventQueue().Asks()) return false;
    TakeCityFor("dialog", events, messages, [] { platform::ToolEventQueue().ShowAsked(); }, over);
    return true;
}

}  // namespace native
