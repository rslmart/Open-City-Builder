// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Moves, the left button's press and release, the right one's for a tool that takes it (DownR, UpR), the right click that centres the view (Centre:
// no tool hears it), the mouse that leaves the view (Exit), calls for the city that a window or a sound makes without a turn (Call: the speed, a
// pause), the view's commands that change the tool stack (its id: the tool is made where the command is carried out), and the keys and the
// characters, while all tools hear them so (ToolState::keys): all in the same order. A change of the stack in a turn hands
// on first what waits here. A dialog that a tool opens (Ask) is the main thread's, with the city taken for it (app/ToolDialog.h); its answer comes
// back through this queue, before the events behind it. A key that ends at a shortcut goes on to the main thread, before those behind it: as a
// reply (ToolReplies), or, if the command needs the city, as a step for which that is taken (AwaitMain).
// All input is one line (port): the window system's events wait in app/NativeInput.h's HeldInput, and the oldest is taken when the one before
// it is finished (Unfinished), wherever that one went: this queue, its later step on the main thread, a window. So who hears an event is
// decided with all before it done. app/NativeWinMgr.h's InputMayGo is the one gate. Which keys and buttons were down goes with each (InputKeys.h).
// The tools' answers for the windows (texts at the pointer, the cost, the cursor, the capture) go the other way through ToolReplies.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <utility>

#include "platform/CityLock.h"
#include "platform/InputKeys.h"
#include "platform/Painting.h"

namespace platform {

enum class ToolEventKind : std::uint8_t { Move, DownL, UpL, DownR, UpR, Centre, Exit, Command, Call, KeyDown, KeyUp, Char };

struct ToolEvent {
    ToolEventKind kind = ToolEventKind::Move;
    int x = 0, y = 0;         // of the view; a command's or a key's: where the mouse was
    std::uint32_t mods = 0;   // Shift 1, Control 2, Alt 4, the left, right and middle button 0x10, 0x20, 0x40; a key's as its message has them
    std::uint32_t press = 0;  // DownL: its number (ToolEvents::NextPress)
    std::uint32_t id = 0;     // Command: which; the key; the character
    double at = 0;            // when it was sent
    std::function<void()> call = {};   // Call: made with the city, by whoever has it next. Command: what makes the tool, if a panel does (item is set)
    bool late = false;        // UpL: made on a picture of a view that the city has left (cSC4View3DWin::PickTerrain)
    bool stays = false;       // Call: a save leaves it waiting, being a paint's (CityCall's `later`) or a read that keeps its place behind the clicks
    std::uint32_t above = 0;  // a key's: the command that a window above the view has for it (platform::KeyCommands), asked at the send. 0: none
    std::uint32_t item = 0;   // Command: 0, the view's command `id`; else the catalog item `id` of this type
    InputKeys keys = {};      // set by Push
    std::int64_t view = -1;   // a mouse event's: the view that it was made on, and where that was (cSC43DRender::ViewPlace); -1: not noted
    float viewX = 0, viewY = 0;
    bool resting = false;     // Move: the view moved under a mouse that rests (kMsgCameraTargetDone)
    bool Mouse() const { return kind <= ToolEventKind::Centre; }
    bool Key() const { return kind >= ToolEventKind::KeyDown; }
    bool ModifierKey() const { return Key() && id - 0x10u < 3u; }   // Shift, Control, Alt: no shortcut is one alone
    bool Pressed() const { return Mouse() && (kind != ToolEventKind::Move || (mods & 0x10) != 0); }   // a part of a drag or a click
    // ToolEvents::Unfinished: what waits for it. 0: nothing does; a drag's move: all but another move, for they come faster than the frames.
    std::uint32_t Weight() const { return kind == ToolEventKind::Move && Pressed() ? kDragMove : Pressed() || Key() || kind == ToolEventKind::Command; }
    static constexpr std::uint32_t kDragMove = 0x10000;
};

struct ToolState {
    std::uint32_t top = 0;        // the top tool's id, 0: none
    std::uint8_t depth = 0;       // of the stack
    bool hover = false;           // all that hear a move take it from the simulation thread (cSC4ViewInputControl::HoverOnSimThread)
    bool press = false;           // ... and the left button's press, the moves with it held and its release (PressOnSimThread)
    bool captures = false;        // one of them captures the mouse at a press
    bool selfScrolling = false;   // the top tool scrolls the view itself
    bool keys = false;            // the tools hear the keys through the queue (KeysOnSimThread)
    bool chars = false;           // one hears characters (HearsCharacters): they are sent too
    bool right = false;           // one takes the right button (TakesRightButton): it is sent to them, and no pan begins
    // platform/LeftAllowed.h's name of the first tool on the stack that lacks hover, press or keys; null: none, or it has none.
    const char *noHover = nullptr, *noPress = nullptr, *noKeys = nullptr;
    bool tutorial = false;        // one runs: it filters the mouse and hears of the palettes, so all input takes the city (native::WhyHeld)
    bool operator==(const ToolState&) const = default;
};

// None of the calls that it is given (call, Ask, Return, AwaitMain) may throw: what is counted as open would never be finished.
class ToolEvents {
public:
    struct Waits { double longestMs = 0; std::uint32_t count = 0; };

