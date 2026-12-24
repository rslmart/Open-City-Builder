// A test script's verbs with the simulation thread (built-in mod "simthread", port) go the way a player's input goes, in the game's own
// loop and while the city is free, so that a scripted play measures what a player gets. MoveScriptView: the camera verbs camscroll, zoom,
// rotate and look, on the main thread's camera. PlayScriptInput: the verbs that push input or run what a key runs. WaitForModels: the wait
// after a view change.
#pragma once

#include <atomic>
#include <functional>

#include "app/CityInbox.h"
#include "platform/CityLock.h"

namespace native {

struct ScriptView {
    std::function<void()> frame;   // one of the loop's
    std::function<bool()> free;    // the view can be moved without the city now
    std::function<void()> move;    // ... moves it so
    std::function<void()> held;    // the same on the city's camera, in a turn: where the view cannot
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
        else AskTurn(view.held);
        view.frame();
    }
    for (int i = 0; i < 2000 && (g_cityInbox.Waiting() != 0 || view.waits()); ++i) view.frame();
    return true;
}

// `input` pushes, pumps or commands between two of the loop's frames; `waits`: what it did is still to come (held input, a new view).
// Without the simulation thread it is just `input`.
inline void PlayScriptInput(const std::function<void()>& frame, const std::function<bool()>& waits, const std::function<void()>& input) {
    const platform::CityLoop loop;
    if (loop.Open()) frame();   // from here on the city is free between frames
    input();
    for (int i = 0; loop.Open() && i < 2000 && waits(); ++i) frame();
}

// The view has its models (app/NativeModelMaker.h), as the city's owner saw it with its last picture: what the script reads without the city.
inline std::atomic<bool> g_modelsIn{true};

// The script's wait for them, in the game's own loop. `now` asks the loader: with the city only. Returns the frames waited, at most `most`.
inline int WaitForModels(const std::function<void()>& frame, const std::function<bool()>& now, int most) {
    int frames = 0;
    bool turns = false;
    {
        const platform::CityLoop loop;
        turns = loop.Open();
        for (; frames < most && !(platform::OwnsCityLock() ? now() : g_modelsIn.load(std::memory_order_acquire)); ++frames) frame();
    }
    if (turns && frames) frame();   // with the city again: the script's picture has them
    return frames;
}

}  // namespace native
