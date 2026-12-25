// The migration's leftovers (built-in mod "simthread", port): who may still have the city for input, in no turn. Frame takes it as
// CityExclusive("left:<name>") (app/linux/game_main_linux.cpp TakeLeft). Each name goes with the slice beside it. Those that stay are no
// leftovers: work on the whole city that the player asks for, under the name alone.
#pragma once

#include <string>
#include <string_view>

#include "platform/CityLock.h"

namespace platform {

struct Leftover { std::string_view name, remover; };

inline constexpr Leftover kLeftAllowed[] = {
    {"posted", "M6"},          // a command that a window posted (those below) needs the city and waits before it
    {"tool:query", "N7"},
    // the view's own input. A tool that lacks what is asked for names itself (cSC4ViewInputControl::LeftName); else the generic name
    {"tools", "D3"},           // the street tool of the My Sims; the wheel while the drawing keeps no picture (cSC43DRender::AsksFreely)
    {"event", "D3"},           // there is no view
    {"focus", "stays"},        // the window's, where it pauses the game or lets it go on
    {"command", "stays"}, {"save", "stays"}, {"leave", "stays"}, {"quit", "stays"}, {"cheat", "stays"},   // a key's (cSC4View3DWin::TakesCityAs)
    {"keys", "N9"},            // a tool that hears them with the main thread only, also one that came after the key (ToolEvents::AwaitMain)
    // window:<id>, the window that needs the city (its InputFree, or its listener's HearsFree, says so)
    {"window:0992fd36", "M2"}, {"window:ebf9e342", "M5"},   // the next disaster; the sim shown in My Street
};

constexpr bool LeftAllowed(std::string_view name) {
    for (const Leftover& entry : kLeftAllowed)
        if (entry.name == name) return true;
    return false;
}

constexpr bool LeftStays(std::string_view name) {
    for (const Leftover& entry : kLeftAllowed)
        if (entry.name == name) return entry.remover == "stays";
    return false;
}

// A thread-check build stops at a name that is not listed.
inline void AssertLeftAllowed([[maybe_unused]] std::string_view name) {
#if defined(OCB_THREADCHECK)
    if (!LeftAllowed(name)) ThreadCheckFail(("left:" + std::string(name) + " is not on kLeftAllowed").c_str());
#endif
}

}  // namespace platform
