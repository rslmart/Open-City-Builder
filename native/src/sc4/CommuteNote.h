// Port (mod "realistic"): the commuters of a home or a neighbour connection as their last finished search left them. Memory only,
// never saved: after a load it is made from the saved groups, until the next search (cSC4TrafficSimulator::NoteCommute).
#pragma once
#include <cstdint>

namespace sc4 {

struct CommuteNote {
    enum { kJobInCity, kJobOutside, kNoJob, kNotSearched, kStates };
    bool made = false;
    std::uint32_t round = 0;                  // the traffic round of the search that made it; 0: made from the groups
    std::uint32_t workers[3][kStates] = {};   // by wealth
    // the setting realistic.countlower: workers of wealth 2 and 3 without a job for whom a lower-paid place is in reach, and how
    // many of them the first such place takes
    std::uint32_t lower[3] = {}, lowerFits[3] = {};
};

}  // namespace sc4
