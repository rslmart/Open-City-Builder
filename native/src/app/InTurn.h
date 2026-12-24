// What the city's work does to the main thread's camera or windows (built-in mod "simthread", port): effects, missions, sims, automata,
// disasters and advice scripts move the camera, and the simulation thread runs them. There the call waits for the start of the main
// thread's next turn, in order with the messages for the windows; on the main thread, or with the mod off, it is made here. A call holds
// what it works on. When the city view goes, what waits is not made (cGZMessageServer2::DropHeld).
#pragma once

#include <functional>

#include "gz/cGZMessageServer2.h"
#include "sc4/ServiceLocator.h"

namespace native {

inline void InTurn(const std::function<void()>& call) {
    if (!SL::spMS2 || !static_cast<cGZMessageServer2*>(SL::spMS2)->HoldCall(call)) call();
}

// Whether a call made here would wait.
inline bool WaitsForTurn() { return SL::spMS2 && static_cast<cGZMessageServer2*>(SL::spMS2)->HoldsCallsHere(); }

}  // namespace native
