// What one thread has for another (built-in mod "simthread", port), without a lock: who brings something never waits for who takes it, nor the
// other way round, also where one of the two is put aside in the middle of it.
#pragma once
#include <atomic>
#include <functional>
#include <memory>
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

// What many look something up in and few change: what is there now never changes, a change brings a new one. Nobody waits: a look goes on in the one it
// began with. Only who changes it takes a mutex, the owner's. The old one goes when no look is under way, at this change or a later one, so what it
// names has to live that long (it holds the references). A look may be long, throw, and change the list it looks in.
// Known limit: old copies are given back at the next change (or at the end), and not while looks never pause.
template <class T>
class Published {
public:
    Published() = default;
    ~Published() { delete now_.load(); }
    Published(const Published&) = delete;
    Published& operator=(const Published&) = delete;
    template <class Fn>
    auto Look(Fn&& look) const {
        struct Count {
            std::atomic<int>& looks;
            explicit Count(std::atomic<int>& of) : looks(of) { ++looks; }
            ~Count() { --looks; }
        } const count(looks_);   // before the pointer is read
        return look(*now_.load());
    }
    const T& Now() const { return *now_.load(); }   // with the mutex, until the next change
    void Put(T next) {                              // with the mutex
        old_.emplace_back(now_.exchange(new T(std::move(next))));
        if (looks_ == 0) std::exchange(old_, {}).clear();   // who looks from here on has the new one. Out of the list first: what goes may change it again
    }
    template <class Fn>
    void Change(Fn&& change) {   // with the mutex; change(copy) calls nothing that could change it too
        T next = Now();
        change(next);
        Put(std::move(next));
    }

private:
    std::atomic<const T*> now_{new T()};
    std::vector<std::unique_ptr<const T>> old_;
    mutable std::atomic<int> looks_{0};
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
