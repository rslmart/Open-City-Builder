// Built-in mod "simthread" (OCB-P5 slice X1): the frame line's counted waits (platform/PerfLog.h counts them) and the two stall tests' stops.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <utility>

#include "platform/PerfLog.h"

namespace platform {

// The frame line's fields: " mainwait=N/MS simwait=N/MS waitnamed=excl.main:N/MS,... contend=msg.main:N/MS,msg.sim:N/MS": the city by side,
// the accepted waits and the small locks by side ("-": none). MS to a tenth of a microsecond, rounded up: never less than it was. A wait still
// open when a line is written is counted in that line, with its time so far, and again in the line in which it ends: two lines, one wait.
inline std::string TakeLockWaitFields() {
    const auto text = [](const LockWait& wait) {
        char chars[64];
        std::snprintf(chars, sizeof chars, "%llu/%.4f", static_cast<unsigned long long>(wait.count), std::ceil(wait.longestMs * 1e4) / 1e4);
        return std::string(chars);
    };
    std::string out = " mainwait=" + text(TakeLockWait(CountedLockId::City, true)) + " simwait=" + text(TakeLockWait(CountedLockId::City, false));
    const auto list = [&](const char* label, CountedLockId from, CountedLockId to) {
        std::string all;
        for (int id = static_cast<int>(from); id < static_cast<int>(to); ++id)
            for (const bool mainSide : {true, false})
                if (const LockWait wait = TakeLockWait(static_cast<CountedLockId>(id), mainSide); wait.count)
                    all += (all.empty() ? "" : ",") + std::string(kCountedLockNames[id]) + (mainSide ? ".main:" : ".sim:") + text(wait);
        out += label + (all.empty() ? "-" : all);
    };
    list(" waitnamed=", CountedLockId::Exclusive, CountedLockId::Messages);
    list(" contend=", CountedLockId::Messages, CountedLockId::Count);
    return out;
}

// The stall tests' stops. An armed one runs its body once, on the thread that gets there. Sim: in the next step, with the city. Draw: in the
// next picture that takes a step's, before the drawing confirms that it has it. Armed by the tests and by the thread-check build's script
// verb `stall`; not while one is armed or runs.
enum class StallAt { Sim, Draw };
#if defined(OCB_THREADCHECK)
struct Stall {
    std::function<void()> body;
    std::atomic<bool> armed{false};
};
inline Stall& StallOf(StallAt at) {
    static Stall stalls[2];
    return stalls[static_cast<int>(at)];
}
inline void StallArm(StallAt at, std::function<void()> body) {
    StallOf(at).body = std::move(body);
    StallOf(at).armed.store(true, std::memory_order_release);
}
inline void StallDisarm(StallAt at) { StallOf(at).armed.store(false, std::memory_order_relaxed); }   // it did not get there, and must not any more
inline void StallPoint(StallAt at) {
    if (!StallOf(at).armed.exchange(false, std::memory_order_acquire)) return;
    const char* const name = at == StallAt::Sim ? "sim" : "draw";
    PerfNote("stall %s begins", name);
    StallOf(at).body();
    PerfNote("stall %s ends", name);
}

// The verb `stall`'s frames. Until it arms the stall: the game as it is, and no frame after that is one of these. From then on: the frames in
// which it stood, and those from a click on, the click's own among them.
struct StallFrames {
    int frames[2] = {};
    double longest[2] = {};
    bool armed = false;
    void Add(bool stood, bool clicked, double ms) {
        if (armed && !stood && !clicked) return;   // the stall has not begun
        ++frames[armed];
        longest[armed] = std::max(longest[armed], ms);
    }
};
// Why the verb is not run; null: it is. panelShown: the click's panel is shown already.
inline const char* StallRefusal(const std::string& where, int ms, bool click, bool panelShown) {
    if ((where != "sim" && where != "draw") || ms <= 0 || (click && panelShown)) return "stall sim|draw MS [X Y PANEL], PANEL not shown yet";
    if (click && where == "draw") return "stall draw takes no click (the drawing stands, so nothing is clicked while it does): use stall sim";
    return nullptr;
}
#else
inline void StallPoint(StallAt) {}
#endif

}  // namespace platform
