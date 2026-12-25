// The recorded draw calls (render/scene/DrawTape.h), which grow in chunks of 256 KB: a record that does not fit the rest of a chunk,
// a piece larger than a chunk, a trimmed copy of a tape of several chunks, and a tape that is as large in every picture and
// allocates nothing. (What one large use made goes back: render_scenelink.)
#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <vector>

#include "render/scene/DrawTape.h"

static int failures = 0, allocations = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

void* operator new(std::size_t bytes) {
    ++allocations;
    if (void* made = std::malloc(bytes ? bytes : 1)) return made;
    std::abort();
}
void* operator new[](std::size_t bytes) { return operator new(bytes); }
void operator delete(void* made) noexcept { std::free(made); }
void operator delete[](void* made) noexcept { std::free(made); }
void operator delete(void* made, std::size_t) noexcept { std::free(made); }
void operator delete[](void* made, std::size_t) noexcept { std::free(made); }

namespace {
constexpr std::size_t kChunk = 256 * 1024;

using Log = std::vector<int>;   // what the calls found
using Tape = scene::DrawTape<Log>;

void Numbered(Tape& tape, int number) {   // a call of a size that does not divide a chunk's
    std::array<int, 300> values{};
    values.fill(number);
    tape.Put([values](Log& log, Tape::Data) { log.push_back(values.front() == values.back() ? values.front() : -1); });
}
// A piece of `bytes` that are all `value`, and a call that finds whether they still are.
void Piece(Tape& tape, std::size_t bytes, int value) {
    static std::vector<unsigned char> from;
    from.assign(bytes, static_cast<unsigned char>(value));
    const std::size_t at = tape.Keep(from.data(), bytes);
    tape.Put([at, bytes, value](Log& log, Tape::Data data) {
        const auto* kept = reinterpret_cast<const unsigned char*>(data + at);
        std::size_t same = 0;
        while (same < bytes && kept[same] == static_cast<unsigned char>(value)) ++same;
        log.push_back(same == bytes ? value : -1);
    });
}
Log Play(Tape& tape, Tape::Range range) {
    Log log;
    log.reserve(1000);
    tape.Play(log, range);
    return log;
}
Log Play(Tape& tape) { return Play(tape, {0, tape.End()}); }
Log Count(int from, int to) {
    Log log;
    for (int i = from; i < to; ++i) log.push_back(i);
    return log;
}
}  // namespace

int main() {
    // records that do not fit the rest of a chunk: all of them play in order, and so does each one's own range
    {
        Tape tape;
        std::vector<std::size_t> starts;
        for (int i = 0; i < 600; ++i) {
            starts.push_back(tape.End());
            Numbered(tape, i);
        }
        starts.push_back(tape.End());
        CHECK(tape.Bytes() > 2 * kChunk);
        CHECK(Play(tape) == Count(0, 600));
        for (int i = 0; i < 600; ++i) CHECK(Play(tape, {starts[i], starts[i + 1]}) == Log{i});
    }
    // pieces larger than a chunk, the first one and one between small ones
    {
        Tape tape;
        Piece(tape, 3 * kChunk - 100, 1);
        Piece(tape, 100, 2);
        Piece(tape, 2 * kChunk, 3);
        Piece(tape, 0, 4);
        Piece(tape, 100, 5);
        CHECK(Play(tape) == Count(1, 6));
    }
    // a trimmed copy of several chunks plays the same calls
    {
        Tape tape;
        for (int i = 0; i < 600; ++i) Numbered(tape, i);
        for (int i = 0; i < 20; ++i) Piece(tape, 100'000, i);
        Log expected = Count(0, 600);
        for (int i = 0; i < 20; ++i) expected.push_back(i);
        Tape copy = tape.Trimmed();
        CHECK(Play(copy) == expected && copy.Held() == copy.Bytes() && copy.Held() < tape.Held());
        // the next picture has a large piece where chunks of small ones were: they are not copied over it
        tape.Clear();
        Piece(tape, 100, 1);
        Piece(tape, 3 * kChunk, 2);
        Piece(tape, 100, 3);
        Tape second = tape.Trimmed();
        CHECK(Play(second) == Count(1, 4));
        CHECK(Play(copy) == expected);   // and the first copy holds its own
        // a copy that is cleared is written on like any tape
        Tape small;
        Numbered(small, 7);
        Tape reused = small.Trimmed();
        reused.Clear();
        for (int i = 0; i < 600; ++i) Numbered(reused, i);
        CHECK(Play(reused) == Count(0, 600));
    }
    // a tape whose first piece was large, then a picture of small ones across several chunks: trimmed, too
    {
        Tape tape;
        Piece(tape, 3 * kChunk, 1);
        Piece(tape, 100, 2);
        tape.Clear();
        for (int i = 0; i < 20; ++i) Piece(tape, 100'000, i);
        Tape copy = tape.Trimmed();
        CHECK(Play(tape) == Count(0, 20) && Play(copy) == Count(0, 20));
    }
    // a tape as large in every picture, pieces larger than a chunk included, allocates nothing after the first
    {
        Tape tape;
        std::vector<unsigned char> bytes(3 * kChunk);
        const auto picture = [&] {
            tape.Clear();
            tape.Keep(bytes.data(), bytes.size());
            for (int i = 0; i < 200; ++i) tape.Keep(bytes.data(), 96'000);
            tape.Keep(bytes.data(), 2 * kChunk);
            for (int i = 0; i < 600; ++i) Numbered(tape, i);
        };
        picture();
        const std::size_t held = tape.Held();
        CHECK(held > 16u << 20);
        const int before = allocations;
        for (int i = 0; i < 4; ++i) picture();
        CHECK(allocations == before && tape.Held() == held);
        // nor does one that holds a single large piece
        Tape one;
        const auto single = [&] { one.Clear(); one.Keep(bytes.data(), bytes.size()); };
        single();
        const int then = allocations;
        single();
        CHECK(allocations == then);
    }
    // a tape that was moved from can be used again
    {
        Tape from;
        for (int i = 0; i < 20; ++i) Numbered(from, i);
        Tape to = std::move(from);
        from.Clear();
        for (int i = 0; i < 5; ++i) Numbered(from, i);
        CHECK(Play(to) == Count(0, 20) && Play(from) == Count(0, 5));
    }
    std::printf("%s\n", failures ? "FAILED" : "draw tape: all checks passed");
    return failures ? 1 : 0;
}
