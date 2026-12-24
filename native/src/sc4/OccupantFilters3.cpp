#include "sc4/OccupantFilters3.h"
#include "sc4/OccupantFilters2.h"

namespace sc4 {

namespace {
ModelClassTest g_modelClassTest;
constexpr std::uint32_t kAnimatableClasses[2] = {kModelClassAnimatableA, kModelClassAnimatableB};
bool IsAnimatable(cISC4Occupant* occupant) {
    if (!g_modelClassTest || !g_modelClassTest(occupant, kAnimatableClasses, 2)) return false;
    return !occupant->AsPropertyHolder()->HasProperty(kPropertyNotAnimatable);
}
}  // namespace

void SetModelClassTest(ModelClassTest test) { g_modelClassTest = std::move(test); }

bool cSC4AnimatableOccupantFilter::IsOccupantIncluded(cISC4Occupant* occupant) { return IsAnimatable(occupant); }

bool cSC4VisibleAnimatableOccupantFilter::IsOccupantIncluded(cISC4Occupant* occupant) {
    return occupant->IsFlagSet(kOccupantFlagVisible) && IsAnimatable(occupant);
}

bool cSC4ActiveFireOccupantFilter::IsOccupantIncluded(cISC4Occupant* occupant) {
    if (occupant->GetType() != kOccupantTypeFire) return false;
    cSC4FireOccupant* fire = nullptr;
    if (!occupant->QueryInterface(kGZIID_cISC4FireOccupant, reinterpret_cast<void**>(&fire))) return false;
    const bool attached = fire->GetTarget() != nullptr;
    fire->Release();
    return attached;
}

bool cSC4FloraBlockingOccupantFilter::IsOccupantIncluded(cISC4Occupant* occupant) {   // Windows 0x006afd10 (same set)
    switch (occupant->GetType()) {
        case kOccupantTypeProp: case 0x278128a0: case 0x6a11bd2b: case 0x74758926:
            return true;
        case kOccupantTypeNetwork: {                // i386 0x0062388a: a network piece with a drivable flag (0x1f4f) blocks flora
            std::uint32_t flags = 0;
            IOccupantFilterWorld* world = OccupantFilterWorld();
            return world && world->NetworkFlags(occupant, flags) && (flags & 0x1f4f) != 0;
        }
        default:
            return false;
    }
}

}  // namespace sc4