    // The main thread, which does not have the city (a Call also with it: CityCall). `seen`, a mouse event's: false, it is not sent. Asked
    // under the queue's lock, so that the city's view cannot change between the answer and the event's place in the queue (WhileNoMouseWaits).
    bool Push(ToolEvent event, const std::function<bool()>& seen = {}) {
        event.at = PerfNowMs();
        event.keys = KeysToSend();
        {
            const std::lock_guard lock(mutex_);
            if (seen && !seen()) return false;
            // The view under a mouse that rests: the last says it all (the first may be in Drain's hands).
            if (event.resting && waiting_.size() > 1 && waiting_.back().resting) {
                open_.fetch_sub(waiting_.back().Weight(), std::memory_order_relaxed);
                waiting_.pop_back();
            }
            open_.fetch_add(event.Weight(), std::memory_order_relaxed);
            waiting_.push_back(std::move(event));
            event.call = nullptr;   // moved, it may be a copy (Return): gone before the city's owner can let go of the other
            if (WaitsForTurn()) return true;   // behind one that does
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
        return true;
    }
    // The city's owner: `change` changes the view that the tools pick with. Not while a mouse event waits: that was made on the view there is.
    template <class Change>
    void WhileNoMouseWaits(Change&& change) {
        const std::lock_guard lock(mutex_);
        if (std::none_of(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.Mouse(); })) change();
    }
    // The city's owner. Each event leaves the queue before it is handled, and may be handled by a call that drains in turn. One that `takes`
    // refuses stays, with all behind it, for the main thread's next turn.
    template <class Takes, class Handle>
    void Drain(Takes&& takes, Handle&& handle) {
        const Handled scope(handling_);
        for (;;) {
            ToolEvent event;
            Answer answer;
            {
                const std::lock_guard lock(mutex_);
                if (!answers_.empty()) {   // looked for under the lock that clears the flag: one that comes now sets it again
                    answer = std::move(answers_.front());
                    answers_.pop_front();
                } else if (AwaitsMain() && OnMainThread() && !CityLockData().asking) {   // a question that waits, and its answer, come first
                    awaitsMain_.store(nullptr, std::memory_order_relaxed);
                    answer = std::exchange(mainStep_, {});
                } else {
                    CityLockData().toolEvents.store(false, std::memory_order_relaxed);
                    turn_.store(false, std::memory_order_relaxed);
                    if (waiting_.empty() || CityLockData().asking || AwaitsMain()) return;
                    event = waiting_.front();
                }
            }
            if (answer) {
                answer();
                continue;
            }
            const bool taken = takes(std::as_const(event));
            {
                const std::lock_guard lock(mutex_);
                if (!taken) {
                    turn_.store(true, std::memory_order_relaxed);
                    CityLockData().toolEvents.store(!answers_.empty(), std::memory_order_relaxed);   // an event may have come meanwhile, or an answer
                    return;
                }
                waiting_.pop_front();
                CityLockData().toolEvents.store(!waiting_.empty() || !answers_.empty(), std::memory_order_relaxed);
                waits_.longestMs = std::max(waits_.longestMs, PerfNowMs() - event.at);
                ++waits_.count;
            }
            AssertCityOwner("the tools' events");
            const std::uint32_t view = drops_;
            const InputScope keys(&event.keys);
            const PaintScope city(false);   // a paint may have opened the dialog whose loop this is
            handle(std::as_const(event));
            if (view == drops_) handled_ += event.Weight();   // else the city view went with it, and Drop counts none
        }
    }
    // The city's owner, for a save: the calls for the city that wait, and those that they make, now and in their order. All else stays where it
    // is, a call that `stays` too.
    void DrainCalls() {
        const Handled scope(handling_);
        for (;;) {
            ToolEvent event;
            {
                const std::lock_guard lock(mutex_);
                const auto next = std::find_if(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.kind == ToolEventKind::Call && !e.stays; });
                if (next == waiting_.end()) return;
                event = std::move(*next);
                waiting_.erase(next);
                if (waiting_.empty() && answers_.empty()) CityLockData().toolEvents.store(false, std::memory_order_relaxed);
            }
            AssertCityOwner("a call for the city");
            const InputScope keys(&event.keys);
            const PaintScope city(false);
            event.call();
        }
    }
    // A dialog. The simulation thread asks and goes on to the end of what it does; the main thread looks at Asks() in every frame and makes
    // `show` there (app/ToolDialog.h), all of it: the windows, the loop, what they say. What `show` returns is called by the next Drain, ahead of
    // the events. The simulation stands from the question to the answer, outside of any call and without the city. Both have the keys of the
    // event that asked, which is finished with the answer.
    using Answer = std::function<void()>;
    void Ask(std::function<Answer()> show) {
        {
            const std::lock_guard lock(mutex_);
            open_.fetch_add(1, std::memory_order_relaxed);
            asked_.push_back([this, show = std::move(show), keys = KeysToSend()] {
                const InputScope scope(&keys);
                return Rest(show(), keys);
            });
            CityLockData().asking = true;
        }
    }
    std::atomic<bool> dialogWaits{false};   // the main thread's, for the simulation thread: a button of the mouse is held or a dialog is open, so none may open
    int pointerX = 0, pointerY = 0;   // the city's owner's: where the mouse was at the last event that the view heard
    bool quit = false;   // main thread only: the player has closed the game, and is asked nothing more
    bool Asks() const { return CityLockData().asking && !quit; }   // the main thread: something waits to be shown
    void ShowAsked() {   // main thread, with the city
        AssertMainSide("a tool's dialog");
        if (std::exchange(showing_, true)) return;   // a dialog's loop: the next one comes after it
        const std::uint32_t view = drops_;
        while (!quit && view == drops_) {   // the player may close the game under a dialog
            std::function<Answer()> show;
            {
                const std::lock_guard lock(mutex_);
                if (asked_.empty()) break;
                show = std::move(asked_.front());
                asked_.pop_front();
            }
            Answer answer = show();
            const std::lock_guard lock(mutex_);
            if (view == drops_) answers_.push_back(std::move(answer));   // else the city view went under the dialog
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        showing_ = false;
        {
            const std::lock_guard lock(mutex_);
            CityLockData().asking = !asked_.empty();   // what is not shown after `quit` waits for Drop, as if it had come later
        }
        citylock::Wake(CityLockData());
    }
    // A reply (ToolReplies) hands a call back to the city's owner. Also what it holds is let go there: the call is made in its place in the
    // queue, for a moved std::function may copy what it holds, and the copy would be let go here.
    template <class Call>
    void Return(Call call) {
        if (!CityWorkerExists() || OwnsCityLock()) return call();
        {
            const std::lock_guard lock(mutex_);
            answers_.emplace_back(std::move(call));
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
    }
    // The rest of the event now handled is the main thread's, with the city, which it takes by the name `city` (platform/LeftAllowed.h): its next
    // Drain makes `step`, and those behind it wait for that. The city's owner, in Drain's handle.
    void AwaitMain(Answer step, const char* city) {
        const std::lock_guard lock(mutex_);
        open_.fetch_add(1, std::memory_order_relaxed);
        mainStep_ = Rest(std::move(step), KeysToSend());
        awaitsMain_.store(city, std::memory_order_relaxed);
    }
    const char* AwaitsMain() const { return awaitsMain_.load(std::memory_order_relaxed); }   // the name; null: nothing does
    // Who did not take the event that waits for the main thread (platform/LeftAllowed.h's names). Set by `takes`.
    void Refused(const char* name) { refusedBy_.store(name, std::memory_order_relaxed); }
    const char* RefusedBy() const { return refusedBy_.load(std::memory_order_relaxed); }
    // The main thread: is something here not finished that the next input, a mouse move or another, waits for (ToolEvent::Weight)? From the send
    // until it is handled, with what it left for the main thread (Ask, AwaitMain), and State() shows what it did; any event once it is refused.
    bool Unfinished(bool move = false) const {
        return (open_.load(std::memory_order_acquire) & (move ? ToolEvent::kDragMove - 1 : ~0u)) != 0 || WaitsForTurn();
    }
    double FinishedAt() const { return finishedAt_.load(std::memory_order_relaxed); }   // SC4_PERFLOG: when something here last became finished
    bool Empty() {   // a panel's call (CityCallsAtOnce), tests and a test script's input verbs
        const std::lock_guard lock(mutex_);
        return waiting_.empty();
    }
    bool Handling() const { return handling_ != 0; }   // the city's owner: inside Drain
    // The mouse's capture. The window manager has it, on the main thread, which takes it at a press if the tools will and gives it back at the
    // release: the moves between must not go to the window under the mouse meanwhile. The tool's own calls are noted here (the city's owner).
    void SetCaptured(bool on) { captured_ = on; }
    bool Captured() const { return captured_; }
    std::uint32_t NextPress() { return ++press_; }   // main thread only
    std::uint32_t LastPress() const { return press_; }
    bool WaitsForTurn() const { return turn_.load(std::memory_order_relaxed); }   // the simulation thread did not take one
    void (*dropInput)() = nullptr;   // the input that has not come here yet (app/NativeInput.h)
    void Drop() {   // the city view goes (with the city)
        std::deque<ToolEvent> waiting;   // they hold tools and counted things, whose end may come to this queue: gone after the lock
        std::deque<std::function<Answer()>> asked;
        std::deque<Answer> answers;
        Answer step;
        if (dropInput) dropInput();
        const std::lock_guard lock(mutex_);
        waiting.swap(waiting_);
        asked.swap(asked_);
        answers.swap(answers_);
        ++drops_;
        CityLockData().asking = false;
        turn_.store(false, std::memory_order_relaxed);
        step = std::exchange(mainStep_, {});
        awaitsMain_.store(nullptr, std::memory_order_relaxed);
        open_.store(0, std::memory_order_relaxed);
        CityLockData().toolEvents.store(false, std::memory_order_relaxed);
        handled_ = 0;
        pointerX = pointerY = 0;   // the next city's view has heard of none
        Publish({});
    }
    Waits TakeWaits() {   // since the last call
        const std::lock_guard lock(mutex_);
        return std::exchange(waits_, {});
    }

    // One word, so what is read is of one moment. Published by the city's owner before it lets the city go.
    void Publish(const ToolState& s) {
        state_.store(std::uint64_t{s.top} | std::uint64_t{s.depth} << 32 | std::uint64_t{s.hover} << 40 | std::uint64_t{s.selfScrolling} << 41 |
                         std::uint64_t{s.press} << 42 | std::uint64_t{s.captures} << 43 | std::uint64_t{s.keys} << 44 | std::uint64_t{s.tutorial} << 45 |
                         std::uint64_t{s.chars} << 46 | std::uint64_t{s.right} << 47,
                     std::memory_order_relaxed);
        noHover_.store(s.noHover, std::memory_order_relaxed);   // names only: of another moment than the word, they are a tool's still
        noPress_.store(s.noPress, std::memory_order_relaxed);
        noKeys_.store(s.noKeys, std::memory_order_relaxed);
        if (handled_ && PerfLogOn()) finishedAt_.store(PerfNowMs(), std::memory_order_relaxed);   // before the release below: who sees it finished sees this
        open_.fetch_sub(std::exchange(handled_, 0), std::memory_order_release);   // after what they set (AwaitMain, asking, the state)
    }
    ToolState State() const {
        const std::uint64_t word = state_.load(std::memory_order_relaxed);
        const auto bit = [word](int at) { return (word >> at & 1) != 0; };
        return {.top = static_cast<std::uint32_t>(word), .depth = static_cast<std::uint8_t>(word >> 32), .hover = bit(40), .press = bit(42), .captures = bit(43),
                .selfScrolling = bit(41), .keys = bit(44), .chars = bit(46), .right = bit(47), .noHover = noHover_.load(std::memory_order_relaxed),
                .noPress = noPress_.load(std::memory_order_relaxed), .noKeys = noKeys_.load(std::memory_order_relaxed), .tutorial = bit(45)};
    }

private:
    struct Handled {   // Handling()
        int& depth;
        explicit Handled(int& d) : depth(d) { ++depth; }
        ~Handled() { --depth; }
    };

    // What is left of an event, one more in open_: made with the event's keys, and then finished as an event is.
    Answer Rest(Answer call, InputKeys keys) {
        return [this, view = drops_, call = std::move(call), keys] {
            const InputScope scope(&keys);
            if (call) call();
            if (view == drops_) ++handled_;
        };
    }

    CountedMutex<std::mutex, CountedLockId::Tools> mutex_;   // the queue and its waits; the last of the lock order
    std::deque<ToolEvent> waiting_;
    std::deque<std::function<Answer()>> asked_;
    std::deque<Answer> answers_;
    Answer mainStep_;
    bool showing_ = false;      // main thread only
    std::uint32_t drops_ = 0;   // with the city lock
    Waits waits_;
    std::atomic<bool> turn_{false};   // changed under mutex_
    std::atomic<const char*> awaitsMain_{nullptr};
    std::atomic<std::uint32_t> open_{0};   // the weights of the events that are not finished, 1 for each Rest ...
    std::atomic<const char*> refusedBy_{"tools"}, noHover_{nullptr}, noPress_{nullptr}, noKeys_{nullptr};
    std::atomic<std::uint64_t> state_{0};
    std::atomic<double> finishedAt_{0};
    int handling_ = 0;         // with the city lock
    bool captured_ = false;    // the same
    std::uint32_t handled_ = 0;   // the same: ... of those handled since the last Publish
    std::uint32_t press_ = 0;  // main thread only
};

inline ToolEvents& ToolEventQueue() {
    static ToolEvents events;
    return events;
}

// What waits is made now by this thread, which has the city: before a change of the tools.
inline void FinishToolEvents() {
    const CityLockState& city = CityLockData();
    if (city.mode != SimThreadMode::Normal || !CityWorkerExists() || !OwnsCityLock() || ToolEventQueue().Handling()) return;
    if (ToolEventQueue().Asks()) ToolEventQueue().ShowAsked();   // a dialog one of them opened comes first
    city.hooks->HandleToolEvents();
}

inline bool OnSimThread() { return CityHasSteps() && !OnMainThread(); }

// A tool's dialog: `after` gets what `show` returns. Both at once where this is neither the simulation thread nor ahead of a save. There the
// caller returns before either, and both hold by value what they work on. The tool itself stays: a change of the tools waits for the answer, and
// when the city view goes neither is called.
template <class Show, class After>
void AskInTurn(Show show, After after) {
    if (!OnSimThread() && !tAheadOfSave) return after(show());
    ToolEventQueue().Ask([show = std::move(show), after = std::move(after)]() mutable -> ToolEvents::Answer {
        return [after = std::move(after), result = show()]() mutable { after(result); };
    });
}
template <class Show>
auto AskInTurn(Show show) {   // where it waits nothing has a use for what it returns
    if (!OnSimThread() && !tAheadOfSave) return show();
    AskInTurn(std::move(show), [](const auto&) {});
    return decltype(show()){};
}

// What a tool on the simulation thread wants of the windows. The main thread makes these calls in its next frame, in order, without the city
// and without a turn for them; a turn makes them before anything else, so what it does itself comes after them. What a save's calls want of the
// windows is made once they all are (FinishCityCalls).
class ToolReplies {
public:
    static bool Wait() { return OnSimThread() || tAheadOfSave; }
    template <class Call>
    void Make(Call&& call, bool stays = false) {   // at once where they do not wait. stays: no save makes it (Run)
        if (!Wait()) return call();
        const std::lock_guard lock(mutex_);
        waiting_.push_back({std::forward<Call>(call), stays});
    }
    void Run(bool aheadOfSave = false) {   // main thread
        std::deque<Reply> calls;
        {
            const std::lock_guard lock(mutex_);
            calls.swap(waiting_);
            if (aheadOfSave) {   // those that stay go back, in their order
                const auto kept = std::stable_partition(calls.begin(), calls.end(), [](const Reply& r) { return !r.stays; });
                waiting_.assign(std::make_move_iterator(kept), std::make_move_iterator(calls.end()));
                calls.erase(kept, calls.end());
            }
        }
        for (const Reply& reply : calls) reply.call();
    }
    void Drop() {   // the city view goes
        std::deque<Reply> calls;   // gone after the lock, as the events' (ToolEvents::Drop)
        const std::lock_guard lock(mutex_);
        calls.swap(waiting_);
    }

private:
    struct Reply {
        std::function<void()> call;
        bool stays;
    };
    friend struct CountedLocksTest;
    CountedMutex<std::mutex, CountedLockId::Replies> mutex_;   // as the events'
    std::deque<Reply> waiting_;
};

inline ToolReplies& ToolReplyQueue() {
    static ToolReplies replies;
    return replies;
}

// Something that changes the view's tools, or is a command for the view, and comes from a step or a script: it is made in the line of the tools'
// events, by whoever has the city, behind the step and never inside a save. In a tutorial city it is asked, as all input there is the main thread's.
inline bool ToolsMayChange() { return !ToolReplies::Wait() || (!tAheadOfSave && ToolEventQueue().Handling() && !ToolEventQueue().State().tutorial); }
inline void BehindStep(std::function<void()>&& call) {
    if (ToolEventQueue().State().tutorial) return (void)AskInTurn([call = std::move(call)] { call(); return true; });
    ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = std::exchange(call, nullptr), .stays = true});
}

