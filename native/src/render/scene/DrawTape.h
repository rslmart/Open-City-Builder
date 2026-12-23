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
    }
    std::size_t End() const { return ops_.used; }
    std::size_t Bytes() const { return (ops_.used + data_.used) * sizeof(Block); }
    std::size_t Held() const { return (ops_.blocks.capacity() + data_.blocks.capacity()) * sizeof(Block); }

    // call(context, data): made by Play, where `data` is what Keep's results count from. It holds values only.
    template <class Call>
    void Put(const Call& call) {
        static_assert(std::is_trivially_copyable_v<Call> && alignof(Call) <= alignof(Block));
        const std::size_t at = ops_.Take(sizeof(Head) + sizeof(Call));
        const Head head{&Run<Call>, ops_.used};
        std::memcpy(ops_.At(at), &head, sizeof head);
        std::memcpy(ops_.At(at) + sizeof head, static_cast<const void*>(&call), sizeof call);
    }
    std::size_t Keep(const void* values, std::size_t bytes) {
        const std::size_t at = data_.Take(bytes) * sizeof(Block);
        if (bytes) std::memcpy(data_.At(0) + at, values, bytes);
        return at;
    }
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

private:
    struct alignas(16) Block { std::byte bytes[16]; };
    struct alignas(16) Head {
        void (*run)(const std::byte* call, Context& context, std::byte* data);
        std::size_t next;
    };
    // Grows, and keeps its size from picture to picture; but what one far larger picture needed (a save's region thumbnail records the
    // whole city's shadows) goes back once a picture used less than an eighth of it.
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
