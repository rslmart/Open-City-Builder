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
    {"tool:network", "N7"},    // a press while the bridges' window is up
    {"tool:query", "N7"},
    {"window:0c525b9e", "N7"},   // the bridges' window itself
    // the view's own input. A tool that lacks what is asked for names itself (cSC4ViewInputControl::LeftName); else the generic name
    {"tool:drive", "N9"},
    {"tutorial", "tut"},       // all input, while one that a cheat started runs in a city with a simulation thread
    {"tools", "D3"},           // the street and building tools of the My Sims; the wheel and the tilt while the drawing keeps no picture (cSC43DRender::AsksFreely)
    {"event", "D3"},           // there is no view
    {"focus", "stays"},        // the window's, where it pauses the game or lets it go on
    {"command", "stays"}, {"save", "stays"}, {"leave", "stays"}, {"quit", "stays"}, {"cheat", "stays"},   // a key's (cSC4View3DWin::TakesCityAs)
    {"keys", "N9"},            // a tool that hears them with the main thread only, also one that came after the key (ToolEvents::AwaitMain)
    // window:<id>, the window that needs the city: the buttons that P7 and M1 to M6 own
    {"window:2988bc85", "P7"}, {"window:c988bc79", "P7"}, {"window:4988bc6a", "P7"}, {"window:8988bc94", "P7"},   // the panel buttons
    {"window:99887755", "P7"}, {"window:abc54125", "P7"}, {"window:49edf9b7", "P7"}, {"window:00000041", "P7"},   // ... and sub-panels
    {"window:15200002", "P7"}, {"window:15200003", "P7"},
    {"window:29920899", "M1"}, {"window:a998af42", "M1"}, {"window:c998af00", "M1"}, {"window:00000030", "M1"},   // zones
    {"window:8991ee08", "M1"}, {"window:899231e6", "M1"}, {"window:152231f3", "M1"}, {"window:4a551a6b", "M1"},   // landscape, flora
    {"window:29923215", "M1"}, {"window:6a3d638c", "M1"}, {"window:ea32ddbb", "M1"}, {"window:8a32dddb", "M1"},
    {"window:c99231da", "M1"}, {"window:4a22ea06", "M1"}, {"window:4a32ddc7", "M1"}, {"window:0a32ddd2", "M1"},
    {"window:ea32dde5", "M1"}, {"window:49e95d2b", "M1"}, {"window:00000036", "M1"},
    {"window:69b9324a", "M1"},                                                                                    // disasters
    {"window:a9ed5617", "M2"}, {"window:ab9537b7", "M2"}, {"window:2992f72c", "M2"},                              // day/night, signs, close
    {"window:4bfc8c2f", "M2"}, {"window:0992fd36", "M2"}, {"window:00000001", "M2"}, {"window:09de87ae", "M2"},   // dispatch
    {"window:e9de87a7", "M2"}, {"window:69a30679", "M2"}, {"window:6bfc8c55", "M2"}, {"window:00000033", "M2"},
    {"window:00000003", "M4"}, {"window:00000034", "M4"}, {"window:00000037", "M4"}, {"window:00000038", "M4"},   // civic
    {"window:00000042", "M4"}, {"window:89dd5405", "M4"}, {"window:09930709", "M4"},
    {"window:e99234b3", "M4"}, {"window:299237bf", "M4"}, {"window:a99234a6", "M4"}, {"window:2b730c5b", "M4"},   // transport
    {"window:2b79e398", "M4"}, {"window:ea6e379d", "M4"}, {"window:6999bf56", "M4"}, {"window:00000029", "M4"},
    {"window:00000031", "M4"},
    {"window:00000032", "M4"}, {"window:00000035", "M4"}, {"window:00000039", "M4"}, {"window:00000040", "M4"},   // utilities
    {"window:abb27a7a", "M5"}, {"window:abb27b91", "M5"}, {"window:ebf9e342", "M5"}, {"window:ebfac717", "M5"},   // vehicles
    {"window:ebfac718", "M5"}, {"window:ebfac719", "M5"}, {"window:ebfac720", "M5"},
    {"window:0aa44502", "M5"}, {"window:0aa44503", "M5"}, {"window:0aa44504", "M5"}, {"window:0aa44505", "M5"},   // terrain tools
    {"window:8b96b73e", "M6"}, {"window:4bb92c1f", "M6"},                                                         // route query, escape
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
