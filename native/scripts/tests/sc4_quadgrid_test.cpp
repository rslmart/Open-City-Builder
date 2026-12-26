#include <algorithm>
#include <cstdio>
#include <vector>

#include "jobs/ParallelRunner.h"
#include "sc4/QuadGrid.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
int g_deleted = 0;
struct Elem : SC4GridElement { ~Elem() override { ++g_deleted; } };

// Refill (built-in mod "simthread"): a grid whose elements all got other cells is as a fresh one they are added to in that order, made by one
// thread and by several, and says which quadrants have or had an element.
void Refill() {
    constexpr int kSide = 64, kCount = 3000;
    struct Cells { int x0, z0, x1, z1; };
    std::uint32_t seed = 5;
    const auto random = [&seed](int n) { seed = seed * 1664525u + 1013904223u; return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(n)); };
    std::vector<Cells> before, after;
    for (int i = 0; i < kCount; ++i)   // most in one corner, so lists are long; some reach over the grid's edge or far over the parts' ends
        for (std::vector<Cells>* cells : {&before, &after}) {
            const int far = random(10) == 0 ? kSide : cells == &before ? 24 : 40, wide = random(8) == 0 ? 12 : 2;
            const int x = random(far) - 1, z = random(far) - 1;
            cells->push_back({x, z, std::max(x + random(wide), 0), std::max(z + random(wide), 0)});
        }
    const auto flagsOf = [](const SC4GridElement& element) -> std::uint32_t { return element.flags; };
    const auto fill = [&](SC4QuadGrid& grid, const std::vector<Cells>& cells) {
        std::vector<SC4GridElement*> elements;
        for (int i = 0; i < kCount; ++i) {
            const Cells& at = cells[static_cast<std::size_t>(i)];
            auto* element = new Elem();
            element->x0 = at.x0, element->z0 = at.z0, element->x1 = at.x1, element->z1 = at.z1;
            element->flags = static_cast<std::uint16_t>(1u << (i % 11));
            CHECK(grid.AddElement(element, element->flags));
            elements.push_back(element);
        }
        return elements;
    };
    SC4QuadGrid fresh(kSide, 1.0f);
    const std::vector<SC4GridElement*> wanted = fill(fresh, after);
    jobs::JobSystem pool(4);
    static int passes;
    static jobs::ParallelRunner runner;
    for (const bool several : {false, true}) {
        SC4QuadGrid grid(kSide, 1.0f);
        const std::vector<SC4GridElement*> elements = fill(grid, before);
        std::vector<std::uint32_t> told, expected;
        for (int x = 0; x < kSide; ++x)
            for (int z = 0; z < kSide; ++z) {
                SC4QuadGridQuadrant& q = grid.Quadrant(x, z);
                if (!q.elements.empty() || !fresh.Quadrant(x, z).elements.empty()) expected.push_back(static_cast<std::uint32_t>(x * kSide + z));
                q.changed = 0;
            }
        for (std::size_t i = 0; i < elements.size(); ++i)
            elements[i]->x0 = after[i].x0, elements[i]->z0 = after[i].z0, elements[i]->x1 = after[i].x1, elements[i]->z1 = after[i].z1;
        grid.Quadrant(3, 3).changed = 2;   // was told before
        grid.changes = &told;
        jobs::SetParallelPool(several ? &pool : nullptr);
        if (several) {
            runner = jobs::ParallelRunnerSlot();
            jobs::SetParallelRunner([](std::size_t chunks, void (*run)(void*, std::size_t), void* context) { ++passes; runner(chunks, run, context); });
        }
        passes = 0;
        grid.Refill(elements.data(), kCount, flagsOf);
        CHECK(passes == (several ? 2 : 0));
        jobs::SetParallelPool(nullptr);
        bool same = true;
        for (int x = 0; x < kSide; ++x)
            for (int z = 0; z < kSide; ++z) {
                const SC4QuadGridQuadrant &q = grid.Quadrant(x, z), &other = fresh.Quadrant(x, z);
                same = same && q.flags == other.flags && q.elements.size() == other.elements.size();
                for (std::size_t i = 0; same && i < q.elements.size(); ++i)   // the same place in the order
                    same = elements[static_cast<std::size_t>(std::find(wanted.begin(), wanted.end(), other.elements[i]) - wanted.begin())] == q.elements[i];
            }
        CHECK(same);
        for (std::size_t i = 0; i < elements.size(); ++i) same = same && elements[i]->refCount == wanted[i]->refCount;
        CHECK(same);
        for (const std::uint32_t at : expected) same = same && grid.Quadrant(static_cast<int>(at / kSide), static_cast<int>(at % kSide)).changed == 3;
        CHECK(same);
        std::erase(expected, 3u * kSide + 3u);
        CHECK(told == expected && expected.size() > 500 && expected.size() < kSide * kSide);
    }
    pool.WaitIdle();
}
}  // namespace

