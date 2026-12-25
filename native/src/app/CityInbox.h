// What a paint, or a frame without the city, asks of it (built-in mod "simthread", port): platform::CityCall (platform/ToolEvents.h).
#pragma once

#include <functional>
#include <utility>

#include "platform/CityLock.h"
#include "platform/Painting.h"
#include "platform/ToolEvents.h"

namespace native {

// A paint is running that must not touch the city. Lockstep (tests) and the mod off: never, everything is made where it is asked.
inline bool PaintsWithoutCity() {
    return platform::Painting() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal && platform::CityWorkerExists();
}
// ... and has no turn: the view stays where it is, what was drawn last is drawn again.
inline bool PaintsWithoutTurn() { return PaintsWithoutCity() && !platform::OwnsCityLock(); }
// A paint's call for the city is its owner's, also in a turn; any other is made at once where this thread has the city.
inline void AskCity(std::function<void()>&& call) { platform::CityCall(std::move(call), PaintsWithoutCity()); }

}  // namespace native
