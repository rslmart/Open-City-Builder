// What a paint, or a frame without a turn, asks of the city (built-in mod "simthread", port): a call with its own data, kept until the
// city's next turn and made there, in order. Main thread only.
#pragma once

#include <deque>
#include <functional>
#include <utility>

#include "platform/CityLock.h"
#include "platform/Painting.h"

namespace native {

class CityInbox {
public:
    // later: a paint asks, the call waits for Run. Else it is made at once, after what waits.
    void Ask(bool later, std::function<void()> call) {
        if (later) {
            calls_.push_back(std::move(call));
            return;
        }
        First();
        const platform::PaintScope city(false);
        call();
    }
    // Before work on the city that is not asked for here: what waits comes first. (A call that Run makes comes before those behind it.)
    void First() { if (!running_) Run(); }
    // The start of the city's turn. Each call leaves the queue first: a dialog that one opens goes on with those behind it.
    void Run() {
        ++running_;
        while (!calls_.empty()) {
            const std::function<void()> call = std::move(calls_.front());
            calls_.pop_front();
            call();
        }
        --running_;
    }
    // The city view goes: what waits is not made. Its receivers, the pause it would end or begin and the view go with it.
    void Drop() { calls_.clear(); }
    std::size_t Waiting() const { return calls_.size(); }

private:
    std::deque<std::function<void()>> calls_;
    int running_ = 0;
};

inline CityInbox g_cityInbox;

// A paint is running that must not touch the city. Lockstep (tests) and the mod off: never, everything is made where it is asked.
inline bool PaintsWithoutCity() {
    return platform::Painting() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal && platform::CityWorkerExists();
}
// ... and has no turn: the view stays where it is, what was drawn last is drawn again.
inline bool PaintsWithoutTurn() { return PaintsWithoutCity() && !platform::OwnsCityLock(); }
inline void AskCity(std::function<void()> call) { g_cityInbox.Ask(PaintsWithoutCity(), std::move(call)); }
// The same for a frame's work beside its picture: at once if this thread has the city, else in its next turn.
inline void AskTurn(std::function<void()> call) { g_cityInbox.Ask(!platform::OwnsCityLock(), std::move(call)); }

}  // namespace native
