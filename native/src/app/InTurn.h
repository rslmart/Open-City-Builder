// What the city's work does to the main thread's windows (built-in mod "simthread", port): on the simulation thread the call waits for the
// start of the main thread's next turn, in order with the messages for the windows; on the main thread, or with the mod off, it is made
// here. The camera needs none (cSC43DRender::TakeCityMove). A call holds what it works on. When the city view goes, what
// waits is not made (cGZMessageServer2::DropHeld).
#pragma once

#include <functional>

#include "gz/cGZMessageServer2.h"
#include "sc4/ServiceLocator.h"

namespace native {

inline void InTurn(const std::function<void()>& call) {
    if (!SL::spMS2 || !static_cast<cGZMessageServer2*>(SL::spMS2)->HoldCall(call)) call();
}

}  // namespace native