// Before a save is written, also one that an event being handled has asked for: the calls for the city that wait are made now, by this
// thread, which has it. Clicks and keys stay, and count as made after the save, with the reads that wait for them (`stays`) and the answers
// of those. What a call does to the city is in the file; a dialog that it opens comes in the next frame (AskInTurn), and a window
// (cSC4View3DWin::HearLink).
inline void FinishCityCalls() {
    const CityLockState& city = CityLockData();
    if (city.mode != SimThreadMode::Normal || !CityWorkerExists() || !OwnsCityLock()) return;
    const bool outer = tAheadOfSave, shows = OnMainThread() && !outer;
    if (shows) ToolReplyQueue().Run(true);   // what was answered before is shown first
    tAheadOfSave = true;
    ToolEventQueue().DrainCalls();
    tAheadOfSave = outer;
    if (shows) ToolReplyQueue().Run(true);   // now, not in the next frame: this thread goes on with the city, and its own calls come after these
}

// ---- what a panel wants of the city ----------------------------------------------------------------------------------------
// CityCall(token, work, show), the mirror of AskInTurn: `work` is made with the city and returns a value, `show(value)` on the main thread.
// Both at once with the mod off, in lockstep, or with the city in hand, no event being handled and nothing waiting; else behind what waits,
// `show` in a later frame (made by the main thread's own drain: at once, after what was before; ahead of a save: after all that wait).
// `work` holds by value what it needs and looks the city's things up itself: the panel may be gone. A change is made though its token died;
// a save makes those that wait first (FinishCityCalls), a city that is left drops them. `stays`: a read whose place behind the clicks and keys
// matters, or whose answer changes the tools: it writes nothing, and a save leaves it and its answer where they are.
// `show` only shows, from the value and the panel: it runs only while its token lives. One token for each thing shown; Cancel() at a hide or
// another choice; a CityRefresh made at once cancels it too, being newer than every answer under way.
// What a window's step sends unasked (its picture) keeps an Ask of the same token, which the window handed to the city.
// CityRefresh is "read again": one call under way for a token, and one more after it if wanted meanwhile, with the latest `work` and `show`.

