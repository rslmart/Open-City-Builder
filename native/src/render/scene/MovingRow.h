// The automata of a picture of the dynamic view (built-in mod "simthread", port): one row per automaton with its number, where it is and
// where it looks to. The drawing can so follow one from packet to packet, whatever models it has at the moment (its headlights are others).
// Values only; the rows are written by the city's side (cMoverScene::WritePlaces). While the view follows one, the last row is the view's own
// (kTheView, cSC43DRender::WriteViewRow): its target goes the same way in the same time.
#pragma once

#include <atomic>
#include <cstdint>
#include <utility>

namespace scene {

struct MovingPlace {
    std::uint32_t number = 0;    // the automaton's (MovingMark), never 0
    std::uint32_t type = 0;      // its class id
    float place[3] = {};
    float heading[3] = {};
    // A driven one is drawn at its newest place. A followed one only in a picture that the main thread makes with the city (kNow).
    enum : std::uint8_t { kDriven = 1, kFollowed = 2, kNow = kDriven | kFollowed };
    std::uint8_t flags = 0;
    // How often it was put somewhere else, as far as that is known: another count, and it did not drive there. Known limit: 256 times
    // between two pictures are none.
    std::uint8_t relocations = 0;
    std::uint16_t spare = 0;
};
inline constexpr std::uint32_t kTheView = ~0u;   // a row's number: where the camera looks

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

// What is written down as draw calls and belongs to an automaton (an attached effect, a highlight, a dispatch icon): whose it is and where that
// one was when the calls were placed. By the number and not by the row: the effects' record (sc4/EffectsRecord.h) is taken apart from the
// packet, so it may be of the step after it or before it.
struct MovingRide {
    std::uint32_t number = 0;   // MovingMark's; 0: it belongs to none (always so where the simulation has no thread of its own)
    std::uint32_t ticks = 0;    // of the animation tick that placed it (MovingTicks::count once that is over)
    float place[3] = {}, heading[3] = {};
    float anchor[3] = {};       // the point of it that keeps its place on the automaton
    bool turns = false;         // with the automaton, as its models; else it only moves: a billboard
};
// The automaton whose attached effects are being placed: they take this over (cSC4ParticlesEffect::SetTransforms). City's side.
class MovingCarrier {
public:
    explicit MovingCarrier(const MovingRide& ride) : was_(std::exchange(now, ride)) {}
    ~MovingCarrier() { now = was_; }
    MovingCarrier(const MovingCarrier&) = delete;
    MovingCarrier& operator=(const MovingCarrier&) = delete;
    static inline MovingRide now;

private:
    MovingRide was_;
};

// Whether the script word `motionlog` measures (sc4/MotionLog.h): the one switch for all of it. The main thread's; both sides ask.
inline std::atomic<bool> movingMeasured = false;

}  // namespace scene
