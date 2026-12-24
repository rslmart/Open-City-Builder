// Why the main thread asks for a turn (platform/CityLock.h; built-in mod "simthread", port). An ordinary picture needs none: the
// simulation thread publishes it at the end of its step. The perf log's frame line names the causes of each turn (turncause=).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace platform {

enum class TurnCause : std::uint8_t {
    Input, Tool, Scroll,        // events, a tool that ticks, the view scrolls or the simulation goes on after it (while it is only held for it: none): seen in the turn's own picture
    Asked, Timer,               // what a paint or a frame's services asked for (a posted window message, a script and the housekeeping too), a timer that needs the city
    Held, Later, Camera, Ticks, // the city's: messages for windows, those that ride along with another turn (platform/MainSide.h), what moves the camera (app/InTurn.h), what is animated in turns only (or a window's tick that needs the city)
    Store, View, Static, Redraw, Shake,   // the next picture's: no kept static view, a new view, changes of the static view and all of
                                // it again where the steps do not bring them (the pipe view), a shake likewise
    Count
};
constexpr std::uint32_t Bit(TurnCause cause) { return 1u << static_cast<unsigned>(cause); }
constexpr std::uint32_t kPatientCauses = Bit(TurnCause::Held) | Bit(TurnCause::Later);
constexpr std::uint32_t kPictureCauses = Bit(TurnCause::Input) | Bit(TurnCause::Tool) | Bit(TurnCause::Scroll) | ~(Bit(TurnCause::Store) - 1);
// What a model loader's half-made slice leaves pending: no cause while the picture from before is to stay.
constexpr std::uint32_t kLoadCauses = Bit(TurnCause::Static) | Bit(TurnCause::Redraw);
constexpr double kPatientMs = 100.0;   // between two turns for patient causes alone
constexpr double kLaterMs = 250.0;     // ... for Later alone: no other turn has come, so this one is for them

// The causes on the city's side, found at the end of its step. Written with the city lock held; the main thread reads them without.
inline std::atomic<std::uint32_t>& CityCauses() {
    static std::atomic<std::uint32_t> causes{0};
    return causes;
}

// sinceTurn: from the last turn's start; interval: between two turns; shareLeft: until the simulation has had its share (CityPace).
// urgent: a click, a key, the wheel, a scroll, or a turn that was asked for and has not come.
inline bool TurnWanted(std::uint32_t causes, bool urgent, double sinceTurn, double interval, double shareLeft) {
    if (urgent) return true;
    if (causes == 0 || shareLeft > 1.0) return false;
    const double least = (causes & ~kPatientCauses) ? 0.0 : (causes & Bit(TurnCause::Held)) ? kPatientMs : kLaterMs;
    return sinceTurn + 1.0 >= (interval > least ? interval : least);
}

inline std::string TurnCauseNames(std::uint32_t causes) {
    static const char* const kNames[] = {"input", "tool", "scroll", "asked", "timer", "held", "later", "camera", "ticks",
                                         "store", "view", "static", "redraw", "shake"};
    static_assert(sizeof kNames / sizeof *kNames == static_cast<std::size_t>(TurnCause::Count));
    std::string out;
    for (unsigned i = 0; i < static_cast<unsigned>(TurnCause::Count); ++i)
        if (causes >> i & 1u) out += (out.empty() ? "" : "+") + std::string(kNames[i]);
    return out.empty() ? "-" : out;
}

}  // namespace platform
