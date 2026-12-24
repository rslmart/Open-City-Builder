// A test script's verbs with the simulation thread (built-in mod "simthread", port) go the way a player's input goes, in the game's own
// loop and while the city is free, so that a scripted play measures what a player gets. MoveScriptView: the camera verbs camscroll, zoom,
// rotate and look, on the main thread's camera. PlayScriptInput: the verbs that push input or run what a key runs.
#pragma once

#include <functional>

#include "platform/CityLock.h"
#include "platform/ToolEvents.h"

namespace native {

struct ScriptView {
    std::function<void()> frame;   // one of the loop's
    std::function<bool()> free;    // the view can be moved without the city now
    std::function<void()> move;    // ... moves it so
    std::function<void()> held;    // the same on the city's camera, with the city taken for it: where the view cannot
    std::function<bool()> waits;   // what was asked is not the city's yet, or not the picture's
};

// `times` moves, a frame after each. False: no simulation thread (the mod off, lockstep), nothing is done: the caller moves as ever.
inline bool MoveScriptView(const ScriptView& view, int times = 1) {
    const platform::CityLoop loop;
    if (!loop.Open()) return false;
    view.frame();   // from here on the city is free between frames
    for (int i = 0; i < 30 && !view.free(); ++i) view.frame();   // the loop's first pictures
    for (int i = 0; i < times; ++i) {
        if (view.free()) view.move();
        else {
            const platform::CityExclusive city("script");
            view.held();
        }
        view.frame();
    }
    for (int i = 0; i < 2000 && (!platform::ToolEventQueue().Empty() || view.waits()); ++i) view.frame();
    return true;
}

// For its scope a verb's frames are the loop's and what it pushes, pumps or commands comes between two of them; the scope's end waits
// while `waits`: what it did is still to come (held input, a new view). Without the simulation thread it does nothing.
class PlayedInput {
public:
    PlayedInput(std::function<void()> frame, std::function<bool()> waits) : frame_(std::move(frame)), waits_(std::move(waits)) {
        if (loop_.Open()) frame_();   // from here on the city is free between frames
    }
    ~PlayedInput() {
        for (int i = 0; loop_.Open() && i < 2000 && waits_(); ++i) frame_();
    }
    PlayedInput(const PlayedInput&) = delete;
    PlayedInput& operator=(const PlayedInput&) = delete;

private:
    const platform::CityLoop loop_;
    std::function<void()> frame_;
    std::function<bool()> waits_;
};

inline void PlayScriptInput(const std::function<void()>& frame, const std::function<bool()>& waits, const std::function<void()>& input) {
    const PlayedInput played(frame, waits);
    input();
}

}  // namespace native