class CityToken;
template <class Work, class Show>
void CityCall(const CityToken& token, Work work, Show show, bool stays = false);

// A panel keeps one for each thing that it shows of the city, apart from what a call holds. All of it is the main thread's.
class CityToken {
public:
    CityToken() = default;
    CityToken(const CityToken&) = delete;
    CityToken& operator=(const CityToken&) = delete;
    ~CityToken() { Cancel(); }
    // No answer on its way is shown any more: a hide, another view or choice, the panel's shutdown.
    void Cancel() { *state_ = {state_->serial + 1}; }

private:
    struct State {
        std::uint32_t serial = 0;
        bool asked = false;            // a CityRefresh is under way
        std::function<void(CityToken&)> again = {};   // ... and this one was wanted since
    };

public:
    // What an answer holds of its token: the number of the choice that it is for. It may be kept and copied with the city.
    class Ask {
    public:
        bool Lives() const { return state_ && state_->serial == serial_; }   // the main thread, before the panel is touched

    private:
        friend class CityToken;
        std::shared_ptr<const State> state_;
        std::uint32_t serial_ = 0;
    };
    Ask Now() const {
        Ask ask;
        ask.state_ = state_;
        ask.serial_ = state_->serial;
        return ask;
    }

private:
    const std::shared_ptr<State> state_ = std::make_shared<State>();
    template <class Work, class Show>
    friend void CityCall(const CityToken&, Work, Show, bool);
    template <class Work, class Show>
    friend void CityRefresh(CityToken&, Work, Show);
};

