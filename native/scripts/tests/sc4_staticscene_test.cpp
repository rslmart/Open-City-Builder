// The static view's scene (sc4/StaticScene.h, render/scene/StaticDrawing.h) with the city and the drawing on two threads: a real quad
// grid whose elements come, go, move and change while the reader takes packets, also through a new city and a reader that stands still.
// Each packet's walk is the grid's own. Run it with SAN=thread too. With the argument "big": what a 512 city costs.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "sc4/StaticScene.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct City {
    City(int quadrants, cStaticScene& s) : side(static_cast<float>(quadrants)), scene(s), grid(std::make_unique<SC4QuadGrid>(side, 1.0f)) {}
    float side;
    cStaticScene& scene;
    std::unique_ptr<SC4QuadGrid> grid;
    std::vector<SC43DGridElement*> elements;
    std::uint32_t seed = 1;

    std::uint32_t Random(std::uint32_t n) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % n;
    }
    static void Place(SC43DGridElement& e, int x, int z, int wide) {   // its box tells where it is
        e.x0 = x; e.z0 = z; e.x1 = x + wide; e.z1 = z + wide;
        e.boundsMinX = static_cast<float>(x); e.boundsMinZ = static_cast<float>(z);
        e.boundsMaxX = static_cast<float>(x + wide); e.boundsMaxZ = static_cast<float>(z + wide);
    }
    void Add(int x, int z, int wide) {
        auto* e = new SC43DGridElement;
        e->flags = 0x8;
        Place(*e, x, z, wide);
        grid->AddElement(e, 0);
        elements.push_back(e);
    }
    void Remove(std::size_t i) {
        scene.Gone(std::exchange(elements[i]->thing, 0u));
        grid->RemoveElement(elements[i]);
        elements[i] = elements.back();
        elements.pop_back();
    }
    void Step() {
        const auto n = static_cast<std::uint32_t>(side);
        const std::uint32_t kind = Random(10);
        if (elements.size() < 200 || kind < 3) return Add(static_cast<int>(Random(n - 2)), static_cast<int>(Random(n - 2)), static_cast<int>(Random(3)));
        const std::size_t i = Random(static_cast<std::uint32_t>(elements.size()));
        SC43DGridElement& e = *elements[i];
        if (kind < 6) return Remove(i);
        if (kind < 8) {   // in the static view or not
            e.flags ^= 0x8;
            return grid->SetQuadrantFlagsForElement(&e, 0);
        }
        ++e.refCount;
        grid->RemoveElement(&e);
        Place(e, static_cast<int>(Random(n - 2)), static_cast<int>(Random(n - 2)), static_cast<int>(Random(3)));
        scene.Moved(e);
        grid->AddElement(&e, 0);
        --e.refCount;
    }
    // Every static element of every quadrant once, in the original's order: the boxes as numbers.
    std::vector<cS3DBoundingBox> Walk() const {
        std::vector<cS3DBoundingBox> out;
        for (int x = 0; x < grid->Dimension(); ++x)
            for (int z = 0; z < grid->Dimension(); ++z)
                for (const SC4GridElement* base : grid->Quadrant(x, z).elements) {
                    const auto& e = static_cast<const SC43DGridElement&>(*base);
                    if ((e.flags & 0x8) != 0 && x == e.x0 && z == e.z0) out.push_back(e.Box());
                }
        return out;
    }
};

std::vector<cS3DBoundingBox> Read(scene::StaticDrawing& drawing) {
    std::vector<cS3DBoundingBox> out;
    const int last = static_cast<int>(drawing.link.Current().body.dimension) - 1;
    drawing.Walk(0, 0, last, last, [&](std::uint32_t, const cS3DBoundingBox& box) { out.push_back(box); });
    return out;
}
bool Same(const std::vector<cS3DBoundingBox>& a, const std::vector<cS3DBoundingBox>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0);
}

