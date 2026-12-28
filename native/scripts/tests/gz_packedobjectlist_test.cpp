#include <cstdio>
#include <cstring>
#include <random>
#include <thread>

#include <zlib.h>

#include "gz/PackedObjectList.h"
#include "rz/nRZHash.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using Bytes = std::vector<std::uint8_t>;
using Header = PackedBlockHeader;
static constexpr std::size_t kHeader = sizeof(Header);
static std::mt19937 rng(7);

static void Put(Bytes& to, std::size_t at, std::uint32_t value) { std::memcpy(&to[at], &value, 4); }
static Header HeaderAt(const Bytes& from, std::size_t at) { Header h; std::memcpy(&h, &from[at], kHeader); return h; }

// an object of `size` bytes: an id, then bytes that differ little (0: not at all) from one object to the next
static void AddObject(Bytes& list, std::uint32_t size, unsigned spread) {
    const std::size_t at = list.size();
    list.resize(at + size);
    for (std::size_t i = 8; i < size && spread; ++i) list[at + i] = static_cast<std::uint8_t>(i * 7 + rng() % spread);
    Put(list, at, size);
    Put(list, at + 4, nRZHash::CRC32(&list[at + 8], size - 8 < 250000 ? size - 8 : 250000));
}

// packs, unpacks and compares; the number of blocks
static std::uint32_t RoundTrip(const Bytes& list) {
    Bytes packed, back;
    std::string error;
    PackedObjectList opened;
    CHECK(PackObjectList(list.data(), list.size(), packed));
    CHECK(UnpackObjectList(packed.data(), packed.size(), UINT32_MAX, back, error) && back == list);
    CHECK(opened.Open(packed.data(), packed.size(), UINT32_MAX, error) && opened.PlainSize() == list.size());
    return opened.BlockCount();
}

static void Remake(Bytes& packed, const std::vector<std::size_t>& blocks) {   // the checks and the index, as if the changes belonged there
    PackedListIndex index;
    for (const std::size_t at : blocks) {
        const Header h = HeaderAt(packed, at);
        const std::size_t stored = std::min<std::size_t>(h.stored, packed.size() - at - kHeader);
        Put(packed, at + kHeader - 4, static_cast<std::uint32_t>(crc32(crc32(0, &packed[at], kHeader - 4), &packed[at + kHeader], static_cast<uInt>(stored))));
        index.Add(Bytes(packed.begin() + static_cast<std::ptrdiff_t>(at), packed.begin() + static_cast<std::ptrdiff_t>(at + kHeader)));
    }
    const Bytes end = index.Finish();
    std::memcpy(&packed[packed.size() - end.size()], end.data(), end.size());
}

