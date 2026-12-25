// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Moves, the left button's press and release, the mouse that leaves the view (Exit), calls for the city that a window or a sound makes
// without a turn (Call: the speed, a pause), the view's commands that change the tool stack (its id: the tool is made where the command is
// carried out), and the keys and the characters, while all tools hear them so (ToolState::keys): all in the same order. A change of the stack in a turn hands
// on first what waits here. A dialog that a tool opens (Ask) is the main thread's, with the city taken for it (app/ToolDialog.h); its answer comes
// back through this queue, before the events behind it. A key that ends at a shortcut or the windows goes on to the main thread (AwaitMain), before
// those behind it.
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
#include <mutex>
#include <utility>

#include "platform/CityLock.h"
#include "platform/InputKeys.h"
#include "platform/Painting.h"

namespace platform {

enum class ToolEventKind : std::uint8_t { Move, DownL, UpL, Exit, Command, Call, KeyDown, KeyUp, Char };

struct ToolEvent {
    ToolEventKind kind = ToolEventKind::Move;
    int x = 0, y = 0;         // of the view; a command's or a key's: where the mouse was
    std::uint32_t mods = 0;   // Shift 1, Control 2, Alt 4, the left, right and middle button 0x10, 0x20, 0x40; a key's as its message has them
    std::uint32_t press = 0;  // DownL: its number (ToolEvents::NextPress)
    std::uint32_t id = 0;     // Command: which; the key; the character
    double at = 0;            // when it was sent
    std::function<void()> call = {};   // Call: made with the city, by whoever has it next
    bool late = false;        // UpL: made on a picture of a view that the city has left (cSC4View3DWin::PickTerrain)
    bool above = false;       // KeyUp: a window above the view has a command for it (platform::KeyCommands), asked at the send
    std::uint32_t item = 0;   // Command: 0, the view's command `id`; else the catalog item `id` of this type
    InputKeys keys = {};      // set by Push
    bool resting = false;     // Move: the view moved under a mouse that rests (kMsgCameraTargetDone). It never waits here for a turn
    bool looks = false;       // the mouse's: `look` is where the view looked in the picture the player saw (cSC43DRender::SeenAt)
    float look[3] = {};
    bool Mouse() const { return kind <= ToolEventKind::UpL; }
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
    // platform/LeftAllowed.h's name of the first tool on the stack that lacks hover, press or keys; null: none, or it has none.
    const char *noHover = nullptr, *noPress = nullptr, *noKeys = nullptr;
    bool operator==(const ToolState&) const = default;
};

class ToolEvents {
public:
    struct Waits { double longestMs = 0; std::uint32_t count = 0; };

    // The main thread, which does not have the city (a Call also from a paint of its turn). `seen`, a mouse event's: false, it is not sent. Asked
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
        struct Scope {
            int& depth;
            ~Scope() { --depth; }
        } const scope{++handling_};
        for (;;) {
            ToolEvent event;
            if (const Answer answer = NextAnswer()) {
                answer();
                continue;
            }
            {
                const std::lock_guard lock(mutex_);
                CityLockData().toolEvents.store(false, std::memory_order_relaxed);
                turn_.store(false, std::memory_order_relaxed);
                if (waiting_.empty() || CityLockData().asking || AwaitsMain()) return;
                event = waiting_.front();
            }
            const bool taken = takes(std::as_const(event));
            {
                const std::lock_guard lock(mutex_);
                if (!taken) {
                    turn_.store(true, std::memory_order_relaxed);
                    CityLockData().toolEvents.store(false, std::memory_order_relaxed);   // one may have come meanwhile
                    return;
                }
                waiting_.pop_front();
                CityLockData().toolEvents.store(!waiting_.empty(), std::memory_order_relaxed);
                waits_.longestMs = std::max(waits_.longestMs, PerfNowMs() - event.at);
                ++waits_.count;
            }
            AssertCityOwner("the tools' events");
            const std::uint32_t view = drops_;
            const InputScope keys(&event.keys);
            handle(std::as_const(event));
            if (view == drops_) handled_ += event.Weight();   // else the city view went with it, and Drop counts none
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
        }
        CityLockData().asking = true;
    }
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
    // The rest of the event now handled is the main thread's, with the city (a key's shortcut or parent windows): its next Drain makes `step`, and
    // those behind it wait for that. The city's owner, in Drain's handle.
    void AwaitMain(Answer step) {
        const std::lock_guard lock(mutex_);
        open_.fetch_add(1, std::memory_order_relaxed);
        mainStep_ = Rest(std::move(step), KeysToSend());
        awaitsMain_.store(true, std::memory_order_relaxed);
    }
    bool AwaitsMain() const { return awaitsMain_.load(std::memory_order_relaxed); }
    // Who did not take the event that waits for the main thread (platform/LeftAllowed.h's names). Set by `takes`.
    void Refused(const char* name) { refusedBy_.store(name, std::memory_order_relaxed); }
    const char* RefusedBy() const { return refusedBy_.load(std::memory_order_relaxed); }
    // The main thread: is something here not finished that the next input, a mouse move or another, waits for (ToolEvent::Weight)? From the send
    // until it is handled, with what it left for the main thread (Ask, AwaitMain), and State() shows what it did; any event once it is refused.
    bool Unfinished(bool move = false) const {
        return (open_.load(std::memory_order_acquire) & (move ? ToolEvent::kDragMove - 1 : ~0u)) != 0 || WaitsForTurn();
    }
    double FinishedAt() const { return finishedAt_.load(std::memory_order_relaxed); }   // SC4_PERFLOG: when something here last became finished
    bool Empty() {   // tests and a test script's input verbs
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
    // The main thread: ... and a click waits for it, no move only; or what an event left for this thread does (AwaitMain).
    bool HurriesTurn() {
        if (AwaitsMain()) return true;
        if (!WaitsForTurn()) return false;
        const std::lock_guard lock(mutex_);
        return std::any_of(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.kind != ToolEventKind::Move; });
    }
    void (*dropInput)() = nullptr;   // the input that has not come here yet (app/NativeInput.h)
    void Drop() {   // the city view goes (with the city)
        std::deque<std::function<Answer()>> asked;   // they hold tools: gone after the lock
        std::deque<Answer> answers;
        Answer step;
        if (dropInput) dropInput();
        const std::lock_guard lock(mutex_);
        waiting_.clear();
        asked.swap(asked_);
        answers.swap(answers_);
        ++drops_;
        CityLockData().asking = false;
        turn_.store(false, std::memory_order_relaxed);
        step = std::exchange(mainStep_, {});
        awaitsMain_.store(false, std::memory_order_relaxed);
        open_.store(0, std::memory_order_relaxed);
        CityLockData().toolEvents.store(false, std::memory_order_relaxed);
        handled_ = 0;
        Publish({});
    }
    Waits TakeWaits() {   // since the last call
        const std::lock_guard lock(mutex_);
        return std::exchange(waits_, {});
    }

