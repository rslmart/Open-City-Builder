// What a window has made of the city in each of the simulation's steps (built-in mod "simthread", port): it copies there what it shows, or
// draws it, and hands that on through ToolReplies (platform/ToolEvents.h). So its own tick needs no city and asks for no turn. With the city
// lock held, all of it; no reference is counted. Where no step comes (the mod off, lockstep, a tutorial city, a dialog) the window's tick has
// the city and does the same itself (TickHasCity).
#pragma once

#include <algorithm>
#include <vector>

#include "platform/CityLock.h"

namespace platform {

struct CityStepWork {
    virtual void StepWithCity(double nowMs) = 0;

protected:
    ~CityStepWork() = default;
};

inline std::vector<CityStepWork*>& CityStepList() {
    static std::vector<CityStepWork*> list;
    return list;
}
inline void RemoveCityStepWork(CityStepWork* work) { std::erase(CityStepList(), work); }
inline void AddCityStepWork(CityStepWork* work) {
    AssertCityOwner("the step's list");
    RemoveCityStepWork(work);
    CityStepList().push_back(work);
}
inline void DoCityStepWork(double nowMs) {   // app/NativeAnimationTicks.cpp
    AssertCityOwner("the step's list");
    for (std::size_t i = 0; i < CityStepList().size(); ++i) CityStepList()[i]->StepWithCity(nowMs);
    if (const double ms = PerfLogOn() ? PerfNowMs() - nowMs : 0; ms > 0.05) PerfNote("stepwork ms=%.2f", ms);
}
// Whether there is a simulation thread that makes the steps; what a paint wants of the city waits for one.
inline bool CityHasSteps() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal; }
// A window's tick: whether it has the city and has to do the work itself.
inline bool TickHasCity() { return OwnsCityLock() && !CityLockData().stepsHere; }

}  // namespace platform
