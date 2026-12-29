// The small view objects the application's hosts make for a city occupant: the simulators and the automata know an occupant only
// through an interface of their own. A view is made the first time one is asked for, stays the same object for the occupant's
// life (the simulators' lists compare views by address) and goes away with the occupant.
#pragma once
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <utility>

#include "sc4/Occupant.h"

namespace native {

enum class OccupantViewKind : std::uint32_t { Pollution, Fire, Police, Residential, Automata, AutomataBuilding, TrafficBuilding, Count };

// A view is a vtable and one pointer; it owns nothing, so its storage is reused without running a destructor.
inline constexpr std::size_t kOccupantViewSize = 2 * sizeof(void*);

std::mutex& OccupantViewsMutex();
// The storage of the occupant's view of this kind, null for an occupant that keeps no views. `made`: it holds a view already.
// With `create` off nothing is set aside: null when there is no view yet. Call with the mutex held.
void* OccupantViewStorage(sc4::cISC4Occupant* occupant, OccupantViewKind kind, bool create, bool& made);

template <class View, class Argument>
View* OccupantViewOf(sc4::cISC4Occupant* occupant, OccupantViewKind kind, Argument&& argument) {
    static_assert(sizeof(View) == kOccupantViewSize && alignof(View) <= alignof(void*), "a view is a vtable and one pointer");
    std::lock_guard<std::mutex> lock(OccupantViewsMutex());
    bool made = false;
    void* storage = OccupantViewStorage(occupant, kind, true, made);
    if (!storage) return nullptr;
    return made ? std::launder(static_cast<View*>(storage)) : new (storage) View(std::forward<Argument>(argument));
}

template <class View>
View* FindOccupantView(sc4::cISC4Occupant* occupant, OccupantViewKind kind) {
    std::lock_guard<std::mutex> lock(OccupantViewsMutex());
    bool made = false;
    void* storage = OccupantViewStorage(occupant, kind, false, made);
    return storage && made ? std::launder(static_cast<View*>(storage)) : nullptr;
}

// The occupants that have views now, and the slots set aside so far (the most there ever were at one time).
void OccupantViewCounts(std::size_t& live, std::size_t& slots);

}  // namespace native