int main() {
    SC4QuadGrid grid(64.0f, 16.0f);
    CHECK(grid.Dimension() == 4 && grid.ElementCount() == 0 && grid.CellSize() == 16.0f);
    auto* a = new Elem();
    grid.SetGridRectForElement({0, 0, 32, 16}, a);
    // 32 / 16 - 0.5 = 1.5 rounds to even 2; 16 / 16 - 0.5 = 0.5 rounds to 0; 0 / 16 - 0.5 = -0.5 rounds to 0
    CHECK(a->x0 == 0 && a->z0 == 0 && a->x1 == 2 && a->z1 == 0);
    CHECK(grid.AddElement(a, 0x5) && grid.ElementCount() == 1 && a->refCount == 3);
    CHECK(grid.Quadrant(0, 0).flags == 5 && grid.Quadrant(1, 0).flags == 5 && grid.Quadrant(3, 0).flags == 0);
    SC4GridElement* all[8]; int cap = 8;
    grid.GetAllElements(all, cap);
    CHECK(cap == 1 && all[0] == a && (a->flags & 0x4000) == 0);   // listed once although in three quadrants
    cap = 16;
    SC4QuadGridQuadrant* quads[16];
    grid.GetQuadrantsOfScreenRect({0, 0, 40, 40}, quads, cap);
    CHECK(cap == 9 && quads[0] == &grid.Quadrant(0, 0) && quads[3] == &grid.Quadrant(1, 0));   // cells 0..2 on both axes, x-major
    int x0, z0, x1, z1;
    grid.GetQuadrantsOfScreenRect({-100, -100, 1000, 1000}, x0, z0, x1, z1);
    CHECK(x0 == 0 && z0 == 0 && x1 == 3 && z1 == 3);
    grid.SetQuadrantFlagsForElement(a, 0x10);
    CHECK(grid.Quadrant(2, 0).flags == 0x15 && grid.Quadrant(3, 0).flags == 0);
    // move: new rect covers one quadrant -> two quadrants drop the element
    CHECK(grid.MoveElement(a, {16, 32, 16, 32}, 0x2) && a->x1 == 0 && a->z0 == 2 && a->refCount == 1);
    CHECK(grid.MoveElement(a, {16, 32, 16, 32}, 0x2));   // unchanged rectangle: nothing happens
    CHECK(grid.Quadrant(0, 2).elements.size() == 1 && grid.Quadrant(1, 0).elements.empty());
    CHECK(grid.RemoveElement(a) && grid.ElementCount() == 0 && g_deleted == 1);   // the last quadrant lets go -> deleted
    auto* b = new Elem();
    b->x0 = 9; b->x1 = 9; b->z0 = 0; b->z1 = 0;   // entirely outside the grid
    CHECK(!grid.AddElement(b, 1));
    delete b;
    auto* c = new Elem();
    c->x0 = -3; c->z0 = -3; c->x1 = 100; c->z1 = 100;   // clamped to the whole grid
    CHECK(grid.AddElement(c, 0x40) && c->refCount == 16 && grid.Quadrant(3, 3).flags == 0x40);
    grid.RemoveAllElements();
    CHECK(g_deleted == 3 && grid.Quadrant(0, 0).elements.empty());
    Refill();
    std::printf(failures ? "FAILED\n" : "sc4_quadgrid ok\n");
    return failures != 0;
}
