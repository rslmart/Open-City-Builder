// The city view's hidden pause as the simulator gets it: from a paint through the city's owner (platform::AskCity), else at once.
#pragma once

#include "platform/ToolEvents.h"
#include "sc4/Simulator.h"

namespace native {

// The view keeps which of the two it asked for last, so they reach the simulator in pairs, also from one paint. `simulator` is asked
// when the call is made. A city that closes drops what waits; its count goes with it (cSC4Simulator::Init starts the next).
inline void AskHiddenPause(sc4::cSC4Simulator* (*simulator)(), bool pause) {
    platform::AskCity([simulator, pause] {
        sc4::cSC4Simulator* s = simulator();
        if (s && pause) s->HiddenPause();
        else if (s) s->HiddenResume();
    });
}

}  // namespace native