// Also with the city a call waits behind the ones that wait, and behind the event being handled or what that left for the main thread: made at
// once it would overtake them.
inline bool CityCallsAtOnce() {
    return !CityWorkerExists() || CitySimThreadMode() != SimThreadMode::Normal ||
           (OwnsCityLock() && !ToolEventQueue().Handling() && !ToolEventQueue().AwaitsMain() && ToolEventQueue().Empty());
}

// A write that nothing is shown of: at once, else behind what waits. later: a paint asks, which may not reach the city even if this thread has it.
// Nothing of `call` is left with the caller, so what it holds is let go by the city's owner.
inline void CityCall(std::function<void()>&& call, bool later = false) {
    if (!later && CityCallsAtOnce()) {
        const PaintScope city(false);
        return call();
    }
    ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = std::exchange(call, nullptr), .stays = later});
}
// A paint is running that must not touch the city. Lockstep (tests) and the mod off: never, everything is made where it is asked.
inline bool PaintsWithoutCity() { return Painting() && CityHasSteps(); }
// ... nor has it: the view stays where it is, what was drawn last is drawn again.
inline bool PaintsFreely() { return PaintsWithoutCity() && !OwnsCityLock(); }
// What a paint, or a frame without the city, asks of it. A paint's call is its owner's, also where this thread has the city.
inline void AskCity(std::function<void()>&& call) { CityCall(std::move(call), PaintsWithoutCity()); }
// Gives up one count of a city object; also when the city is left and what waits is dropped.
template <class T>
void LetGoWithCity(T* object) {
    CityCall([held = std::shared_ptr<T>(object, [](T* o) { o->Release(); })] {});
}

