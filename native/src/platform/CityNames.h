// The names by which the main thread may have the whole city (built-in mod "simthread", port): platform/CityLock.h, CityExclusive. All else that a
// player does goes on while the simulation runs. A closed list, looked up by the compiler: CityExclusive("another") does not compile.
#pragma once

#include <string_view>

namespace platform {

struct CityUse { const char *name, *why; };   // what was done, and why the game stands still for it, as the original's one thread did for everything
inline constexpr CityUse kCityUses[] = {
    {"load", "a city is entered: all of it is read, and until that is done there is none to simulate"},
    {"save", "Ctrl+S, the options bar, Auto Save: to ask for it, and for the moment in which the new file takes the old one's place; all of the player's own for a city that has no pictures yet"},
    {"leave", "F8, to the region: the question whether to save, then the city goes"},
    {"quit", "F12, Ctrl+Q: the same, and the game ends"},
    {"obliterate", "the obliterate button: the question, then the city goes and an empty one comes"},
    {"photo", "the snapshot and the album: a picture of one moment, a dialog, and the city's own folder"},
    {"options", "the game, graphics or sound options: a dialog; what is chosen changes the drawing and the city at once"},
    {"taxes", "the budget's taxes: a dialog on the figures as they were when it opened"},
    {"loans", "the budget's loans: the same"},
    {"budget", "a department of the budget: the same"},
    {"picksim", "a My Sim is chosen: a dialog whose sims and vehicles must not go meanwhile"},
    {"establish", "mayor mode in a new city: the dialog for its names, which it has before anything is built"},
    {"cheat", "Ctrl+X, the cheat box: a dialog; a cheat may change anything"},
    {"dialog", "any other dialog, also one that the simulation asked for: the game waits for the answer"},
    {"terrain", "a tool on the whole terrain (erosion, weather and the like): every cell changes in one piece"},
    {"command", "a line sent to the game's command port, a debugging way: it may do anything, and its answer is sent back at once"},
    {"script", "a Lua script or a test script runs: each of its commands has its result at once"},
    // No ordinary picture: those are drawn from what the steps copied (cSC43DRender::AsksWhole). Counted apart: pictures= in the frame line.
    {"picture", "a debugging switch (SC4_SCENECHECK, the dynamic view off, bounding boxes): each picture is drawn from the city itself"},
};

// One of them, or none. A name that is not there has no value for the compiler.
class CityName {
public:
    constexpr CityName() = default;
    consteval CityName(const char* name) {
        for (const CityUse& use : kCityUses)
            if (std::string_view(use.name) == name) use_ = &use;   // the place in the list, which is one for all of the program
        if (!use_) NotOnTheList();
    }
    constexpr explicit operator bool() const { return use_ != nullptr; }
    constexpr const char* Text() const { return use_ ? use_->name : "none"; }
    constexpr bool operator==(const CityName&) const = default;

private:
    static void NotOnTheList();
    const CityUse* use_ = nullptr;
};

}  // namespace platform
