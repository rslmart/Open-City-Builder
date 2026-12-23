// Why the main thread asks for a turn (platform/CityLock.h; built-in mod "simthread", port). An ordinary picture needs none: the
// simulation thread publishes it at the end of its step. The perf log's frame line names the causes of each turn (turncause=).
#pragma once

#include <atomic>
#include <cstdint>
#include <string>

namespace platform {

enum class TurnCause : std::uint8_t {
    Input, Tool, Scroll,        // events, a tool that ticks, the view scrolls or the simulation is held for it: seen in the turn's own picture
    Asked, Timer, Services,     // what a paint asked for, a window's timer, the services of the main loop (kServicesMs)
    Held, Camera, Ticks,        // the city's: messages for windows, what moves the camera (app/InTurn.h), what is animated in turns only (or a window's tick that needs the city)
    Store, View, Static, Redraw, Shake, Flash, Live, Textures,   // the next picture's: no kept static view, a new view, changes of the static
                                // view (for its records: it is drawn without the city), all of it again, a shake, a screen flash, an object that draws in turns only, textures freed in this turn
    Count
};
constexpr std::uint32_t Bit(TurnCause cause) { return 1u << static_cast<unsigned>(cause); }
constexpr std::uint32_t kPatientCauses = Bit(TurnCause::Held) | Bit(TurnCause::Services);
constexpr std::uint32_t kPictureCauses = Bit(TurnCause::Input) | Bit(TurnCause::Tool) | Bit(TurnCause::Scroll) | ~(Bit(TurnCause::Store) - 1);
constexpr double kPatientMs = 100.0, kServicesMs = 250.0;   // between two turns for patient causes alone; for the services alone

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
    return sinceTurn + 1.0 >= ((causes & ~kPatientCauses) || interval > kPatientMs ? interval : kPatientMs);
}

inline std::string TurnCauseNames(std::uint32_t causes) {
    static const char* const kNames[] = {"input", "tool", "scroll", "asked", "timer", "services", "held", "camera", "ticks",
                                         "store", "view", "static", "redraw", "shake", "flash", "live", "textures"};
    static_assert(sizeof kNames / sizeof *kNames == static_cast<std::size_t>(TurnCause::Count));
    std::string out;
    for (unsigned i = 0; i < static_cast<unsigned>(TurnCause::Count); ++i)
        if (causes >> i & 1u) out += (out.empty() ? "" : "+") + std::string(kNames[i]);
    return out.empty() ? "-" : out;
}

}  // namespace platform
