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
    // the view's own input. A tool that lacks what is asked for names itself (cSC4ViewInputControl::LeftName); else the generic name
    {"tools", "D3"},           // the street tool of the My Sims
    {"photo", "stays"}, {"save", "stays"}, {"leave", "stays"}, {"quit", "stays"}, {"cheat", "stays"},   // a key's (cSC4View3DWin::TakesCityAs), the options bar's
    {"view", "N12"},           // a zoom or a turn while the drawing keeps no picture (cSC43DRender::AsksFreely): only a turn makes the next one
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