int main() {
    std::string error;
    Bytes list, packed, out;

    // what fits, and what is just too large for a block
    CHECK(RoundTrip({}) == 0);
    for (const auto& [size, blocks] : {std::pair{12u, 1u}, {Header::kBlockSize, 1u}, {Header::kBlockSize + 1, 2u}, {2 * Header::kBlockSize, 2u}, {2 * Header::kBlockSize + 1, 3u}}) {
        Bytes one;
        AddObject(one, size, 0);
        CHECK(RoundTrip(one) == blocks);
    }
    Bytes same;   // the most a packer can make small
    for (int i = 0; i < 400000; ++i) AddObject(same, 12, 0);
    CHECK(RoundTrip(same) == 2);

    // many sizes, with an object of three pieces between them
    for (int i = 0; i < 80000; ++i) {
        if (i == 40000) AddObject(list, 9000000, 3);
        AddObject(list, i % 5 == 0 ? 12 + rng() % 200 : i % 2 ? 97 : 140, 3);
    }
    CHECK(RoundTrip(list) == 7);

    // the same object by object, the blocks packed and unpacked on threads
    std::vector<PlainBlock> plain;
    ObjectBlocks blocks([&](PlainBlock&& block) { plain.push_back(std::move(block)); return true; });
    CHECK(!blocks.Add(list.data(), 3));   // refused: no id; the list goes on without it
    for (std::size_t at = 0, size; at < list.size(); at += size) {
        size = list[at] | list[at + 1] << 8 | list[at + 2] << 16;
        CHECK(blocks.Add(&list[at + 8], size - 8));
    }
    CHECK(blocks.Finish());
    std::vector<Bytes> done(plain.size());
    const auto onThreads = [&](auto work) {
        std::vector<std::thread> threads;
        for (std::uint32_t i = 0; i < plain.size(); ++i) threads.emplace_back(work, i);
        for (std::thread& thread : threads) thread.join();
    };
    onThreads([&](std::uint32_t i) { done[i] = PackBlock(plain[i]); });
    PackedListIndex index;
    for (const Bytes& block : done) { out.insert(out.end(), block.begin(), block.end()); index.Add(block); }
    const Bytes end = index.Finish();
    out.insert(out.end(), end.begin(), end.end());
    CHECK(PackObjectList(list.data(), list.size(), packed) && out == packed);
    PackedObjectList opened;
    CHECK(opened.Open(packed.data(), packed.size(), UINT32_MAX, error) && opened.ObjectCount() == 80001);
    Bytes back(opened.PlainSize());
    std::vector<std::string> errors(plain.size());
    onThreads([&](std::uint32_t i) { opened.Unpack(i, back.data() + opened.BlockPlace(i), errors[i]); });
    CHECK(back == list);
    ObjectBlocks full([](PlainBlock&&) { return false; });   // a write that fails is told
    CHECK(full.Add(&list[8], 4) && !full.Finish());

    // lists that are not framed as expected: refused, nothing left behind
    const auto refused = [&](Bytes bad) { return !PackObjectList(bad.data(), bad.size(), packed) && packed.empty(); };
    Bytes small;
    for (int i = 0; i < 20; ++i) AddObject(small, 40, 9);
    CHECK(refused(Bytes(small.begin(), small.end() - 1)) && refused(Bytes(small.begin(), small.end() - 33)));
    for (const std::uint32_t size : {0u, 8u, 11u, 39u, 41u, 80u, 0xffffffffu}) { Bytes bad = small; Put(bad, 400, size); CHECK(refused(bad)); }
    for (const std::size_t at : {4u, 795u}) { Bytes bad = small; bad[at] ^= 1; CHECK(refused(bad)); }

    // damage: one object of two pieces between two blocks of whole ones; every byte in turn, and every cut
    Bytes whole;
    for (int i = 0; i < 150; ++i) { if (i == 70) AddObject(whole, Header::kBlockSize + 900, 0); AddObject(whole, i % 3 ? 40 : 61, 9); }
    CHECK(PackObjectList(whole.data(), whole.size(), packed) && opened.Open(packed.data(), packed.size(), UINT32_MAX, error) && opened.BlockCount() == 4);
    std::vector<std::size_t> starts;
    for (std::size_t at = 0; starts.size() < 4; at += kHeader + HeaderAt(packed, at).stored) starts.push_back(at);
    const Bytes good = packed;
    Bytes room(Header::kBlockSize);
    for (std::size_t at = 0; at < good.size(); ++at) {
        Bytes bad = good;
        bad[at] ^= static_cast<std::uint8_t>(1u << rng() % 8);
        std::uint32_t block = 3;
        while (starts[block] > at) --block;
        error.clear();
        const bool taken = opened.Open(bad.data(), bad.size(), UINT32_MAX, error) && opened.Unpack(block, room.data(), error);
        const bool inIndex = at >= good.size() - 4 * kHeader - 12;
        if (taken || error.empty() || (!inIndex && error.rfind("block " + std::to_string(block) + ":", 0) != 0)) { CHECK(!"a broken byte was taken, or its block not named"); break; }
        const Bytes cut(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(at));   // its own memory: a read past its end is seen
        if (opened.Open(cut.data(), cut.size(), UINT32_MAX, error)) { CHECK(!"a cut list was taken"); break; }
    }
    // the first and the last block change places, the index made for them
    Bytes swapped(good.begin() + static_cast<std::ptrdiff_t>(starts[3]), good.end() - 4 * kHeader - 12);
    const std::size_t last = swapped.size();
    swapped.insert(swapped.end(), good.begin() + static_cast<std::ptrdiff_t>(starts[1]), good.begin() + static_cast<std::ptrdiff_t>(starts[3]));
    swapped.insert(swapped.end(), good.begin(), good.begin() + static_cast<std::ptrdiff_t>(starts[1]));
    swapped.insert(swapped.end(), good.end() - 4 * kHeader - 12, good.end());
    Remake(swapped, {0, last, last + starts[2] - starts[1], last + starts[3] - starts[1]});
    CHECK(!UnpackObjectList(swapped.data(), swapped.size(), UINT32_MAX, out, error) && error.rfind("block 0:", 0) == 0);

    // one wrong field with every check made to fit: each is refused for what it is
    const std::uint32_t lastPlain = HeaderAt(good, starts[3]).plain;
    const struct { int block; std::size_t field; std::uint32_t value; const char* why; } wrong[] = {
        {0, offsetof(Header, packer), 2, "block 0: an unknown packer"},   // (with the kind behind it: 0)
        {1, offsetof(Header, packer), Header::kZlib, "block 2: impossible objects"},   // a next piece without a first
        {2, offsetof(Header, plain), 907, "block 1: not the start of its object"},
        {3, offsetof(Header, plain), Header::kBlockSize + 1, "block 3: an impossible size"},
        {3, offsetof(Header, plain), Header::kBlockSize, "block 3: more than its bytes can hold"},
        {3, offsetof(Header, plain), lastPlain + 1, "block 3: its contents do not unpack to their size"}};
    for (const auto& [block, field, value, why] : wrong) {
        Bytes bad = good;
        Put(bad, starts[block] + field, value);
        Remake(bad, starts);
        CHECK(!UnpackObjectList(bad.data(), bad.size(), UINT32_MAX, out, error) && error == why);
    }
    const auto exact = static_cast<std::uint32_t>(whole.size());   // the caller's limit
    CHECK(UnpackObjectList(good.data(), good.size(), exact, out, error) && out == whole);
    CHECK(!UnpackObjectList(good.data(), good.size(), exact - 1, out, error) && out.empty() && error == "block 3: the list is too long");
    Bytes longer = good;
    longer.insert(longer.end() - 4 * kHeader - 12, 5, 0);
    CHECK(!UnpackObjectList(longer.data(), longer.size(), UINT32_MAX, out, error) && error == "bytes that belong to no block");

    // invented blocks, every check made to fit: a header field, stored bytes or the sizes inside. What is taken is framed right.
    int taken = 0;
    for (int round = 0; round < 3000; ++round) {
        Bytes bad = good;
        const std::size_t at = starts[round % 40 == 0 ? 1 + rng() % 2 : rng() % 2 * 3];   // seldom the large ones: they are slow
        if (round % 3 == 0) {
            const std::uint32_t values[] = {0, 1, 2, 11, 12, rng() % 5000, Header::kBlockSize, Header::kBlockSize + 1, 0x7fffffffu, 0xffffffffu, rng()};
            Put(bad, at + rng() % 6 * 4, values[rng() % 11]);
        } else if (round % 3 == 1) {
            bad[at + kHeader + rng() % HeaderAt(good, at).stored] ^= static_cast<std::uint8_t>(1u << rng() % 8);
        } else {   // contents of its own, stored with zlib in the same room
            const Header h = HeaderAt(good, starts[0]);
            Bytes inside(h.plain - h.objects * 4), again(h.stored + 200);
            uLongf made = static_cast<uLongf>(inside.size()), stored = static_cast<uLongf>(again.size());
            CHECK(uncompress(inside.data(), &made, &good[kHeader], h.stored) == Z_OK);
            for (unsigned i = rng() % 3 + 1; i != 0; --i) inside[rng() % (h.objects * 4)] = static_cast<std::uint8_t>(rng() % 2 ? rng() % 70 : rng());
            if (compress2(again.data(), &stored, inside.data(), made, 1) != Z_OK) continue;
            again.resize(stored);
            bad.erase(bad.begin() + kHeader, bad.begin() + static_cast<std::ptrdiff_t>(starts[1]));
            bad.insert(bad.begin() + kHeader, again.begin(), again.end());
            Put(bad, offsetof(Header, stored), static_cast<std::uint32_t>(stored));
            const std::size_t moved = kHeader + stored - starts[1];
            Remake(bad, {0, starts[1] + moved, starts[2] + moved, starts[3] + moved});
        }
        if (round % 3 != 2) Remake(bad, starts);
        if (UnpackObjectList(bad.data(), bad.size(), UINT32_MAX, out, error)) { ++taken; CHECK(PackObjectList(out.data(), out.size(), packed)); }
        else CHECK(out.empty());
    }
    std::printf("%s: %d failures; %d of 3000 invented lists were whole ones\n", failures ? "FAILED" : "ok", failures, taken);
    return failures != 0;
}
