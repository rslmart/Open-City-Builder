// The occupant animation coordinator and the model maker's animated models on the native application:
// NativeAnimationCoordinator.cpp.
#pragma once

#include "gz/cGZPersistResourceKey.h"
#include "gz/cIGZPersistResourceManager.h"
#include "platform/CityLock.h"

namespace s3d { class cIS3DModelInstanceAnimated; }
namespace sc4 { class IModelAnimationCoordinator; }

namespace native {

sc4::IModelAnimationCoordinator* NativeCreateAnimationCoordinator();                  // one reference, not initialised
s3d::cIS3DModelInstanceAnimated* NativeCreateAnimatedModel(const cGZPersistResourceKey& key, bool head = false);   // one reference or null
// A model resource for this thread, one reference. The main thread without the city gets a copy of its own, and beside a simulation thread an
// advisor's head (head) always does: the cache's object counts the uses of its vertex arrays for one thread, the city's owner.
inline bool ModelResourceForThisThread(cIGZPersistResourceManager& manager, const cGZPersistResourceKey& key, std::uint32_t iid, void** out,
                                       bool head = false) {
    if (platform::OnMainThread() && (!platform::OwnsCityLock() || (head && platform::CityWorkerExists()))) return manager.GetPrivateResource(key, iid, out, 0, nullptr);
    return manager.GetResource(key, iid, out, 0, nullptr);
}
void NativeAnimationReport(int limit);   // the kit's `animated [N]`
void NativePropDeveloperReport();        // the kit's `propdev` (app/NativePropDeveloper.cpp)
// The simulation thread's paired runs: one perflog line "simcounters: LABEL ..." of the prop developer's and the simulator's counts
// since the previous call (a null label: only start counting from here). Nothing without the perflog.
void NativeSimCounters(const char* label);

}  // namespace native
