// NobodyWaits: a platform::Published list (platform/HandOver.h) whose look is held in the middle by another thread while this one makes a change, and
// whose change is held there, with the owner's mutex, while this one looks. False: one of the two came back only when the other was let go (after 5 s).
#pragma once
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

template <class Mutex, class List, class Look, class Change>
bool NobodyWaits(Mutex& mutex, List& list, Look look, Change change) {
    const auto beside = [](auto hold, auto work) {
        std::atomic<bool> held{false}, go{false}, late{false};
        std::thread other([&] {
            hold([&](const auto&) {
                held = true;
                for (int i = 0; i < 5000 && !go; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                late = !go;
            });
        });
        while (!held) std::this_thread::yield();
        work();
        go = true;
        other.join();
        return !late;
    };
    const bool changes = beside([&](auto here) { list.Look(here); }, change);
    return beside([&](auto here) { const std::lock_guard lock(mutex); list.Change(here); }, look) && changes;
}