void Threads() {
    auto owned = std::make_unique<cStaticScene>();
    cStaticScene& scene = *owned;
    City city(16, scene);
    std::mutex lock;
    std::map<int, std::vector<cS3DBoundingBox>> expected;   // by picture
    std::atomic<bool> stop{false}, still{false}, stands{false};
    int compared = 0;
    std::uint64_t reported = 0, redraws = 0;
    std::thread reader([&] {
        while (!stop) {
            stands = still.load();
            if (stands || !scene.drawing.Acquire()) {
                std::this_thread::yield();
                continue;
            }
            const std::vector<cS3DBoundingBox> now = Read(scene.drawing);
            const int picture = scene.drawing.redraws.back().frame;   // each picture reports one
            redraws += scene.drawing.redraws.size();
            scene.drawing.redraws.clear();
            const std::lock_guard<std::mutex> hold(lock);
            CHECK(Same(now, expected[picture]));
            expected.erase(expected.begin(), expected.upper_bound(picture));
            ++compared;
        }
    });
    std::size_t most = 0;
    int held = 0;
    const auto stand = [&](bool now) {
        still = now;
        while (stands != now) std::this_thread::yield();
    };
    constexpr int kPictures = 9000;
    for (int picture = 0; picture < kPictures; ++picture) {
        for (std::uint32_t n = city.Random(6); n > 0; --n) city.Step();
        if (picture == 3000) stand(true);    // it stands still: what waits stays under the limit and one picture's
        if (picture == 7000) stand(false);
        if (picture == 8000) {               // another city's scene, over things that are still there
            stand(true);
            redraws += scene.drawing.redraws.size();
            while (scene.drawing.Acquire()) redraws += std::exchange(scene.drawing.redraws, {}).size();
            CHECK(scene.Count() > 100);
            reported = redraws;              // those that never went out are gone with the epoch
            scene.BeginEpoch();
            CHECK(scene.Count() == 0 && Read(scene.drawing).empty());
            stand(false);
        }
        scene::Redraw redraw;
        redraw.frame = picture;
        scene.Redraw(redraw);
        ++reported;
        const std::vector<cS3DBoundingBox> now = city.Walk();
        {
            const std::lock_guard<std::mutex> hold(lock);
            if (scene.Extract(*city.grid)) expected[picture] = now;
            else ++held;
        }
        most = std::max(most, scene.drawing.link.WaitingBytes());
        if (picture % 8 == 0) std::this_thread::yield();
    }
    while (scene.drawing.link.WaitingBytes() != 0) std::this_thread::yield();
    stop = true;
    reader.join();
    CHECK(compared > 50 && held > 100 && most < (9u << 20));
    CHECK(redraws == reported);   // none lost, none twice
    std::printf("staticscene: %d packets compared, %d held back, at most %zu bytes waited\n", compared, held, most);
    owned.reset();   // before the elements
}

// 520,000 ground textures (95 % of a 512 city's things), each in 2.6 quadrants of 512 x 512.
void Big() {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    auto owned = std::make_unique<cStaticScene>();
    cStaticScene& scene = *owned;
    City city(512, scene);
    std::size_t entries = 0;
    for (int i = 0; i < 520000; ++i) {
        const int x = static_cast<int>(city.Random(511)), z = static_cast<int>(city.Random(511));
        auto* e = new SC43DGridElement;
        e->flags = 0x8;
        City::Place(*e, x, z, 0);
        e->x1 += city.Random(100) < 61;
        e->z1 += city.Random(100) < 61;
        entries += static_cast<std::size_t>((e->x1 - e->x0 + 1) * (e->z1 - e->z0 + 1));
        city.grid->AddElement(e, 0);
        city.elements.push_back(e);
    }
    const auto sync = [&](const char* what) {
        const std::uint64_t before = scene.sent.bytes;
        auto from = Clock::now();
        CHECK(scene.Extract(*city.grid));
        const double extract = ms(from);
        from = Clock::now();
        CHECK(scene.drawing.Acquire());
        std::printf("%-24s extract %8.3f ms, read %8.3f ms, %.2f MB\n", what, extract, ms(from), static_cast<double>(scene.sent.bytes - before) / 1e6);
    };
    sync("first load");
    const double n = static_cast<double>(city.elements.size());
    std::printf("per thing: %.1f bytes sent, %.1f on the city's side, %.2f quadrants\n", static_cast<double>(scene.sent.bytes) / n,
                static_cast<double>(sizeof(void*)) + 24.0 / scene::kThingsPerPage, static_cast<double>(entries) / n);
    scene.AllLists();
    for (SC43DGridElement* e : city.elements) e->flags ^= 0x8;   // as another zoom, twice: all lists go, all come
    sync("all lists go");
    scene.AllLists();
    for (SC43DGridElement* e : city.elements) e->flags ^= 0x8;
    sync("all lists come");
    scene.AllLists();
    const auto from = Clock::now();
    scene.Extract(*city.grid);
    std::printf("%-24s extract %8.3f ms\n", "all lists, unchanged", ms(from));
    scene.drawing.Acquire();
    city.Remove(1000);
    sync("one thing goes");
    for (int i = 0; i < 1000; ++i) city.Remove(city.Random(static_cast<std::uint32_t>(city.elements.size())));
    sync("1000 things go");
    owned.reset();
}
}  // namespace

int main(int argc, char** argv) {
    platform::MarkMainThread();
    if (argc > 1 && std::strcmp(argv[1], "big") == 0) Big();
    else Threads();
    if (failures == 0) std::printf("sc4_staticscene: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
