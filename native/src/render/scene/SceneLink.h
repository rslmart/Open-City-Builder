// The link between the city and the thread that draws (built-in mod "simthread", port).
//
// The city side ("writer": whoever holds the city lock, main thread or worker) announces its drawn things by handle and publishes
// one packet per picture. The drawing side ("reader": one thread) keeps one resource per handle and never asks the city.
//   changes   a first-in-first-out stream of insert / change / remove, with a limit on the bytes that wait to be read
//   packets   three slots: the writer always has one to fill, the reader keeps the one it draws, the newest waits in between
//   resources the writer makes and frees them (they hold city references); the reader gives them back through a list
// Reset: when the stream is over its limit the writer stops sending ("lost"). Once the reader has read all that waits, the writer
// sends a reset and then everything there is (the baseline); changes after it follow in the same stream. An epoch (a city) begins
// the same way. The stream is in order, so a packet needs only the count of changes that belong before it (its mark).
// Until the baseline is there the reader keeps the last complete picture whole: its packet, and its resources too, because it holds
// back the changes it reads on the way. A reset among them ends what it held before.
// Each baseline waits until the one before is read, so beside the picture's own resources there are at most two full copies (one
// held back, one in the stream), each with a stream limit of changes after it, however often the stream overflows.
//
// Nothing here may include a city header (scripts/tests/render_sceneincludes_test.cpp).
#pragma once

#include <atomic>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace scene {

struct Handle {
    std::uint32_t index = 0, generation = 0, epoch = 0;   // generation 0: no handle
    explicit operator bool() const { return generation != 0; }
    friend auto operator<=>(const Handle&, const Handle&) = default;
};

// A resource is derived from this: the link in the list that brings it back to the city.
struct Returnable {
    Returnable* nextReturned = nullptr;
    std::uint32_t linkBytes = 0;   // as it is held (KeptBytes)
    std::uint32_t linkSpare = 0;   // the writer's, before it is sent: held beyond the bytes sent, the spare room of its lists
};

// Any thread pushes; whoever holds the city takes the whole list.
class ReturnList {
public:
    void Push(Returnable* node) {
        node->nextReturned = head_.load(std::memory_order_relaxed);
        while (!head_.compare_exchange_weak(node->nextReturned, node, std::memory_order_release, std::memory_order_relaxed)) {}
    }
    Returnable* TakeAll() { return head_.exchange(nullptr, std::memory_order_acquire); }

private:
    std::atomic<Returnable*> head_{nullptr};
};

// Storage that one large use made goes back only after 120 uses in a row that needed less than an eighth of it: while the player
// zooms or turns, large and small follow each other, and tens of megabytes would be freed and made anew each time.
class SpareRoom {
public:
    template <class T>
    void Empty(std::vector<T>& list) {   // a use is over: the list holds what it needed
        constexpr std::size_t kAlwaysKept = 4u << 20;
        if (list.capacity() * sizeof(T) <= kAlwaysKept || list.size() >= list.capacity() / 8) small_ = 0;
        else if (++small_ == 120) {
            small_ = 0;
            std::vector<T>().swap(list);
        }
        list.clear();
    }

private:
    int small_ = 0;
};

// Three packets; one atomic byte holds the waiting slot and whether it is new, so the two are never seen apart.
template <class Packet>
class PacketSlots {
public:
    Packet& Back() { return slots_[back_]; }
    bool Publish() {   // true: the packet that waited was never drawn
        const std::uint8_t old = middle_.exchange(static_cast<std::uint8_t>(back_ | kNew), std::memory_order_acq_rel);
        back_ = old & kIndex;
        return (old & kNew) != 0;
    }
    bool Acquire() {   // false: nothing new, Front() stays
        if (!(middle_.load(std::memory_order_relaxed) & kNew)) return false;
        front_ = middle_.exchange(front_, std::memory_order_acq_rel) & kIndex;
        return true;
    }
    Packet& Front() { return slots_[front_]; }
    const Packet& Next() const { return slots_[middle_.load(std::memory_order_acquire) & kIndex]; }
    bool Waiting() const { return (middle_.load(std::memory_order_acquire) & kNew) != 0; }   // the newest one was not taken yet

private:
    static constexpr std::uint8_t kIndex = 3, kNew = 4;
    Packet slots_[3];
    std::uint8_t back_ = 0, front_ = 2;
    std::atomic<std::uint8_t> middle_{1};
};