// The answers that waited for the city since the perf log last took them: how many, and the longest wait (main thread).
struct CityCallWaits {
    std::uint32_t count = 0;
    double longestMs = 0;
};
inline CityCallWaits& CityCallsWaited() {
    static CityCallWaits waits;
    return waits;
}

template <class Work, class Show>
void CityCall(const CityToken& token, Work work, Show show, bool stays) {
    AssertMainSide("a panel's call to the city");
    if (CityCallsAtOnce()) {
        const auto value = [&] { const PaintScope city(false); const ShowScope copy(false); return work(); }();
        const ShowScope window(true);
        return show(value);
    }
    ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = [ask = token.Now(), at = PerfNowMs(),
                                                                work = std::move(work), show = std::move(show), stays]() mutable {
        auto value = [&] { const ShowScope city(false); return work(); }();
        ToolReplyQueue().Make([ask = std::move(ask), at, show = std::move(show), value = std::move(value)]() mutable {
            if (!ask.Lives()) return;
            CityCallWaits& waits = CityCallsWaited();
            ++waits.count;
            waits.longestMs = std::max(waits.longestMs, PerfNowMs() - at);
            const ShowScope window(true);
            show(std::as_const(value));
        }, stays);
    }, .stays = stays});
}

template <class Work, class Show>
void CityRefresh(CityToken& token, Work work, Show show) {
    if (CityCallsAtOnce()) {
        token.Cancel();
        return CityCall(token, std::move(work), std::move(show));
    }
    if (token.state_->asked) {
        token.state_->again = [work = std::move(work), show = std::move(show)](CityToken& t) { CityRefresh(t, work, show); };
        return;
    }
    token.state_->asked = true;
    CityCall(token, std::move(work), [&token, show = std::move(show)](const auto& value) mutable {
        const auto state = token.state_;   // the token lives: its serial has just said so
        const std::uint32_t serial = state->serial;
        const auto again = std::exchange(state->again, {});
        state->asked = false;
        show(value);   // it may cancel, ask again, or end the panel
        if (again && state->serial == serial && !state->asked) again(token);
    });
}

}  // namespace platform