    // One word, so what is read is of one moment. Published by the city's owner before it lets the city go.
    void Publish(const ToolState& s) {
        state_.store(std::uint64_t{s.top} | std::uint64_t{s.depth} << 32 | std::uint64_t{s.hover} << 40 | std::uint64_t{s.selfScrolling} << 41 |
                         std::uint64_t{s.press} << 42 | std::uint64_t{s.captures} << 43 | std::uint64_t{s.keys} << 44 |
                         std::uint64_t{s.chars} << 45, std::memory_order_relaxed);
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
                .selfScrolling = bit(41), .keys = bit(44), .chars = bit(45), .noHover = noHover_.load(std::memory_order_relaxed),
                .noPress = noPress_.load(std::memory_order_relaxed), .noKeys = noKeys_.load(std::memory_order_relaxed)};
    }

private:
    Answer NextAnswer() {
        const std::lock_guard lock(mutex_);
        if (!answers_.empty()) {
            Answer answer = std::move(answers_.front());
            answers_.pop_front();
            return answer;
        }
        if (!AwaitsMain() || !OnMainThread()) return {};
        awaitsMain_.store(false, std::memory_order_relaxed);
        return std::exchange(mainStep_, {});
    }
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
    std::atomic<bool> awaitsMain_{false};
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

// A call for the city: at once where this thread has it (the mod off: always). Else, and with `later` (a paint), it goes with the events: the city's
// owner makes it in its place among them, and it goes with them when the city view does (Drop). It holds by value what it works on.
inline void CityCall(std::function<void()> call, bool later = false) {
    if (!later && OwnsCityLock()) {
        const PaintScope city(false);
        return call();
    }
    ToolEventQueue().Push({.kind = ToolEventKind::Call, .call = std::move(call)});
}

inline bool BesideSimThread() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal; }   // not in lockstep, nor in a tutorial city
inline bool OnSimThread() { return CityWorkerExists() && CitySimThreadMode() == SimThreadMode::Normal && !OnMainThread(); }

// A tool's dialog: `after` gets what `show` returns. Both at once where this is not the simulation thread. There the
// caller returns before either, and both hold by value what they work on. The tool itself stays: a change of the tools waits for the answer, and
// when the city view goes neither is called.
template <class Show, class After>
void AskInTurn(Show show, After after) {
    if (!OnSimThread()) return after(show());
    ToolEventQueue().Ask([show = std::move(show), after = std::move(after)]() mutable -> ToolEvents::Answer {
        return [after = std::move(after), result = show()]() mutable { after(result); };
    });
}
template <class Show>
auto AskInTurn(Show show) {   // the simulation thread has no use for what it returns
    using Result = decltype(show());
    if (!OnSimThread()) return show();
    AskInTurn(std::move(show), [](const Result&) {});
    return Result{};
}

// What a tool on the simulation thread wants of the windows. The main thread makes these calls in its next frame, in order, without the city
// and without a turn for them; a turn makes them before anything else, so what it does itself comes after them.
class ToolReplies {
public:
    template <class Call>
    void Make(Call&& call) {   // at once where this is not the simulation thread
        if (!OnSimThread()) return call();
        const std::lock_guard lock(mutex_);
        waiting_.push_back(std::forward<Call>(call));
    }
    void Run() {   // main thread
        std::deque<std::function<void()>> calls;
        {
            const std::lock_guard lock(mutex_);
            calls.swap(waiting_);
        }
        for (const auto& call : calls) call();
    }
    void Drop() {   // the city view goes
        const std::lock_guard lock(mutex_);
        waiting_.clear();
    }

private:
    friend struct CountedLocksTest;
    CountedMutex<std::mutex, CountedLockId::Replies> mutex_;   // as the events'
    std::deque<std::function<void()>> waiting_;
};

inline ToolReplies& ToolReplyQueue() {
    static ToolReplies replies;
    return replies;
}

}  // namespace platform