// One writer at a time, one reader. Chunks are freed as they are read.
template <class Item>
class ChangeStream {
public:
    ChangeStream() : head_(new Chunk), tail_(head_) {}
    ~ChangeStream() {
        while (head_) delete std::exchange(head_, head_->next);
    }
    ChangeStream(const ChangeStream&) = delete;
    ChangeStream& operator=(const ChangeStream&) = delete;

    void Append(const Item& item, std::size_t payloadBytes) {
        const std::uint64_t n = written_.load(std::memory_order_relaxed);
        const std::size_t at = n % kChunk;
        if (n != 0 && at == 0) tail_ = tail_->next = new Chunk;
        tail_->items[at] = {item, payloadBytes + sizeof(Slot)};
        bytes_.fetch_add(payloadBytes + sizeof(Slot), std::memory_order_relaxed);
        written_.store(n + 1, std::memory_order_release);
    }
    template <class Fn>
    void ReadTo(std::uint64_t mark, Fn&& fn) {
        const std::uint64_t written = written_.load(std::memory_order_acquire);
        if (mark > written) mark = written;
        for (std::uint64_t n = read_.load(std::memory_order_relaxed); n < mark; ++n) {
            if (n != 0 && n % kChunk == 0) delete std::exchange(head_, head_->next);
            const Slot& slot = head_->items[n % kChunk];
            fn(slot.item);
            bytes_.fetch_sub(slot.bytes, std::memory_order_relaxed);
            read_.store(n + 1, std::memory_order_release);
        }
    }
    std::uint64_t Written() const { return written_.load(std::memory_order_acquire); }
    std::uint64_t Read() const { return read_.load(std::memory_order_acquire); }
    std::size_t WaitingBytes() const { return bytes_.load(std::memory_order_relaxed); }

private:
    static constexpr std::size_t kChunk = 256;
    struct Slot {
        Item item;
        std::size_t bytes = 0;
    };
    struct Chunk {
        Slot items[kChunk];
        Chunk* next = nullptr;
    };
    Chunk* head_;   // the reader's
    Chunk* tail_;   // the writer's
    std::atomic<std::uint64_t> written_{0}, read_{0};
    std::atomic<std::size_t> bytes_{0};
};

// Resource is derived from Returnable; Body is what a packet carries (the writer fills it, the reader draws it).
template <class Resource, class Body>
class SceneLink {
public:
    struct Packet {
        std::uint64_t mark = 0;     // the changes that belong before this picture
        std::uint32_t epoch = 0;
        bool complete = false;      // false: the stream was over its limit, the body lists nothing
        Body body;
    };

    explicit SceneLink(std::size_t byteLimit) : byteLimit_(byteLimit) {}

