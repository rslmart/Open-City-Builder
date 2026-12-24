// sc4::StlportSort against the GOG build's own growth-list sort (0x006b5ec0 with comparator 0x006b4b50). The expected hashes
// and first indexes were printed by tools/sortcheck/gogsort.c, which runs the original's machine code on the same generated
// lists; the lists are mostly ties, so only the original's algorithm gives these orders.
#include <algorithm>
#include <limits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "sc4/StlportSort.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Item { std::int32_t x, z, style; };

struct Case {
    int n;
    std::uint32_t seed, mod;
    bool shuffle;
    std::uint32_t hash;
    std::vector<int> first;
};

void Run(const Case& c) {
    std::uint32_t seed = c.seed;
    const int rows = (c.n + 63) / 64;
    std::vector<std::vector<std::int16_t>> map(static_cast<std::size_t>(rows), std::vector<std::int16_t>(64));
    for (int i = 0; i < c.n; ++i) {
        seed = seed * 1103515245u + 12345u;
        map[static_cast<std::size_t>(i / 64)][static_cast<std::size_t>(i % 64)] = static_cast<std::int16_t>((seed >> 16) % c.mod);
    }
    std::vector<Item> items(static_cast<std::size_t>(c.n));
    for (int i = 0; i < c.n; ++i) items[static_cast<std::size_t>(i)] = Item{i / 64, i % 64, 1};
    if (c.shuffle) {
        for (int i = c.n - 1; i > 0; --i) {
            seed = seed * 1103515245u + 12345u;
            const int j = static_cast<int>((seed >> 16) % static_cast<std::uint32_t>(i + 1));
            std::swap(items[static_cast<std::size_t>(i)], items[static_cast<std::size_t>(j)]);
        }
    }
    // 0x006b4b50: a sorts before b when b's desirability is lower (signed 16 bits): highest first
    sc4::StlportSort(items.begin(), items.end(), [&map](const Item& a, const Item& b) {
        return map[static_cast<std::size_t>(b.x)][static_cast<std::size_t>(b.z)] <
               map[static_cast<std::size_t>(a.x)][static_cast<std::size_t>(a.z)];
    });
    std::uint32_t hash = 2166136261u;
    for (const Item& item : items) {
        const std::uint32_t index = static_cast<std::uint32_t>(item.x * 64 + item.z);
        for (int b = 0; b < 4; ++b) { hash ^= (index >> (8 * b)) & 0xff; hash *= 16777619u; }
    }
    bool first = true;
    for (std::size_t i = 0; i < c.first.size(); ++i)
        if (items[i].x * 64 + items[i].z != c.first[i]) first = false;
    if (hash != c.hash || !first) std::printf("case n=%d seed=%u mod=%u: hash %08x\n", c.n, c.seed, c.mod, hash);
    CHECK(hash == c.hash);
    CHECK(first);
}

// NaN keys (a damaged save's tax rates) have no order; the sort must still stay inside its range (address sanitizer) and lose nothing.
void RunNaN() {
    std::vector<float> keys(33, 1.0f);
    keys[3] = keys[13] = 0.0f;
    keys[8] = keys[16] = std::numeric_limits<float>::quiet_NaN();
    sc4::StlportSort(keys.begin(), keys.end(), [](float a, float b) { return a < b; });
    CHECK(std::count(keys.begin(), keys.end(), 0.0f) == 2 && std::count(keys.begin(), keys.end(), 1.0f) == 29);
}
}  // namespace

int main() {
    RunNaN();
    const Case cases[] = {
        {40, 7, 3, false, 0x4208a235u, {21, 1, 2, 20, 4, 23, 37, 7, 8, 10, 17, 12, 25, 27, 24, 26, 28, 29, 30, 31, 32, 33, 19, 16}},
        {200, 11, 4, false, 0x9bc44d95u, {30, 100, 99, 97, 180, 37, 95, 94, 174, 42, 44, 46, 47, 171, 139, 51, 169, 83, 166, 163, 78, 156, 76, 155}},
        {2000, 99, 5, false, 0x7182fc21u, {1465, 1463, 1458, 523, 1448, 1446, 533, 1439, 539, 541, 545, 1430, 548, 551, 1425, 1423, 557, 472, 1512, 1511, 478, 480, 1503, 1501}},
        {5000, 3, 2, false, 0xa4ecbe35u, {2781, 2782, 2784, 2785, 2786, 2789, 2790, 2791, 2796, 2798, 2801, 2802, 2803, 2804, 2805, 2806, 2810, 2811, 2812, 2813, 2815, 2817, 2820, 2822}},
        {300, 5, 1000, true, 0xf9e5d3f1u, {120, 40, 90, 79, 15, 62, 162, 147, 275, 189, 296, 41, 161, 260, 190, 251, 4, 261, 98, 249, 186, 254, 192, 97}},
        {2000, 42, 3, true, 0x0a66e855u, {1498, 1567, 1285, 1258, 1647, 1322, 1917, 18, 804, 841, 1619, 1897, 1621, 1756, 1004, 667, 235, 177, 72, 912, 1947, 1741, 509, 571}},
    };
    for (const Case& c : cases) Run(c);
    if (failures == 0) std::printf("sc4_stlportsort: all passed\n");
    return failures == 0 ? 0 : 1;
}
