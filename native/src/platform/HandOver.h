// What one thread has for another (built-in mod "simthread", port), without a lock: who brings something never waits for who takes it, nor the
// other way round, also where one of the two is put aside in the middle of it.
#pragma once
#include <algorithm>
#include <atomic>
#include <utility>
#include <vector>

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
        if (Empty()) return all;
        for (Node* node = newest_.exchange(nullptr); node; delete std::exchange(node, node->next)) all.push_back(std::move(node->value));
        std::reverse(all.begin(), all.end());
        return all;
    }
    bool Empty() const { return !newest_.load(); }

private:
    struct Node {
        T value;
        Node* next;
    };
    std::atomic<Node*> newest_{nullptr};
};

}  // namespace platform