    // ---- the city's side (the caller holds the city lock) ----
    Handle Insert(Resource* resource, std::size_t bytes) {
        Handle handle;
        if (free_.empty()) {
            handle.index = static_cast<std::uint32_t>(generations_.size());
            generations_.push_back(0);
        } else {
            handle.index = free_.back();
            free_.pop_back();
        }
        if (++generations_[handle.index] == 0) ++generations_[handle.index];
        handle.generation = generations_[handle.index];
        handle.epoch = epoch_;
        Send({Kind::Set, handle, resource}, bytes);
        return handle;
    }
    void Change(const Handle& handle, Resource* resource, std::size_t bytes) { Send({Kind::Set, handle, resource}, bytes); }
    void Remove(const Handle& handle) {
        if (handle.epoch != epoch_) return;   // an ended epoch took it already
        free_.push_back(handle.index);
        Send({Kind::Remove, handle, nullptr}, 0);
    }
    // Over the limit and the reader has caught up: send a Reset, then every living handle again with Change.
    bool WantsBaseline() const { return lost_ && stream_.Read() == stream_.Written(); }
    // Everything is to be sent anew for another reason: not while the last baseline waits to be read, or full copies would pile up in
    // front of a reader that stands still. The writer then stops as if over the limit.
    bool MayResend() {
        if (stream_.Read() < baselineMark_) lost_ = true;
        return !lost_ || WantsBaseline();
    }
    void BeginBaseline() {
        if (stream_.Written() != epochMark_) stream_.Append({Kind::Reset, Handle{0, 0, epoch_}, nullptr}, 0);   // else the epoch's stands
        lost_ = false;
        inBaseline_ = true;   // as large as the city: until it is read, its bytes do not count against the limit
        baselineBytes_ = 0;
        ++resets_;
    }
    void EndBaseline() {
        inBaseline_ = false;
        baselineMark_ = stream_.Written();
    }
    // A new city: every handle of the old one is dead; the reader drops what it keeps when it reads the reset.
    void BeginEpoch(std::uint32_t epoch) {
        epoch_ = epoch;
        generations_.clear();
        free_.clear();
        lost_ = false;
        stream_.Append({Kind::Reset, Handle{0, 0, epoch}, nullptr}, 0);
        epochMark_ = stream_.Written();
    }
    Body& PacketBody() { return slots_.Back().body; }
    void Publish() {
        Packet& packet = slots_.Back();
        packet.mark = stream_.Written();
        packet.epoch = epoch_;
        packet.complete = !lost_;
        published_ = packet.mark;
        if (slots_.Publish()) ++skipped_;
    }
    std::uint64_t Published() const { return published_; }   // the newest packet's mark
    bool Lost() const { return lost_; }
    // The drawing has not come for the last packet. One that it left out (HoldNext) stays in its slot and is read all the same: what was sent
    // after that waits for the next packet, which this must not hold back.
    bool Unread() const { return slots_.Waiting() && stream_.Read() < published_; }
    std::uint32_t Epoch() const { return epoch_; }
    std::size_t WaitingBytes() const { return stream_.WaitingBytes(); }
    std::uint64_t Resets() const { return resets_; }
    std::uint64_t Skipped() const { return skipped_; }
    // For measuring: the resources that are not freed yet (what the drawing has, what it has replaced, what waits), and this side's tables.
    std::size_t KeptBytes() const { return kept_; }
    std::size_t CityTableBytes() const { return (generations_.capacity() + free_.capacity()) * sizeof(std::uint32_t); }
    // Frees what the reader gave back. more() is asked before each one; false: the rest waits for the next call. True: nothing is left.
    template <class Fn, class More = bool (*)()>
    bool FreeReturned(Fn&& release, More more = [] { return true; }) {
        while (freeing_ || (freeing_ = returned_.TakeAll())) {
            if (!more()) return false;
            Returnable* node = std::exchange(freeing_, freeing_->nextReturned);
            kept_ -= node->linkBytes;
            release(static_cast<Resource*>(node));
        }
        return true;
    }

    // ---- the drawing side ----
    // Takes the newest packet and brings the resources to its mark. False: no new packet, or one of a stream over its limit: the
    // last complete one stands (never one of an ended epoch).
    // changed(before, now): one call per resource that comes, is replaced or goes (null: none); `before` lives until its picture ends.
    template <class Fn>
    bool Acquire(std::uint64_t picture, Fn&& changed) {
        if (!slots_.Acquire()) return false;
        Packet& packet = slots_.Front();
        if (!packet.complete && shown_.complete && packet.epoch == shown_.epoch) {
            HoldTo(packet.mark);
            return false;
        }
        HoldTo(packet.mark);
        for (const Message& message : held_) Apply(message, picture, changed);
        heldRoom_.Empty(held_);
        std::swap(shown_, packet);   // the writer gets the old one's memory back with the slot
        return true;
    }
    // Everything sent so far, packet or not (the caller holds the city lock and is the drawing side).
    template <class Fn>
    void ReadOn(std::uint64_t picture, Fn&& changed) {
        for (const Message& message : std::exchange(held_, {})) Apply(message, picture, changed);   // they were sent before
        stream_.ReadTo(stream_.Written(), [&](const Message& message) { Apply(message, picture, changed); });
    }
    bool Acquire(std::uint64_t picture) { return Acquire(picture, Unheard); }
    // Reads what waits without applying it, the last baseline too, so that the city may send the next one at once (WantsBaseline):
    // where both sides are one thread.
    void HoldBack() { HoldTo(stream_.Written()); }
    // The same up to the packet that waits, which is not taken: its picture is not whole, or not drawn.
    void HoldNext() {
        if (slots_.Waiting()) HoldTo(slots_.Next().mark);
    }
    std::size_t DrawingTableBytes() const {
        return held_.capacity() * sizeof(Message) + proxies_.capacity() * sizeof(Proxy) + retired_.capacity() * sizeof(Retired);
    }
    template <class Fn>
    void EachDrawn(Fn&& fn) {   // this side's two packets; the city's is PacketBody(), and one is between them
        fn(slots_.Front().body);
        fn(shown_.body);
    }
    Packet& Current() { return shown_; }
    const Packet& Current() const { return shown_; }
    const Packet& Next() const { return slots_.Next(); }   // the one that waits. Only while the city's side publishes no other
    std::size_t HeldBack() const { return held_.size(); }
    Resource* Find(const Handle& handle) const {
        if (!handle || handle.index >= proxies_.size() || proxies_[handle.index].handle != handle) return nullptr;
        return proxies_[handle.index].resource;
    }
    // Pictures up to this one are finished: what was taken out while they were drawn goes back.
    void FinishPicture(std::uint64_t picture) {
        std::size_t kept = 0;
        for (const Retired& r : retired_) {
            if (r.picture <= picture) returned_.Push(r.resource);
            else retired_[kept++] = r;
        }
        if (kept == 0) retiredRoom_.Empty(retired_);
        else retired_.resize(kept);
    }

