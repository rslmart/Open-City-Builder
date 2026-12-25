// A test script's verbs with the simulation thread (built-in mod "simthread", port) go the way a player's input goes, in the game's own
// loop and while the city is free, so that a scripted play measures what a player gets. MoveScriptView: the camera verbs camscroll, zoom,
// rotate and look, on the main thread's camera. PlayScriptInput: the verbs that push input or run what a key runs. WaitForModels: the wait
// after a view change. BurstRound: what the verb inputburst presses.
#pragma once

#include <atomic>
#include <functional>
#include <vector>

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

enum class BurstKey { Tool, Left, Right, ZoomIn, ZoomOut, Escape };
struct BurstEvent {
    enum Type { KeyDown, KeyRepeat, KeyUp, Move, Drag, Down, Up, Wheel };   // Move, Drag, Down, Up: the mouse, the left button
    Type type;
    BurstKey key = BurstKey::Tool;
    float x = 0, y = 0;   // game points; a wheel's y: its notches
};
// One round of ordinary input, in this order: the low residential tool's key, a click on a panel, an arrow held (the other one each round),
// zoom in and out by key and by wheel, a short zoning drag that Escape undoes before the release, and Escape again to put the tool away.
inline std::vector<BurstEvent> BurstRound(int round, float panelX, float panelY, float zoneX, float zoneY) {
    using B = BurstEvent;
    std::vector<B> events;
    const auto key = [&](B::Type type, BurstKey which) { events.push_back({type, which}); };
    const auto tap = [&](BurstKey which) { key(B::KeyDown, which), key(B::KeyUp, which); };
    const auto mouse = [&](B::Type type, float x, float y) { events.push_back({type, BurstKey::Tool, x, y}); };
    tap(BurstKey::Tool);
    mouse(B::Move, panelX, panelY), mouse(B::Down, panelX, panelY), mouse(B::Up, panelX, panelY);
    const BurstKey arrow = round % 2 ? BurstKey::Left : BurstKey::Right;
    key(B::KeyDown, arrow), key(B::KeyRepeat, arrow), key(B::KeyRepeat, arrow), key(B::KeyUp, arrow);
    tap(BurstKey::ZoomIn), tap(BurstKey::ZoomOut);
    mouse(B::Wheel, 0, 1), mouse(B::Wheel, 0, -1);
    mouse(B::Move, zoneX, zoneY), mouse(B::Down, zoneX, zoneY), mouse(B::Drag, zoneX + 20, zoneY + 10), mouse(B::Drag, zoneX + 40, zoneY + 20);
    tap(BurstKey::Escape);
    mouse(B::Up, zoneX + 40, zoneY + 20);
    tap(BurstKey::Escape);
    return events;
}

}  // namespace native
