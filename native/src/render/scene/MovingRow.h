// The automata of a picture of the dynamic view (built-in mod "simthread", port): one row per automaton with its number, where it is and
// where it looks to. The drawing can so follow one from packet to packet, whatever models it has at the moment (its headlights are others).
// Values only; the rows are written by the city's side (cMoverScene::WritePlaces).
#pragma once

#include <atomic>
#include <cstdint>

namespace scene {

struct MovingPlace {
    std::uint32_t number = 0;    // the automaton's (MovingMark), never 0
    std::uint32_t type = 0;      // its class id
    float place[3] = {};
    float heading[3] = {};
    enum : std::uint8_t { kDriven = 1, kFollowed = 2, kNow = kDriven | kFollowed };   // kNow: to be drawn at its newest place
    std::uint8_t flags = 0;
    // How often it was put somewhere else, as far as that is known: another count, and it did not drive there. Known limit: 256 times
    // between two pictures are none.
    std::uint8_t relocations = 0;
    std::uint16_t spare = 0;
};

// What an automaton has for its row. The number is given when it is first met in a picture, is never used again and is not saved; nothing is
// ordered by it. An address would not do: the next automaton can have the same. Known limit: after 2^32 automata they start again.
struct MovingMark {
    std::uint32_t number = 0;
    std::uint32_t row = 0;          // its place in the packet that was written last (another automaton's by now, if the number there differs)
    std::uint8_t relocations = 0;
};

// The animation ticks, which move the automata: a packet with the count of the one before was made for the view alone. City's side.
struct MovingTicks {
    std::uint32_t count = 0;
    double at = 0.0;   // platform::PerfNowMs just before the last one
};
inline MovingTicks movingTicks;

// Whether the script word `motionlog` measures (sc4/MotionLog.h): the one switch for all of it. The main thread's; both sides ask.
inline std::atomic<bool> movingMeasured = false;

}  // namespace scene