    // The end (the caller holds the city and nothing draws): everything the link still has goes to the return list.
    void Drop() {
        slots_.Acquire();   // a packet that waits is of what ends here: nobody draws it
        HoldTo(stream_.Written());
        ReturnHeld();
        shown_.complete = false;
        DropProxies(0, Unheard);
        FinishPicture(~std::uint64_t{0});
    }

private:
    enum class Kind : std::uint8_t { Set, Remove, Reset };
    struct Message {
        Kind kind = Kind::Reset;
        Handle handle;
        Resource* resource = nullptr;
    };
    struct Proxy {
        Handle handle;
        Resource* resource = nullptr;
    };
    struct Retired {
        Resource* resource;
        std::uint64_t picture;
    };

    void Send(const Message& message, std::size_t bytes) {
        if (message.resource) {
            message.resource->linkBytes = static_cast<std::uint32_t>(bytes) + message.resource->linkSpare;
            kept_ += message.resource->linkBytes;
        }
        if (inBaseline_) baselineBytes_ += bytes + 2 * sizeof(Message);
        else if (!lost_ && stream_.WaitingBytes() + bytes > byteLimit_ + (stream_.Read() < baselineMark_ ? baselineBytes_ : 0)) lost_ = true;
        if (!lost_) stream_.Append(message, bytes);
        else if (message.resource) returned_.Push(message.resource);
    }
    void HoldTo(std::uint64_t mark) {
        stream_.ReadTo(mark, [&](const Message& message) {
            if (message.kind == Kind::Reset) ReturnHeld();   // superseded before any picture drew it
            held_.push_back(message);
        });
    }
    void ReturnHeld() {
        for (const Message& message : held_)
            if (message.resource) returned_.Push(message.resource);
        heldRoom_.Empty(held_);
    }
    static void Unheard(const Resource*, const Resource*) {}
    template <class Fn>
    void Apply(const Message& message, std::uint64_t picture, Fn&& changed) {
        if (message.kind == Kind::Reset) return DropProxies(picture, changed);
        if (message.handle.index >= proxies_.size()) proxies_.resize(message.handle.index + 1);
        Proxy& proxy = proxies_[message.handle.index];
        changed(static_cast<const Resource*>(proxy.resource), static_cast<const Resource*>(message.resource));
        Retire(proxy.resource, picture);
        proxy = message.kind == Kind::Set ? Proxy{message.handle, message.resource} : Proxy{};
    }
    template <class Fn>
    void DropProxies(std::uint64_t picture, Fn&& changed) {
        for (Proxy& proxy : proxies_) {
            if (proxy.resource) changed(static_cast<const Resource*>(proxy.resource), static_cast<const Resource*>(nullptr));
            Retire(proxy.resource, picture);
        }
        proxies_.clear();
    }
    void Retire(Resource* resource, std::uint64_t picture) {
        if (resource) retired_.push_back({resource, picture});
    }

    ChangeStream<Message> stream_;
    PacketSlots<Packet> slots_;
    ReturnList returned_;
    // the city's
    const std::size_t byteLimit_;
    std::vector<std::uint32_t> generations_, free_;
    std::uint32_t epoch_ = 0;
    std::uint64_t resets_ = 0, skipped_ = 0, published_ = 0;
    std::uint64_t baselineMark_ = 0, epochMark_ = 0;   // the stream's length after the last baseline / the last epoch's reset
    std::size_t baselineBytes_ = 0, kept_ = 0;
    Returnable* freeing_ = nullptr;   // given back, and left over by a call that was not to free all
    bool lost_ = false, inBaseline_ = false;
    // the drawing thread's
    Packet shown_;                 // the picture it draws
    std::vector<Message> held_;    // read, but not applied: they come after the picture it still draws
    std::vector<Proxy> proxies_;
    std::vector<Retired> retired_;
    SpareRoom heldRoom_, retiredRoom_;
};

}  // namespace scene
