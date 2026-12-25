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
    {"photo", "stays"}, {"save", "stays"}, {"leave", "stays"}, {"quit", "stays"}, {"cheat", "stays"},   // a key's (cSC4View3DWin::TakesCityAs), the options bar's
};

// Not input that is left, but taken by name where they open: the dialogs, which stop the game as in the original (platform::CityDialog): options, taxes,
// loans, budget, picksim, establish, obliterate, photo (a frame's picture), and "dialog" (app/ToolDialog.h: what the simulation thread asks).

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
