// What the main thread sends to the city view's tools (built-in mod "simthread", port), and what it may know of them without the city. The
// simulation thread hands the events on between two ticks, also while the simulation is paused; a turn does it first, so that nothing the
// turn handles overtakes them. Each event is handed on, none merged: the city situations' tool tells two moves from one (the first leaves
// an indicator, the second takes the next).
// Moves, the left button's press and release, the mouse that leaves the view (Exit), calls for the city that a window or a sound makes
// without a turn (Call: the speed, a pause), the view's commands that change the tool stack (its id: the tool is made where the command is
// carried out), and the keys, while all tools hear them so (ToolState::keys): all in the same order. A change of the stack in a turn hands
// on first what waits here. A dialog that a tool opens (Ask) is the main thread's, in a turn; its answer comes back through this queue,
// before the events behind it.
// The tools' answers for the windows (texts at the pointer, the cost, the cursor, the capture) go the other way through ToolReplies.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

#include "platform/CityLock.h"
#include "platform/Painting.h"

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
    bool stays = false;       // Call: a save leaves it waiting, being a paint's (CityCall's `later`) or a read that keeps its place behind the clicks
    std::uint32_t item = 0;   // Command: 0, the view's command `id`; else the catalog item `id` of this type
    bool resting = false;     // Move: the view moved under a mouse that rests (kMsgCameraTargetDone). It never waits here for a turn
    bool Mouse() const { return kind <= ToolEventKind::UpL; }
    bool Key() const { return kind >= ToolEventKind::KeyDown; }
    bool ModifierKey() const { return Key() && id - 0x10u < 3u; }   // Shift, Control, Alt: no shortcut is one alone
    bool Pressed() const { return Mouse() && (kind != ToolEventKind::Move || (mods & 0x10) != 0); }   // a part of a drag or a click
    bool MayChangeTools() const { return kind == ToolEventKind::Command || (kind == ToolEventKind::KeyDown && !ModifierKey()); }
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

    // The main thread, which does not have the city (a Call also with it: CityCall). `seen`, a mouse event's: false, it is not sent. Asked
    // under the queue's lock, so that the city's view cannot change between the answer and the event's place in the queue (WhileNoMouseWaits).
    bool Push(ToolEvent event, const std::function<bool()>& seen = {}) {
        event.at = PerfNowMs();
        if (event.MayChangeTools()) changing_.fetch_add(1, std::memory_order_relaxed);
        {
            const std::lock_guard lock(mutex_);
            if (seen && !seen()) return false;
            if (event.resting && waiting_.size() > 1 && waiting_.back().resting) waiting_.pop_back();   // the last says it all (the first may be in Drain's hands)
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
                } else {
                    CityLockData().toolEvents.store(false, std::memory_order_relaxed);
                    turn_.store(false, std::memory_order_relaxed);
                    if (waiting_.empty() || CityLockData().asking) return;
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
            const EventMods held(event.Mouse() || event.Key() ? static_cast<int>(event.mods & 7) : -1);
            const PaintScope city(false);   // a paint may have opened the dialog whose loop this is
            handle(std::as_const(event));
            if (event.MayChangeTools()) ++changed_;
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
            const EventMods held(-1);
            const PaintScope city(false);
            event.call();
        }
    }
    // A dialog. The simulation thread asks; the main thread makes `show` in its next turn, all of it: the windows, the loop, what they say. What
    // `show` returns is called by the next Drain, ahead of the events. The simulation stands from the question to the answer.
    using Answer = std::function<void()>;
    void (*hold)(const std::function<void()>&) = nullptr;   // makes a call in the main thread's next turn (app/InTurn.h)
    void Ask(std::function<Answer()> show) {
        {
            const std::lock_guard lock(mutex_);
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
        CityLockData().asking = false;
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
    std::atomic<std::uint16_t> keys{0};   // SDL's modifier keys as the main thread last handled an event without a turn, for the simulation thread
    bool WaitsForTurn() const { return turn_.load(std::memory_order_relaxed); }   // the simulation thread did not take one
    bool HurriesTurn() {   // ... and a click waits for it, no move only
        if (!WaitsForTurn()) return false;
        const std::lock_guard lock(mutex_);
        return std::any_of(waiting_.begin(), waiting_.end(), [](const ToolEvent& e) { return e.kind != ToolEventKind::Move; });
    }
    void Drop() {   // the city view goes (with the city)
        std::deque<ToolEvent> waiting;   // they hold tools and counted things, whose end may come to this queue: gone after the lock
        std::deque<std::function<Answer()>> asked;
        std::deque<Answer> answers;
        const std::lock_guard lock(mutex_);
        waiting.swap(waiting_);
        asked.swap(asked_);
        answers.swap(answers_);
        ++drops_;
        CityLockData().asking = false;
        turn_.store(false, std::memory_order_relaxed);
        CityLockData().toolEvents.store(false, std::memory_order_relaxed);
        changing_.store(0, std::memory_order_relaxed);
        changed_ = 0;
        Publish({});
    }
    Waits TakeWaits() {   // since the last call
        const std::lock_guard lock(mutex_);
        return std::exchange(waits_, {});
    }

    // One word, so what is read is of one moment. Published by the city's owner before it lets the city go.
    void Publish(const ToolState& s) {
        state_.store(std::uint64_t{s.top} | std::uint64_t{s.depth} << 32 | std::uint64_t{s.hover} << 40 | std::uint64_t{s.selfScrolling} << 41 |
                         std::uint64_t{s.router} << 42 | std::uint64_t{s.press} << 43 | std::uint64_t{s.captures} << 44 |
                         std::uint64_t{s.keys} << 45, std::memory_order_relaxed);
        if (const std::uint32_t changed = std::exchange(changed_, 0)) changing_.fetch_sub(changed, std::memory_order_release);
    }
    // The main thread: the published state may be of a stack that a command or a key still on its way changes.
    bool Changing() const { return changing_.load(std::memory_order_acquire) != 0; }
    ToolState State() const {
        const std::uint64_t word = state_.load(std::memory_order_relaxed);
        const auto bit = [word](int at) { return (word >> at & 1) != 0; };
        return {.top = static_cast<std::uint32_t>(word), .depth = static_cast<std::uint8_t>(word >> 32), .hover = bit(40), .press = bit(43), .captures = bit(44),
                .selfScrolling = bit(41), .router = bit(42), .keys = bit(45)};
    }

private:
    struct Handled {   // Handling()
        int& depth;
        explicit Handled(int& d) : depth(d) { ++depth; }
        ~Handled() { --depth; }
    };

    CountedMutex<std::mutex, CountedLockId::Tools> mutex_;   // the queue and its waits; the last of the lock order
    std::deque<ToolEvent> waiting_;
    std::deque<std::function<Answer()>> asked_;
    std::deque<Answer> answers_;
    bool showing_ = false;      // main thread only
    std::uint32_t drops_ = 0;   // with the city lock
    Waits waits_;
    std::atomic<bool> turn_{false};   // changed under mutex_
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

// What waits is made now by this thread, which has the city: before a change of the tools.
inline void FinishToolEvents() {
    const CityLockState& city = CityLockData();
    if (city.mode != SimThreadMode::Normal || !CityWorkerExists() || !OwnsCityLock() || ToolEventQueue().Handling()) return;
    if (city.asking) ToolEventQueue().ShowAsked();   // a dialog one of them opened comes first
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
        const std::lock_guard<std::mutex> lock(mutex_);
        waiting_.push_back({std::forward<Call>(call), stays});
    }
    void Run(bool aheadOfSave = false) {   // main thread
        std::deque<Reply> calls;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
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
        const std::lock_guard<std::mutex> lock(mutex_);
        calls.swap(waiting_);
    }

private:
    struct Reply {
        std::function<void()> call;
        bool stays;
    };
    std::mutex mutex_;   // as the events'
    std::deque<Reply> waiting_;
};

inline ToolReplies& ToolReplyQueue() {
    static ToolReplies replies;
    return replies;
}

// Before a save is written, also one that an event being handled has asked for: the calls for the city that wait are made now, by this
// thread, which has it. Clicks and keys stay, and count as made after the save, with the reads that wait for them (`stays`) and the answers
// of those. What a call does to the city is in the file; a dialog or a window that it opens comes in the next turn (AskInTurn, native::InTurn).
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

// Also with the city a call waits behind the ones that wait, and behind the event being handled: made at once it would overtake them.
inline bool CityCallsAtOnce() {
    return !CityWorkerExists() || CitySimThreadMode() != SimThreadMode::Normal ||
           (OwnsCityLock() && !ToolEventQueue().Handling() && ToolEventQueue().Empty());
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
