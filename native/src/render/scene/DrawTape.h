// Draw calls written down with everything they use, to be made later without the city lock (built-in mod "simthread", port).
// SC4DrawContext records its own calls on one while it stands in for the renderer's context (SC4DrawContext::RecordOn): the
// arguments, vertices, indices and materials by value, the light and the texture names already worked out.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

#include "render/scene/TextureUses.h"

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
    struct alignas(16) Block { std::byte bytes[16]; };
    struct Chunk {
        std::unique_ptr<Block[]> blocks;
        std::size_t size = 0;   // in blocks, as all numbers here
    };
    static constexpr std::size_t kChunk = (256u << 10) / sizeof(Block);

public:
    // What a call is given: `data + at` is where the piece is that Keep returned `at` for.
    class Data {
    public:
        std::byte* operator+(std::size_t at) const { return Address(first_, rest_, at); }

    private:
        friend class DrawTape;
        Data(Block* first, const Chunk* rest) : first_(first), rest_(rest) {}
        Block* first_;
        const Chunk* rest_;   // the chunks after the first; null: the first one is all, however large
    };
    struct Range {
        std::size_t begin = 0, end = 0;
        explicit operator bool() const { return begin != end; }
    };

    void Clear() {
        ops_.Clear();
        data_.Clear();
        textures.Clear();
        lentBegin = lentEnd = nullptr;
        replayed = shapes = false;
        sum = 0;
    }
    DrawTape Trimmed() const {   // a copy that is no larger than it must be
        DrawTape copy;
        copy.ops_ = ops_.Trimmed();
        copy.data_ = data_.Trimmed();
        copy.textures = textures;
        copy.sum = sum;
        copy.shapes = shapes;
        return copy;
    }
    std::size_t End() const { return ops_.used; }
    std::size_t Bytes() const { return (ops_.used + data_.used) * sizeof(Block); }
    std::size_t Held() const { return (ops_.Held() + data_.Held()) * sizeof(Block); }

    // call(context, data): made by Play, where `data` is what Keep's results count from. It holds values only. `values`: what it was
    // made with, for the sum (types without padding; the call itself may have some).
    template <class Call, class... Values>
    void Put(const Call& call, const Values&... values) {
        static_assert(std::is_trivially_copyable_v<Call> && alignof(Call) <= alignof(Block));
        static_assert(sizeof(Head) + sizeof(Call) <= kChunk * sizeof(Block));
        const std::size_t before = ops_.used;
        const auto [at, record] = ops_.Take(sizeof(Head) + sizeof(Call));
        if (at != before) {   // it did not fit the rest of the chunk: Play goes from here to the next one (a Head is one block)
            const Head skip{&Skip, at};
            std::memcpy(ops_.At(before), &skip, sizeof skip);
        }
        const Head head{&Run<Call>, ops_.used};
        static_assert((std::is_trivially_copyable_v<Values> && ...) && !(std::is_pointer_v<Values> || ...));
        if (summing) {
            Note(&head.run, sizeof head.run);
            (Note(&values, sizeof values), ...);
        }
        std::memcpy(record, &head, sizeof head);
        std::memcpy(record + sizeof head, static_cast<const void*>(&call), sizeof call);
    }
    std::size_t Keep(const void* values, std::size_t bytes) {
        const auto [at, piece] = data_.Take(bytes);
        if (bytes) std::memcpy(piece, values, bytes);
        return at * sizeof(Block);
    }
    void Note(const void* values, std::size_t bytes) { sum = Mix(sum, values, bytes); }
    std::byte* Kept(std::size_t at) { return Data(data_.first.get(), data_.Rest()) + at; }
    void Play(Context& context, const Range& range) {
        const Data data(data_.first.get(), data_.Rest());
        const Chunk* const rest = ops_.Rest();
        for (std::size_t at = range.begin; at < range.end;) {
            // one chunk's records at a time: looked up for each record, a long tape plays half as slow again
            const std::size_t from = rest ? at & ~(kChunk - 1) : 0;
            const std::size_t to = rest ? std::min(range.end, from + kChunk) : range.end;
            std::byte* const chunk = ops_.At(from);
            while (at < to) {
                std::byte* record = chunk + (at - from) * sizeof(Block);
                const Head* head = std::launder(reinterpret_cast<const Head*>(record));
                head->run(record + sizeof(Head), context, data);
                at = head->next;
            }
        }
    }

    TextureUses textures;   // that the calls name

    // The recorder's own: the vertex array that is set, and memory that outlives the picture's drawing and needs no copy.
    const void* vertices = nullptr;
    int format = 0;
    const std::byte *lentBegin = nullptr, *lentEnd = nullptr;
    bool replayed = false;   // drawn again in later pictures: nothing is lent, the lender builds its arrays anew before those
    bool shapes = false;     // a call drew something: it did not only set states (whoever wants to know since when clears it)
    bool summing = false;    // SC4_SCENECHECK: `sum` is over the calls, their arguments, vertices and indices (not the cameras)
    std::uint64_t sum = 0;

