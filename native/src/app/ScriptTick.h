// What the main thread does with the city in a frame that goes by turns and has none (built-in mod "simthread", port; platform/CityLock.h): the
// questions the simulation thread asks (app/ToolDialog.h), the input that no free path takes (Frame()), and the script server's tick. A script's commands reach the city and the windows, so the tick is the
// main thread's: it takes the city for the tick alone, only while a script waits to go on. In a turn, and in every other frame, the script server
// ticks in its old place.
// The shipped game never comes here: none of its data starts a script on the script server (the advisors', the automata's and the tutorials' Lua
// runs inside the systems that own it), only -LuaScript:, the cheat box's script command and the kit's "slua" do. Such a script takes the city
// once in each frame until it ends, and needs it: each of its commands reaches the city or a window and hands its result back at once.
#pragma once

#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/TurnCause.h"

namespace native {

// `work` with the city, taken by name and in no turn. Ahead of it, as in a turn: events (what the main thread queued for the city) and what
// `messages` holds for a turn (the camera's moves), then what that left for the city. over: the last of it with the city. If the city went in it,
// or another was loaded, this thread keeps it (platform::SetCityUp). Where this thread has the city already it is the same work, and nothing is over.
template <class Events, class Work, class Over>
void TakeCityFor(const char* name, Events&& events, cGZMessageServer2* messages, Work&& work, Over&& over) {
    const bool had = platform::OwnsCityLock();
    const platform::CityExclusive city(name);
    events();
    if (messages) messages->SendFree(true);
    events();
    work();
    if (!had) over();
}

// A frame's take for what is due (platform/TurnCause.h; app/linux/game_main_linux.cpp TakeLeft): all of that is done with it, so what the last step
// found is over until the next one, and plan() counts the interval to the next take from here. A cause that stays does not take the city for every picture.
template <class Events, class Plan, class Work, class Over>
void TakeDue(const char* name, Events&& events, cGZMessageServer2* messages, Plan&& plan, Work&& work, Over&& over) {
    TakeCityFor(name, events, messages, [&] {
        platform::CityCauses() = 0;
        plan();
        work();
    }, over);
}

// waits: a script waits to go on. held: input still waits, and is handled first.
template <class Waits, class Events, class Tick, class Over>
void TickScriptsWithoutTurn(bool held, Waits&& waits, Events&& events, cGZMessageServer2* messages, Tick&& tick, Over&& over) {
    if (!waits() || held) return;
    TakeCityFor("script", events, messages, [&] { if (!platform::CityLockData().asking) tick(); }, over);   // a question that came just now comes first: the next frame shows it
}

}  // namespace native
