// A panel's dialog (built-in mod "simthread", port): from the reading of the city's figures to the answer's work it has the city, by name
// (platform/CityLock.h, CityExclusive), so the click that opens it needs no turn (HearsInput). What was sent to the city before the click
// comes first, as in a turn. With the mod off and in lockstep it does nothing.
#pragma once

#include "platform/CityLock.h"
#include "platform/ToolEvents.h"

namespace platform {

class CityDialog {
public:
    explicit CityDialog(const char* name) : whole_(name, true) { FinishToolEvents(); }

private:
    const CityExclusive whole_;
};

}  // namespace platform
