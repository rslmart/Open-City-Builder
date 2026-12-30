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
    // the setting realistic.secondsearch: the round of the first of an unbroken run of searches that left all of a home of one
    // group without a job, and the wealth searched; 0: the last search did not. Memory only, so a load forgets it
    std::uint32_t failedRound = 0;
    unsigned failedWealths = 0;
};

// The workers of a note's wealths (bit w for wealth w + 1) that have a finished search, and those of them without a job.
inline void SearchedAndFailed(const CommuteNote& note, unsigned wealths, std::uint32_t& searched, std::uint32_t& failed) {
    searched = failed = 0;
    for (int w = 0; w < 3; ++w) {
        if (!(wealths >> w & 1)) continue;
        searched += note.workers[w][CommuteNote::kJobInCity] + note.workers[w][CommuteNote::kJobOutside] + note.workers[w][CommuteNote::kNoJob];
        failed += note.workers[w][CommuteNote::kNoJob];
    }
}

}  // namespace sc4
