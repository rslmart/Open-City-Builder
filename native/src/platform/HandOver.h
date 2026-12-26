// What one thread has for another (built-in mod "simthread", port), without a lock: who brings something never waits for who takes it, nor the
// other way round, also where one of the two is put aside in the middle of it.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "platform/MainThread.h"

namespace platform {

// Any thread pushes, any takes: all there is, in the order it was pushed.
template <class T>
class HandOver {
public:
    HandOver() = default;
    ~HandOver() { Take(); }
    HandOver(const HandOver&) = delete;
    HandOver& operator=(const HandOver&) = delete;
    void Push(T value) {
        Node* const node = new Node{std::move(value), newest_.load(std::memory_order_relaxed)};
        while (!newest_.compare_exchange_weak(node->next, node)) {}   // again only if another came or took just then
    }
    std::vector<T> Take() {
        std::vector<T> all;
        if (!Empty()) Each([&](T& value) { all.push_back(std::move(value)); });
        return all;
    }
    template <class Fn>
    void Each(Fn&& fn, bool keep = false) {   // the same one by one; keep: no memory is taken or given back (a crash)
        Node* first = nullptr;
        for (Node* node = newest_.exchange(nullptr); node;) {
            Node* const older = std::exchange(node->next, first);
            first = std::exchange(node, older);
        }
        while (first) {
            Node* const node = std::exchange(first, first->next);
            fn(node->value);
            if (!keep) delete node;
        }
    }
    bool Empty() const { return !newest_.load(); }

private:
    struct Node {
        T value;
        Node* next;
    };
    std::atomic<Node*> newest_{nullptr};
};

// One thread puts, one takes: only the newest there is.
template <class T>
class Newest {
public:
    Newest() = default;
    ~Newest() { Take(); }
    Newest(const Newest&) = delete;
    Newest& operator=(const Newest&) = delete;
    void Put(std::unique_ptr<T>& next) { next.reset(newest_.exchange(next.release())); }   // what was not taken comes back in it
    std::unique_ptr<T> Take() { return std::unique_ptr<T>(newest_.load() ? newest_.exchange(nullptr) : nullptr); }   // null: nothing new

private:
    std::atomic<T*> newest_{nullptr};
};

// What many look something up in and hardly anybody changes, a change with a mutex of its own: a look takes no lock. While a change is made a look is
// refused: with the mutex, then. The change waits for the looks under way. A look is a few instructions, changes nothing and takes no lock.
class LookUps {
public:
    template <class Fn>
    bool Look(Fn&& look) {
        ++looks_;
        const bool free = changes_ == 0;
        if (free) look();
        --looks_;
        return free;
    }
    class Change {   // with the mutex
    public:
        explicit Change(LookUps& of) : of_(of) {
            ++of_.changes_;
            while (of_.looks_ != 0) std::this_thread::yield();
        }
        ~Change() { --of_.changes_; }
        Change(const Change&) = delete;
        Change& operator=(const Change&) = delete;

    private:
        LookUps& of_;
    };

private:
    std::atomic<int> looks_{0}, changes_{0};
};

// What the main thread and the simulation's both read and change. One at a time is at it, and the other does not wait: a change that comes
// meanwhile is made by the one that is at it, right behind; who only looks has what it saw last, with its own changes.
template <class State>
class TwoSided {
public:
    // False: the other side is at it, and nothing was done.
    template <class Fn>
    bool Try(Fn&& work) {
        if (busy_.exchange(true)) return false;
        MakeChanges();
        work(state_);
        Leave();
        return true;
    }
    // Made twice: on this side's copy at once, and then (made) on the state itself, by either thread, in the order they came.
    void Do(std::function<void(State&, bool made)> change) {
        change(Seen(), false);
        changes_.Push(std::move(change));
        Settle();
    }
    const State& See() {   // the newest that this side can have; it stays until this side's next call
        Try([](State&) {});
        return Seen();
    }
    const State& Last() { return Seen(); }   // as of this side's last call

private:
    State& Seen() { return seen_[platform::OnMainThread() ? 0 : 1]; }
    void MakeChanges() {
        for (const auto& change : changes_.Take()) change(state_, true);
    }
    void Leave() {
        Seen() = state_;
        busy_ = false;
        Settle();
    }
    void Settle() {   // who brought a change and found the other at it leaves it to that one, which looks here after it has let go
        while (!changes_.Empty() && !busy_.exchange(true)) {
            MakeChanges();
            Seen() = state_;
            busy_ = false;
        }
    }
    State state_{}, seen_[2]{};
    HandOver<std::function<void(State&, bool)>> changes_;
    std::atomic<bool> busy_{false};
};

}  // namespace platform