private:
    static std::byte* Address(Block* first, const Chunk* rest, std::size_t at) {   // `at`: the number, in bytes
        constexpr std::size_t kBytes = kChunk * sizeof(Block);
        if (at < kBytes || !rest) return reinterpret_cast<std::byte*>(first) + at;
        return reinterpret_cast<std::byte*>(rest[at / kBytes - 1].blocks.get()) + at % kBytes;
    }
    struct alignas(16) Head {
        void (*run)(const std::byte* call, Context& context, Data data);
        std::size_t next;
    };
    // Blocks in chunks of one size: growing adds a chunk and copies nothing, and the allocator takes a freed one again. A piece lies
    // whole in one chunk; one larger than a chunk has a chunk of its own size. A piece has the number of its first block, counted as if
    // the chunks lay one after the other (one of its own size takes the numbers of several: their chunks, if any, wait).
    // The chunks stay from use to use, so a tape that is as large in every picture allocates nothing. All of them go back after a use
    // that needed less than an eighth of them, if they are more than 4 MB (a data view's, a region picture's).
    // A trimmed copy is one block, however large, with the same numbers; it is not written on (but after Clear).
    // Known limits: after a large use, uses of an eighth of it or more keep all of it; a large picture every few pictures makes the
    // chunks anew each time; a tape that is not filled again keeps what it holds; pieces that leave much of their chunks empty count as if
    // they filled them.
    struct Buffer {
        static constexpr std::size_t kAlwaysKept = (4u << 20) / sizeof(Block);
        struct More {   // the chunks after the first
            std::vector<Chunk> chunks;
            std::size_t room = 0;   // the first one's size
            Block* base = nullptr;  // the chunk that is written on,
            std::size_t from = 0;   // and its number
        };
        std::unique_ptr<Block[]> first;   // all there is of most tapes
        std::unique_ptr<More> more;
        std::size_t used = 0, limit = 0;   // the numbers written, and the end of the chunk that is written on

        Buffer() = default;
        Buffer(Buffer&&) = default;
        Buffer& operator=(Buffer&&) = default;
        Buffer(const Buffer& from) : Buffer(from.Trimmed()) {}

        const Chunk* Rest() const { return more ? more->chunks.data() : nullptr; }
        std::byte* At(std::size_t number) const { return Address(first.get(), Rest(), number * sizeof(Block)); }
        std::size_t Size(std::size_t chunk) const {
            if (chunk == 0) return more ? more->room : limit;
            return more && chunk <= more->chunks.size() ? more->chunks[chunk - 1].size : 0;
        }
        std::size_t Held() const {
            std::size_t blocks = Size(0);
            if (more)
                for (const Chunk& chunk : more->chunks) blocks += chunk.size;
            return blocks;
        }
        // The number of a new piece, and where it is.
        std::pair<std::size_t, std::byte*> Take(std::size_t bytes) {
            const std::size_t blocks = bytes ? (bytes + sizeof(Block) - 1) / sizeof(Block) : 1;   // an empty piece has a place, too
            const std::size_t at = used + blocks <= limit ? used : Next(blocks);
            used = at + blocks;
            return {at, reinterpret_cast<std::byte*>(more ? more->base + (at - more->from) : first.get() + at)};
        }
        // Not inlined, so that Take is: else a recorded call costs a function call more.
        [[gnu::noinline]] std::size_t Next(std::size_t blocks) {   // the start of the next chunk that begins at `used` or later, made if need be
            const std::size_t chunk = (used + kChunk - 1) / kChunk, size = std::max(blocks, kChunk);
            // one of its own size serves a piece of just that size again: smaller pieces in it would lie among the next chunks' numbers
            if (Size(chunk) < blocks || Size(chunk) > size) Make(chunk, size);
            if (more) {
                more->base = chunk ? more->chunks[chunk - 1].blocks.get() : first.get();
                more->from = chunk * kChunk;
            }
            limit = chunk * kChunk + Size(chunk);
            return chunk * kChunk;
        }
        void Make(std::size_t chunk, std::size_t size) {
            std::unique_ptr<Block[]> made(new Block[size]);   // not zeroed: only what is written is read
            if (!more && (chunk || size > kChunk)) {   // (after Clear, `limit` would not tell the size of a large first one)
                more = std::make_unique<More>();
                more->room = limit;
            }
            if (chunk == 0) {
                first = std::move(made);
                (more ? more->room : limit) = size;
                return;
            }
            if (more->chunks.size() < chunk) more->chunks.resize(chunk);
            more->chunks[chunk - 1] = {std::move(made), size};
        }
        Buffer Trimmed() const {   // one block, no larger than it must be
            Buffer copy;
            copy.used = copy.limit = used;
            if (!used) return copy;
            copy.first.reset(new Block[used]);
            for (std::size_t chunk = 0; chunk * kChunk < used;) {
                const std::size_t size = Size(chunk), start = chunk * kChunk;
                if (size) std::memcpy(copy.first.get() + start, chunk ? more->chunks[chunk - 1].blocks.get() : first.get(), std::min(size, used - start) * sizeof(Block));
                chunk += size > kChunk ? (size + kChunk - 1) / kChunk : 1;   // not those whose numbers one of its own size has
            }
            return copy;
        }
        void Clear() {
            const std::size_t held = Held();
            if (held > kAlwaysKept && used < held / 8) first.reset(), more.reset(), limit = 0;
            if (more) more->base = first.get(), more->from = 0;
            limit = first && Size(0) == kChunk ? kChunk : 0;   // 0: the first piece asks Next whether the first chunk suits it (a moved tape has none)
            used = 0;
        }
    };
    template <class Call>
    static void Run(const std::byte* call, Context& context, Data data) {
        (*std::launder(reinterpret_cast<const Call*>(call)))(context, data);
    }
    static void Skip(const std::byte*, Context&, Data) {}

    Buffer ops_, data_;
};

}  // namespace scene
