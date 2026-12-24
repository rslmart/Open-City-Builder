// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Moves, the left button's press and release, the mouse that leaves the view (Exit), calls for the city that a window or a sound makes
// without a turn (Call: the speed, a pause), the view's commands that change the tool stack (its id: the tool is made where the command is
// carried out), and the keys, while all tools hear them so (ToolState::keys): all in the same order. A change of the stack in a turn hands
// on first what waits here. A dialog that a tool opens (Ask) is the main thread's, in a turn; its answer comes back through this queue,
// before the events behind it. A key that ends at a shortcut or the windows goes on to the main thread (AwaitMain), before those behind it.
// The order of input has one rule (port): an input waits while an earlier one is not finished. What is sent here keeps its place in the queue;
// what is not waits for the queue (Unfinished), but for the input of an open dialog, whose answer finishes what is earlier.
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

namespace platform {

enum class ToolEventKind : std::uint8_t { Move, DownL, UpL, Exit, Command, Call, KeyDown, KeyUp };

struct ToolEvent {
    ToolEventKind kind = ToolEventKind::Move;
    int x = 0, y = 0;         // of the view; a command's or a key's: where the mouse was
    std::uint32_t mods = 0;   // Shift 1, Control 2, Alt 4, the left, right and middle button 0x10, 0x20, 0x40; a key's as its message has them
    std::uint32_t press = 0;  // DownL: its number (ToolEvents::NextPress)
    std::uint32_t id = 0;     // Command: which; the key
    double at = 0;            // when it was sent
    std::function<void()> call = {};   // Call: made with the city, by whoever has it next
    bool late = false;        // UpL: made on a picture of a view that the city has left (cSC4View3DWin::PickTerrain)
    bool above = false;       // KeyUp: a window above the view has a command for it (platform::KeyCommands), asked at the send
    std::uint32_t item = 0;   // Command: 0, the view's command `id`; else the catalog item `id` of this type
    bool Mouse() const { return kind <= ToolEventKind::UpL; }
    bool Key() const { return kind >= ToolEventKind::KeyDown; }
    bool ModifierKey() const { return Key() && id - 0x10u < 3u; }   // Shift, Control, Alt: no shortcut is one alone
    bool Pressed() const { return Mouse() && (kind != ToolEventKind::Move || (mods & 0x10) != 0); }   // a part of a drag or a click
    bool MayChangeTools() const { return kind == ToolEventKind::Command || (kind == ToolEventKind::KeyDown && !ModifierKey()); }
    bool HoldsBack() const { return Pressed() || Key() || kind == ToolEventKind::Command; }   // ToolEvents::Unfinished
};

struct ToolState {
    std::uint32_t top = 0;        // the top tool's id, 0: none
    std::uint8_t depth = 0;       // of the stack
    bool hover = false;           // all that hear a move take it from the simulation thread (cSC4ViewInputControl::HoverOnSimThread)
    bool press = false;           // ... and the left button's press, the moves with it held and its release (PressOnSimThread)
    bool captures = false;        // one of them captures the mouse at a press
    bool selfScrolling = false;   // the top tool scrolls the view itself
    bool router = false;          // a tutorial filters the mouse
    bool keys = false;            // the tools hear the keys through the queue (KeysOnSimThread), and none hears characters
    bool tick = false;            // a tool's tick has something to do (app/ToolTicks.cpp): only a turn pumps it
    // platform/LeftAllowed.h's name of the first tool on the stack that lacks hover, press or keys; null: none, or it has none.
    const char *noHover = nullptr, *noPress = nullptr, *noKeys = nullptr;
    bool operator==(const ToolState&) const = default;
};

// The GZ modifier word (Shift 1, Control 2, Alt 4) of the queued mouse or key event that this thread hands on; -1: none.
inline thread_local int tEventMods = -1;
struct EventMods {
    const int before;
    explicit EventMods(int mods) : before(std::exchange(tEventMods, mods)) {}
    ~EventMods() { tEventMods = before; }
};
// The modifier keys (SDL's mask) for a live key query (app/NativeGamePause.cpp InputMods), `latest` being those of now: while an event is handed
// on they are the event's own, which a later one may have replaced by now.
inline std::uint16_t HandledKeys(std::uint16_t latest) {
    if (tEventMods < 0) return latest;
    return static_cast<std::uint16_t>((latest & ~0x3c3) | (tEventMods & 1 ? 0x3 : 0) | (tEventMods & 2 ? 0xc0 : 0) | (tEventMods & 4 ? 0x300 : 0));
}

class ToolEvents {
public:
    struct Waits { double longestMs = 0; std::uint32_t count = 0; };

