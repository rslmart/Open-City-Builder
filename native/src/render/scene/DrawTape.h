// Draw calls written down with everything they use, to be made later without the city lock (built-in mod "simthread", port).
// SC4DrawContext records its own calls on one while it stands in for the renderer's context (SC4DrawContext::RecordOn): the
// arguments, vertices, indices and materials by value, the light and the texture names already worked out.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <type_traits>
#include <vector>

namespace scene {

// A sum over values, for telling whether they are what they were.
inline std::uint64_t Mix(std::uint64_t sum, const void* values, std::size_t bytes) {
    const auto* from = static_cast<const unsigned char*>(values);
    for (std::size_t at = 0; at < bytes; at += 8) {
        std::uint64_t word = 0;
        std::memcpy(&word, from + at, bytes - at < 8 ? bytes - at : 8);
        sum = (sum ^ word) * 0x9e3779b97f4a7c15u;
        sum ^= sum >> 32;
    }
    return sum;
}

template <class Context>
class DrawTape {
public:
    struct Range {
        std::size_t begin = 0, end = 0;
        explicit operator bool() const { return begin != end; }
    };

    void Clear() {
        ops_.Clear();
        data_.Clear();
        lentBegin = lentEnd = nullptr;
        replayed = shapes = false;
        sum = 0;
    }
    DrawTape Trimmed() const {   // a copy that is no larger than it must be
        DrawTape copy;
        copy.ops_ = ops_.Trimmed();
        copy.data_ = data_.Trimmed();
        copy.sum = sum;
        copy.shapes = shapes;
        return copy;
    }
    std::size_t End() const { return ops_.used; }
    std::size_t Bytes() const { return (ops_.used + data_.used) * sizeof(Block); }
    std::size_t Held() const { return (ops_.blocks.capacity() + data_.blocks.capacity()) * sizeof(Block); }

    // call(context, data): made by Play, where `data` is what Keep's results count from. It holds values only. `values`: what it was
    // made with, for the sum (types without padding; the call itself may have some).
    template <class Call, class... Values>
    void Put(const Call& call, const Values&... values) {
        static_assert(std::is_trivially_copyable_v<Call> && alignof(Call) <= alignof(Block));
        const std::size_t at = ops_.Take(sizeof(Head) + sizeof(Call));
        const Head head{&Run<Call>, ops_.used};
        static_assert((std::is_trivially_copyable_v<Values> && ...) && !(std::is_pointer_v<Values> || ...));
        if (summing) {
            Note(&head.run, sizeof head.run);
            (Note(&values, sizeof values), ...);
        }
        std::memcpy(ops_.At(at), &head, sizeof head);
        std::memcpy(ops_.At(at) + sizeof head, static_cast<const void*>(&call), sizeof call);
    }
    std::size_t Keep(const void* values, std::size_t bytes) {
        const std::size_t at = data_.Take(bytes) * sizeof(Block);
        if (bytes) std::memcpy(data_.At(0) + at, values, bytes);
        return at;
    }
    void Note(const void* values, std::size_t bytes) { sum = Mix(sum, values, bytes); }
    std::byte* Kept(std::size_t at) { return data_.At(0) + at; }   // until the next Keep
    void Play(Context& context, const Range& range) {
        for (std::size_t at = range.begin; at < range.end;) {
            const Head* head = std::launder(reinterpret_cast<const Head*>(ops_.At(at)));
            head->run(ops_.At(at) + sizeof(Head), context, data_.At(0));
            at = head->next;
        }
    }

    // The recorder's own: the vertex array that is set, and memory that outlives the picture's drawing and needs no copy.
    const void* vertices = nullptr;
    int format = 0;
    const std::byte *lentBegin = nullptr, *lentEnd = nullptr;
    bool replayed = false;   // drawn again in later pictures: nothing is lent, the lender builds its arrays anew before those
    bool shapes = false;     // a call drew something: it did not only set states (whoever wants to know since when clears it)
    bool summing = false;    // SC4_SCENECHECK: `sum` is over the calls, their arguments, vertices and indices (not the cameras)
    std::uint64_t sum = 0;

private:
    struct alignas(16) Block { std::byte bytes[16]; };
    struct alignas(16) Head {
        void (*run)(const std::byte* call, Context& context, std::byte* data);
        std::size_t next;
    };
    // Grows, and keeps its size from picture to picture; but what one far larger picture needed (a data view's) goes back once a picture
    // used less than an eighth of it.
    // Known limit: a large picture every few pictures frees and grows it each time, and a packet that is not filled again keeps it.
    struct Buffer {
        static constexpr std::size_t kAlwaysKept = (4u << 20) / sizeof(Block);
        std::vector<Block> blocks;
        std::size_t used = 0;
        std::size_t Take(std::size_t bytes) {
            const std::size_t at = used;
            used += (bytes + sizeof(Block) - 1) / sizeof(Block);
            if (used > blocks.size()) blocks.resize(used * 2);
            return at;
        }
        Buffer Trimmed() const { return {{blocks.begin(), blocks.begin() + static_cast<std::ptrdiff_t>(used)}, used}; }
        void Clear() {
            if (blocks.size() > kAlwaysKept && used < blocks.size() / 8) std::vector<Block>().swap(blocks);
            used = 0;
        }
        std::byte* At(std::size_t block) { return reinterpret_cast<std::byte*>(blocks.data() + block); }
    };
    template <class Call>
    static void Run(const std::byte* call, Context& context, std::byte* data) {
        (*std::launder(reinterpret_cast<const Call*>(call)))(context, data);
    }

    Buffer ops_, data_;
};

}  // namespace scene
