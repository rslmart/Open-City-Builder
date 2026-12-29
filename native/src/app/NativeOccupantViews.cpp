#include "app/NativeOccupantViews.h"

#include <cstring>
#include <deque>
#include <vector>

#include "platform/LiveCount.h"

namespace native {
namespace {

struct Slot {
    alignas(void*) std::byte views[static_cast<std::size_t>(OccupantViewKind::Count)][kOccupantViewSize];
    std::uint32_t made = 0;   // one bit per kind
};

struct Pool {
    std::mutex mutex;
    std::deque<Slot> slots;             // a slot keeps its address
    std::vector<std::uint32_t> free;    // the slots of occupants that are gone
};
Pool& ThePool() {
    static auto* pool = new Pool();   // never destroyed: an occupant can outlive the statics
    return *pool;
}

void FreeViews(std::uint32_t slot) {
    Pool& pool = ThePool();
    std::lock_guard<std::mutex> lock(pool.mutex);
    Slot& s = pool.slots[slot - 1];
    std::memset(s.views, 0, sizeof s.views);
    s.made = 0;
    pool.free.push_back(slot);
    OCB_LIVE_DEC("occupantViews");
}
// Set once, before any thread starts: an occupant can go away on one thread while another makes a view.
[[maybe_unused]] const bool gFreesViews = (sc4::cSC4Occupant::freeViews = &FreeViews, true);

}  // namespace

std::mutex& OccupantViewsMutex() { return ThePool().mutex; }

void* OccupantViewStorage(sc4::cISC4Occupant* occupant, OccupantViewKind kind, bool create, bool& made) {
    made = false;
    std::uint32_t* slot = occupant ? occupant->ViewSlot() : nullptr;
    if (!slot) return nullptr;
    Pool& pool = ThePool();
    if (*slot == 0) {
        if (!create) return nullptr;
        if (pool.free.empty()) {
            pool.slots.emplace_back();
            *slot = static_cast<std::uint32_t>(pool.slots.size());   // 0 is "no slot"
        } else {
            *slot = pool.free.back();
            pool.free.pop_back();
        }
        OCB_LIVE_INC("occupantViews");
    }
    Slot& s = pool.slots[*slot - 1];
    const auto index = static_cast<std::uint32_t>(kind);
    made = ((s.made >> index) & 1u) != 0;
    if (create) s.made |= 1u << index;
    return s.views[index];
}

void OccupantViewCounts(std::size_t& live, std::size_t& slots) {
    Pool& pool = ThePool();
    std::lock_guard<std::mutex> lock(pool.mutex);
    slots = pool.slots.size();
    live = slots - pool.free.size();
}

}  // namespace native