    // The main thread, which does not have the city. `seen`, a mouse event's: false, it is not sent. Asked under the queue's lock, so that
    // the city's view cannot change between the answer and the event's place in the queue (WhileNoMouseWaits).
    bool Push(ToolEvent event, const std::function<bool()>& seen = {}) {
        event.at = PerfNowMs();
        if (event.MayChangeTools()) changing_.fetch_add(1, std::memory_order_relaxed);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (seen && !seen()) return false;
            if (event.HoldsBack()) open_.fetch_add(1, std::memory_order_relaxed);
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
        const std::lock_guard<std::mutex> lock(mutex_);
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
                const std::lock_guard<std::mutex> lock(mutex_);
                CityLockData().toolEvents.store(false, std::memory_order_relaxed);
                turn_.store(false, std::memory_order_relaxed);
                if (waiting_.empty() || CityLockData().asking || AwaitsMain()) return;
                event = waiting_.front();
            }
            const bool taken = takes(std::as_const(event));
            {
                const std::lock_guard<std::mutex> lock(mutex_);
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
            const EventMods held(event.Mouse() || event.Key() ? static_cast<int>(event.mods & 7) : -1);
            const std::uint32_t view = drops_;
            handle(std::as_const(event));
            if (event.HoldsBack()) Finished(view);
            if (event.MayChangeTools()) ++changed_;
        }
    }
    // A dialog. The simulation thread asks; the main thread makes `show` in its next turn, all of it: the windows, the loop, what they say. What
    // `show` returns is called by the next Drain, ahead of the events. The simulation stands from the question to the answer.
    using Answer = std::function<void()>;
    void (*hold)(const std::function<void()>&) = nullptr;   // makes a call in the main thread's next turn (app/InTurn.h)
    void Ask(std::function<Answer()> show) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            open_.fetch_add(1, std::memory_order_relaxed);
            asked_.push_back(std::move(show));
        }
        CityLockData().asking = true;
        hold([this] { ShowAsked(); });
    }
    void ShowAsked() {   // main thread, in a turn
        AssertMainSide("a tool's dialog");
        if (std::exchange(showing_, true)) return;   // a dialog's loop: the next one comes after it
        const std::uint32_t view = drops_;
        while (view == drops_) {
            std::function<Answer()> show;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (asked_.empty()) break;
                show = std::move(asked_.front());
                asked_.pop_front();
            }
            Answer answer = show();
            const std::lock_guard<std::mutex> lock(mutex_);
            if (view == drops_)   // else the city view went under the dialog
                answers_.push_back([this, view, answer = std::move(answer)] {
                    if (answer) answer();
                    Finished(view);
                });
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        showing_ = false;
        CityLockData().asking = false;
        citylock::Wake(CityLockData());
    }
    // A reply (ToolReplies) hands a call back to the city's owner. Also what it holds is let go there: the call is made in its place in the
    // queue, for a moved std::function may copy what it holds, and the copy would be let go here.
    template <class Call>
    void Return(Call call) {
        if (!CityWorkerExists() || OwnsCityLock()) return call();
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            answers_.emplace_back(std::move(call));
            CityLockData().toolEvents.store(true, std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
    }
    // The rest of the event now handled is the main thread's (a key's shortcut or parent windows): those behind it wait until it says so.
    void AwaitMain() { awaitsMain_.store(true, std::memory_order_relaxed); }   // the city's owner, in Drain's handle
    bool AwaitsMain() const { return awaitsMain_.load(std::memory_order_relaxed); }
    void MainDone() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            awaitsMain_.store(false, std::memory_order_relaxed);
            CityLockData().toolEvents.store(!waiting_.empty() || !answers_.empty(), std::memory_order_relaxed);
        }
        citylock::Wake(CityLockData());
    }
    // Who did not take the event that waits for the main thread (platform/LeftAllowed.h's names). Set by `takes`.
    void Refused(const char* name) { refusedBy_.store(name, std::memory_order_relaxed); }
    const char* RefusedBy() const { return refusedBy_.load(std::memory_order_relaxed); }
    // The main thread: is something here not finished? A button, a key, a command, a drag's move or a tool's question, from the send until it is
    // handled (and, gone on to the main thread, until MainDone); any event once it is refused. A plain move holds nothing back.
    bool Unfinished() const { return open_.load(std::memory_order_acquire) != 0 || AwaitsMain() || WaitsForTurn(); }
    bool Empty() {   // tests and a test script's input verbs
        const std::lock_guard<std::mutex> lock(mutex_);
        return waiting_.empty() && !AwaitsMain();
    }
    bool Handling() const { return handling_ != 0; }   // the city's owner: inside Drain
    // The mouse's capture. The window manager has it, on the main thread, which takes it at a press if the tools will and gives it back at the
    // release: the moves between must not go to the window under the mouse meanwhile. The tool's own calls are noted here (the city's owner).
    void SetCaptured(bool on) { captured_ = on; }
    bool Captured() const { return captured_; }
    std::uint32_t NextPress() { return ++press_; }   // main thread only
    std::uint32_t LastPress() const { return press_; }
    std::atomic<std::uint16_t> keys{0};   // SDL's modifier keys as the main thread last handled an event without a turn, for the simulation thread
    bool WaitsForTurn() const { return turn_.load(std::memory_order_relaxed); }   // the simulation thread did not take one
    bool HurriesTurn() {   // ... and a click waits for it, no move only
        if (!WaitsForTurn()) return false;
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::any_of(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.kind != ToolEventKind::Move; });
    }
    void Drop() {   // the city view goes (with the city)
        std::deque<std::function<Answer()>> asked;   // they hold tools: gone after the lock
        std::deque<Answer> answers;
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
        asked.swap(asked_);
        answers.swap(answers_);
        ++drops_;
        CityLockData().asking = false;
        turn_.store(false, std::memory_order_relaxed);
        awaitsMain_.store(false, std::memory_order_relaxed);
        open_.store(0, std::memory_order_relaxed);
        CityLockData().toolEvents.store(false, std::memory_order_relaxed);
        changing_.store(0, std::memory_order_relaxed);
        changed_ = 0;
        Publish({});
    }
    Waits TakeWaits() {   // since the last call
        const std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(waits_, {});
    }

    // One word, so what is read is of one moment. Published by the city's owner before it lets the city go.
    void Publish(const ToolState& s) {
        state_.store(std::uint64_t{s.top} | std::uint64_t{s.depth} << 32 | std::uint64_t{s.hover} << 40 | std::uint64_t{s.selfScrolling} << 41 |
                         std::uint64_t{s.router} << 42 | std::uint64_t{s.press} << 43 | std::uint64_t{s.captures} << 44 |
                         std::uint64_t{s.keys} << 45 | std::uint64_t{s.tick} << 46, std::memory_order_relaxed);
        noHover_.store(s.noHover, std::memory_order_relaxed);   // names only: of another moment than the word, they are a tool's still
        noPress_.store(s.noPress, std::memory_order_relaxed);
        noKeys_.store(s.noKeys, std::memory_order_relaxed);
        if (const std::uint32_t changed = std::exchange(changed_, 0)) changing_.fetch_sub(changed, std::memory_order_release);
    }
    // The main thread: the published state may be of a stack that a command or a key still on its way changes.
    bool Changing() const { return changing_.load(std::memory_order_acquire) != 0; }
    ToolState State() const {
        const std::uint64_t word = state_.load(std::memory_order_relaxed);
        const auto bit = [word](int at) { return (word >> at & 1) != 0; };
        return {.top = static_cast<std::uint32_t>(word), .depth = static_cast<std::uint8_t>(word >> 32), .hover = bit(40), .press = bit(43), .captures = bit(44),
                .selfScrolling = bit(41), .router = bit(42), .keys = bit(45), .tick = bit(46), .noHover = noHover_.load(std::memory_order_relaxed),
                .noPress = noPress_.load(std::memory_order_relaxed), .noKeys = noKeys_.load(std::memory_order_relaxed)};
    }

