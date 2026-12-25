// Who may have the city for input, in no turn (built-in mod "simthread", port): work on the whole city that the player asks for. Frame takes it as
// CityExclusive(name) (app/linux/game_main_linux.cpp TakeLeft), and as "left:<name>" what is not listed. Who sends each is cSC4View3DWin::TakesCityAs:
// a key of the game's table, or a script's command (ScriptCommand). The options bar's buttons take it by the same names (sc4/SmallWinProcs.cpp).
#pragma once

#include <algorithm>
#include <iterator>
#include <string>
#include <string_view>

#include "platform/CityLock.h"

namespace platform {

inline constexpr std::string_view kLeftAllowed[] = {
    "photo",   // Ctrl+Shift+A, the album: a dialog that stops the game; its folder is the city's
    "save",    // Ctrl+S, Ctrl+Alt+S: the whole city is written, as it is at that moment
    "leave",   // F8, to the region: the question whether to save, then the city goes
    "quit",    // F12, Ctrl+Q: the same, and the game ends
    "cheat",   // Ctrl+X, the cheat box: a dialog; a cheat may change anything
};
// Not input that is left, but taken by name where they open: the dialogs, which stop the game as in the original (platform::CityDialog): options, taxes,
// loans, budget, picksim, establish, obliterate, photo (a frame's picture), and "dialog" (app/ToolDialog.h: what the simulation thread asks).

constexpr bool LeftAllowed(std::string_view name) { return std::find(std::begin(kLeftAllowed), std::end(kLeftAllowed), name) != std::end(kLeftAllowed); }

// A thread-check build stops at a name that is not listed.
inline void AssertLeftAllowed([[maybe_unused]] std::string_view name) {
#if defined(OCB_THREADCHECK)
    if (!LeftAllowed(name)) ThreadCheckFail(("left:" + std::string(name) + " is not on kLeftAllowed").c_str());
#endif
}

}  // namespace platform
