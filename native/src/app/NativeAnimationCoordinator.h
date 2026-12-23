// The occupant animation coordinator and the model maker's animated models on the native application:
// NativeAnimationCoordinator.cpp.
#pragma once

#include "gz/cGZPersistResourceKey.h"

namespace s3d { class cIS3DModelInstanceAnimated; }
namespace sc4 { class IModelAnimationCoordinator; }

namespace native {

sc4::IModelAnimationCoordinator* NativeCreateAnimationCoordinator();                  // one reference, not initialised
s3d::cIS3DModelInstanceAnimated* NativeCreateAnimatedModel(const cGZPersistResourceKey& key);   // one reference or null
void NativeAnimationReport(int limit);   // the kit's `animated [N]`
void NativePropDeveloperReport();        // the kit's `propdev` (app/NativePropDeveloper.cpp)
// The simulation thread's paired runs: one perflog line "simcounters: LABEL ..." of the prop developer's and the simulator's counts
// since the previous call (a null label: only start counting from here). Nothing without the perflog.
void NativeSimCounters(const char* label);

}  // namespace native