private:
    void Finished(std::uint32_t view) {   // one of open_, unless its city view went meanwhile (Drop counts none)
        if (view == drops_) open_.fetch_sub(1, std::memory_order_release);   // after what it set (AwaitMain, asking)
    }
    Answer NextAnswer() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (answers_.empty()) return {};
        Answer answer = std::move(answers_.front());
        answers_.pop_front();
        return answer;
    }

    std::mutex mutex_;   // the queue and its waits; the last of the lock order
    std::deque<ToolEvent> waiting_;
    std::deque<std::function<Answer()>> asked_;
    std::deque<Answer> answers_;
    bool showing_ = false;      // main thread only
    std::uint32_t drops_ = 0;   // with the city lock
    Waits waits_;
    std::atomic<bool> turn_{false};   // changed under mutex_
    std::atomic<bool> awaitsMain_{false};
    std::atomic<std::uint32_t> open_{0};   // events that hold others back and dialogs, until handled
    std::atomic<const char*> refusedBy_{"tools"}, noHover_{nullptr}, noPress_{nullptr}, noKeys_{nullptr};
    std::atomic<std::uint64_t> state_{0};
    int handling_ = 0;         // with the city lock
    bool captured_ = false;    // the same
    std::uint32_t changed_ = 0;   // the same: those handled since the last Publish
    std::atomic<std::uint32_t> changing_{0};   // ... and all that the published state may not show
    std::uint32_t press_ = 0;  // main thread only
};

inline ToolEvents& ToolEventQueue() {
    static ToolEvents events;
    return events;
}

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
    decltype(show()) result{};
    AskInTurn(std::move(show), [&result, here = !OnSimThread()](auto got) { if (here) result = got; });
    return result;
}

// What a tool on the simulation thread wants of the windows. The main thread makes these calls in its next frame, in order, without the city
// and without a turn for them; a turn makes them before anything else, so what it does itself comes after them.
class ToolReplies {
public:
    template <class Call>
    void Make(Call&& call) {   // at once where this is not the simulation thread
        if (!OnSimThread()) return call();
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.push_back(std::forward<Call>(call));
    }
    void Run() {   // main thread
        std::deque<std::function<void()>> calls;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            calls.swap(waiting_);
        }
        for (const auto& call : calls) call();
    }
    void Drop() {   // the city view goes
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.clear();
    }

private:
    std::mutex mutex_;   // as the events'
    std::deque<std::function<void()>> waiting_;
};

inline ToolReplies& ToolReplyQueue() {
    static ToolReplies replies;
    return replies;
}

}  // namespace platform
