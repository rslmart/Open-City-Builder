// The city view's hidden pause as the simulator gets it: from a paint through the city's owner (app/CityInbox.h), else at once.
#pragma once

#include "app/CityInbox.h"
#include "sc4/Simulator.h"

namespace native {

// The view keeps which of the two it asked for last, so they reach the simulator in pairs, also from one paint. `simulator` is asked
// when the call is made. A city that closes drops what waits; its count goes with it (cSC4Simulator::Init starts the next).
inline void AskHiddenPause(sc4::cSC4Simulator* (*simulator)(), bool pause) {
    AskCity([simulator, pause] {
        sc4::cSC4Simulator* s = simulator();
        if (s && pause) s->HiddenPause();
        else if (s) s->HiddenResume();
    });
}

}  // namespace native
