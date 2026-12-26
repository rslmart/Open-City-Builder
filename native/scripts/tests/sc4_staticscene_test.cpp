// The static view's scene (sc4/StaticScene.h, render/scene/StaticDrawing.h) with the city and the drawing on two threads: a real quad
// grid whose elements come, go, move and change while the reader takes packets, also through a new city and a reader that stands still.
// Each packet's walk is the grid's own. Run it with SAN=thread too. With the argument "big": what a 512 city costs.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <unistd.h>

#include "sc4/SceneMemory.h"
#include "sc4/StaticScene.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
// A thing that draws its height: a ground texture's record or a plain model's.
struct Look final : s3d::cS3DModelInstanceBasic, IKeptDraw {
    bool cell = false;
    float height = 0.0f;
    std::uint32_t changes = 0;
    void GetWorldBounds(cS3DBoundingBox& out) override { out = {}; }
    void GetTransform(cS3DTransform& out) override { out = {}; out.translation[1] = height; }
    void GetSortValue(std::uint32_t& out) const override { out = 0; }
    bool kept = false;   // neither: its draw is written down
    int Draw(SC4DrawContext*, bool) override { return 1; }
    bool AddDrawState(const SC4DrawContext&, DrawState&) override { return true; }
};
struct Models final : IMoverModels {
    s3d::cS3DMeshAndMaterial records;   // all have the same: one shape
    int out = 0;
    const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) override { return dynamic_cast<Look*>(model)->kept ? nullptr : &records; }
    scene::MoverResource* Take(s3d::cIS3DModelInstance*, const s3d::cS3DMeshAndMaterial&) override { ++out; return new scene::MoverResource; }
    void Free(scene::MoverResource* r) override { --out; delete r; }
    bool IsSprite(s3d::cIS3DModelInstance*) override { return false; }
    bool ReadSprite(s3d::cIS3DModelInstance*, SC4DrawContext&, bool, scene::Sprite&) override { return false; }
    bool IsCell(s3d::cIS3DModelInstance* model) override { return dynamic_cast<Look*>(model)->cell; }
    bool ReadCell(s3d::cIS3DModelInstance* model, bool again, std::uint32_t& told, bool, scene::GroundCell& out) override {
        const Look& look = *dynamic_cast<Look*>(model);
        if (again && told == look.changes) return false;
        told = look.changes;
        out.present = true;
        out.altitude = look.height;
        return true;
    }
    void ReadyCell(scene::GroundCell& cell, int) override { cell.ready.texture = 900; }
} models;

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
    SC43DGridElement* Add(int x, int z, int wide) {
        auto* e = new SC43DGridElement;
        e->flags = 0x8;
        Place(*e, x, z, wide);
        grid->AddElement(e, 0);
        elements.push_back(e);
        auto* look = new Look;
        look->cell = Random(2) == 0;
        e->model = look;
        Raise(*e);
        return e;
    }
    void Raise(SC43DGridElement& e) {   // another height, in its box and in its look
        auto& look = *dynamic_cast<Look*>(e.model);
        ++look.changes;
        look.height = e.boundsMaxY = -1.0f - static_cast<float>(Random(1000));
        scene.Moved(e);
    }
    void Remove(std::size_t i) {
        delete dynamic_cast<Look*>(std::exchange(elements[i]->model, nullptr));
        scene.Gone(std::exchange(elements[i]->thing, 0u));
        grid->RemoveElement(elements[i]);
        elements[i] = elements.back();
        elements.pop_back();
    }
    void Step() {
        const auto n = static_cast<std::uint32_t>(side);
        const std::uint32_t kind = Random(10);
        if (elements.size() < 200 || kind < 3) {
            Add(static_cast<int>(Random(n - 2)), static_cast<int>(Random(n - 2)), static_cast<int>(Random(3)));
            return;
        }
        const std::size_t i = 1 + Random(static_cast<std::uint32_t>(elements.size()) - 1);   // the first one stays
        SC43DGridElement& e = *elements[i];
        if (kind < 6) return Remove(i);
        if (kind < 8) {   // in the static view or not
            e.flags ^= 0x8;
            return grid->SetQuadrantFlagsForElement(&e, 0);
        }
        ++e.refCount;
        grid->RemoveElement(&e);
        Place(e, static_cast<int>(Random(n - 2)), static_cast<int>(Random(n - 2)), static_cast<int>(Random(3)));
        Raise(e);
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

long records = 0, wrongRecords = 0;   // the reader's
std::vector<cS3DBoundingBox> Read(scene::StaticDrawing& drawing) {
    std::vector<cS3DBoundingBox> out;
    const int last = static_cast<int>(drawing.link.Current().body.dimension) - 1;
    drawing.Walk(0, 0, last, last, [&](std::uint32_t thing, const cS3DBoundingBox& box) {
        out.push_back(box);
        const scene::GroundCell* cell = drawing.Cell(thing);
        const scene::StaticModel* model = drawing.Model(thing);
        if (box.max[1] >= 0.0f) return;   // the clock: it has none
        if (!cell && !model) ++wrongRecords;
        else if (!(cell ? !model && cell->altitude == box.max[1] : model->shape->records && model->transform.translation[1] == box.max[1])) ++wrongRecords;
        ++records;
    });
    return out;
}
bool Same(const std::vector<cS3DBoundingBox>& a, const std::vector<cS3DBoundingBox>& b) {
    return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof a[0]) == 0);
}

void Threads() {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(16, scene);
    std::mutex lock;
    std::map<int, std::vector<cS3DBoundingBox>> expected;   // by picture
    std::atomic<bool> stop{false}, still{false}, stands{false};
    int compared = 0;
    SC43DGridElement* const clock = city.Add(3, 3, 0);
    delete dynamic_cast<Look*>(std::exchange(clock->model, nullptr));   // its height is the picture's number
    std::thread reader([&] {
        while (!stop) {
            stands = still.load();
            if (stands || !scene.drawing.Acquire()) {
                std::this_thread::yield();
                continue;
            }
            const std::vector<cS3DBoundingBox> now = Read(scene.drawing);
            int picture = -1;
            for (const cS3DBoundingBox& box : now) picture = std::max(picture, static_cast<int>(box.max[1]));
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
            CHECK(scene.Count() > 100);
            scene.BeginEpoch();
            CHECK(scene.Count() == 0 && Read(scene.drawing).empty());
            stand(false);
        }
        clock->boundsMaxY = static_cast<float>(picture);
        scene.Moved(*clock);
        const std::vector<cS3DBoundingBox> now = city.Walk();
        {
            const std::lock_guard<std::mutex> hold(lock);
            if (scene.Extract(*city.grid, nullptr, false)) expected[picture] = now;
            else ++held;
        }
        most = std::max(most, scene.drawing.link.WaitingBytes());
        if (picture % 8 == 0) std::this_thread::yield();
    }
    while (scene.drawing.link.WaitingBytes() != 0) std::this_thread::yield();
    stop = true;
    reader.join();
    CHECK(compared > 50 && held > 100 && most < (9u << 20));
    std::printf("staticscene: %d packets compared, %d held back, at most %zu bytes waited\n", compared, held, most);
    CHECK(records > 1000 && wrongRecords == 0 && scene.sent.shapes < 10);
    owned.reset();   // before the elements
    CHECK(models.out == 0);
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// A camera turn takes so many models out between two pictures that the removals alone are more than may wait: the next packet goes all the
// same, and nothing in its lists is gone.
void ManyGo() {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(64, scene);
    for (int i = 0; i < 270000; ++i) dynamic_cast<Look*>(city.Add(i % 64, i / 64 % 64, 0)->model)->cell = false;
    CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire() && scene.Count() == 270000);
    while (city.elements.size() > 500) city.Remove(city.elements.size() - 1);
    CHECK(scene.drawing.link.WaitingBytes() > (8u << 20));
    for (const bool turned : {false, true}) {
        if (turned) scene.AllLists();
        CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire());
        CHECK(Same(Read(scene.drawing), city.Walk()));
        int gone = 0;
        scene.drawing.Walk(0, 0, 63, 63, [&](std::uint32_t thing, const cS3DBoundingBox&) { gone += scene.Model(thing) == nullptr; });
        CHECK(gone == 0);
    }
    owned.reset();
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// Everything changes at once, as the kept draws do at another zoom: what is replaced is freed with the packet, not with the next change.
void Replaced() {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(64, scene);
    for (int i = 0; i < 2000; ++i) city.Add(i % 64, i / 64, 0);
    CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire());
    scene.FreeReplaced();
    const std::size_t once = scene.drawing.link.KeptBytes();
    for (SC43DGridElement* e : city.elements) city.Raise(*e);
    CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire());
    CHECK(once > 200000 && scene.drawing.link.KeptBytes() > once * 3 / 2);
    scene.FreeReplaced();
    CHECK(scene.drawing.link.KeptBytes() == once && Same(Read(scene.drawing), city.Walk()) && wrongRecords == 0);
    owned.reset();
    CHECK(models.out == 0);
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

std::vector<std::string> Lines(const std::string& log) {
    std::vector<std::string> lines;
    platform::PerfLogWrite();
    std::ifstream in(log);
    for (std::string line; std::getline(in, line);)
        if (line.find("scene memory:") != std::string::npos) lines.push_back(line);
    return lines;
}
template <class T>
std::size_t Grown(std::size_t entries) {   // what a list of this many holds that grew one at a time
    std::vector<T> list;
    for (std::size_t i = 0; i < entries; ++i) list.push_back({});
    return list.capacity() * sizeof(T);
}
// The line's `static` is what the resources hold, their lists' spare room too, counted here from the things there are.
void Held(const std::string& log) {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    cMoverScene movers(models);
    City city(64, scene);
    for (int i = 0; i < 100; ++i) city.Add(i % 64, i / 64, 0);
    for (int i = 0; i < 100; ++i) {   // 60 ground textures, 40 kept draws
        auto& look = *dynamic_cast<Look*>(city.elements[i]->model);
        look.cell = i < 60;
        look.kept = i >= 60;
    }
    SC4DrawContext recorder;
    auto redraws = std::make_unique<scene::StaticRedraws>();
    redraws->places.reserve(50);
    redraws->places.resize(3);
    CHECK(scene.Extract(*city.grid, nullptr, false, &recorder, false, std::move(redraws)) && scene.drawing.Acquire());
    const std::size_t calls = 40 * (sizeof(scene::StaticCalls) + Grown<scene::DrawTape<SC4DrawContext>::Range>(1));
    const std::size_t batch = sizeof(scene::StaticCells) + 100 * sizeof(std::pair<std::uint32_t, scene::GroundCell>);   // reserved for all that changed
    const std::size_t held = 2 * sizeof(scene::StaticPage) + 100 * (sizeof(scene::StaticQuadrant) + sizeof(std::uint32_t)) + calls + batch +
                             sizeof(scene::StaticRedraws) + 50 * sizeof(scene::StaticRedraw);
    sc4::SceneMemory memory;
    memory.CountCity(movers, scene, nullptr, 0);
    memory.Note(movers, scene, nullptr);
    const auto lines = Lines(log);
    CHECK(!lines.empty() && lines.back().find(" static " + std::to_string(held) + " ") != std::string::npos);
    owned.reset();
    CHECK(models.out == 0);
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// The texture that a step made ready for a ground texture is named while the packet that brings it is on its way (app/TextureHold.h).
void Ready() {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(4, scene);
    dynamic_cast<Look*>(city.Add(0, 0, 0)->model)->cell = true;
    SC4DrawContext recorder;
    CHECK(scene.Extract(*city.grid, nullptr, false, &recorder, true) && scene::TextureUses::Named(900));
    CHECK(scene.drawing.Acquire());
    scene.FreeReplaced();
    CHECK(!scene::TextureUses::Named(900));
    owned.reset();
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// The ground textures of a whole city come in records of a bounded size, so that they are freed in pieces too.
void Pieces() {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(64, scene);
    for (int i = 0; i < 10000; ++i) dynamic_cast<Look*>(city.Add(i % 64, i / 64 % 64, 0)->model)->cell = true;
    CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire() && scene.sent.cells == 10000);
    std::size_t kept = scene.drawing.link.KeptBytes(), largest = 0;
    int pieces = 0;
    for (bool done = false; !done; ++pieces) {
        int most = 1;
        done = scene.FreeReplaced([&] { return most-- > 0; });
        largest = std::max(largest, kept - scene.drawing.link.KeptBytes());
        kept = scene.drawing.link.KeptBytes();
    }
    CHECK(pieces >= 3 && largest > 0 && largest <= sizeof(scene::StaticCells) + 4096 * sizeof(std::pair<std::uint32_t, scene::GroundCell>));
    CHECK(Same(Read(scene.drawing), city.Walk()) && wrongRecords == 0);
    owned.reset();
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// The tables by a thing's number grow a page at a time: an entry stays where it is, and the count is of whole pages.
void Paged() {
    constexpr std::size_t kPage = scene::PagedTable<std::uint64_t>::kPage;
    scene::PagedTable<std::uint64_t> table;
    table.grow(1);
    const std::uint64_t* first = &table[0];
    CHECK(table.size() == 1 && table[0] == 0);
    table[0] = 5;
    table.grow(3 * kPage + 1);
    table.grow(2);   // never smaller
    CHECK(table.size() == 3 * kPage + 1 && &table[0] == first && table[0] == 5 && table[3 * kPage] == 0);
    CHECK(table.Bytes() >= 4 * kPage * 8 && table.Bytes() < 4 * kPage * 8 + 128);
    table.clear();
    CHECK(table.size() == 0 && table.Bytes() < kPage);
    table.grow(1);
    CHECK(table[0] == 0);

    // The city's table of things and the drawing's of ground textures are such tables.
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    City city(64, scene);
    const auto add = [&](int count) {
        for (int i = 0; i < count; ++i) dynamic_cast<Look*>(city.Add(i % 64, i / 64 % 64, 0)->model)->cell = true;
        CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire());
        scene.FreeReplaced();
    };
    add(100);
    const scene::GroundCell* cell = scene.drawing.Cell(0);
    CHECK(cell && scene.TableBytes() >= kPage * 32 && scene.drawing.TableBytes() >= kPage * sizeof(scene::GroundCell));
    add(3 * static_cast<int>(kPage));
    CHECK(scene.drawing.Cell(0) == cell && scene.drawing.TableBytes() >= 4 * kPage * sizeof(scene::GroundCell));
    CHECK(Same(Read(scene.drawing), city.Walk()) && wrongRecords == 0);
    owned.reset();
    for (SC43DGridElement* e : city.elements) {
        CHECK(e->thing == 0);
        delete dynamic_cast<Look*>(e->model);
    }
}

// The performance log's line: each side's own figures, and one a second at most while the city goes on.
void Memory(const std::string& log) {
    auto owned = std::make_unique<cStaticScene>(models);
    cStaticScene& scene = *owned;
    cMoverScene movers(models);
    City city(64, scene);
    sc4::SceneMemory memory;
    while (city.elements.size() < 1000) city.Step();
    CHECK(scene.Extract(*city.grid, nullptr, false) && scene.drawing.Acquire());
    const auto read = [&log] { return Lines(log); };
    const double start = platform::PerfNowMs();
    memory.CountCity(movers, scene, nullptr, 7);
    memory.Note(movers, scene, nullptr);
    char wanted[128];
    std::snprintf(wanted, sizeof wanted, " static %zu statictables %zu things %zu ", scene.drawing.link.KeptBytes(), scene.TableBytes() + scene.drawing.TableBytes(), scene.Count());
    CHECK(scene.drawing.link.KeptBytes() > 100000 && read().size() == 1 && read()[0].find(wanted) != std::string::npos && read()[0].ends_with(" effects 7"));
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop) {
            scene.drawing.Acquire();
            memory.Note(movers, scene, nullptr);
            std::this_thread::yield();
        }
    });
    while (platform::PerfNowMs() - start < 1100.0) {
        for (int n = 0; n < 20; ++n) city.Step();
        scene.Extract(*city.grid, nullptr, false);
        memory.CountCity(movers, scene, nullptr, 7);
    }
    stop = true;
    reader.join();
    CHECK(static_cast<double>(read().size()) <= 1.0 + (platform::PerfNowMs() - start) / 1000.0);
    std::printf("%s\n", read().back().c_str());
    // The allocator's numbers only when asked for.
    CHECK(read().back().find(" heap") == std::string::npos);
    setenv("SC4_PERFMEM", "1", 1);
    sc4::SceneMemory asked, without;
    asked.Note(movers, scene, nullptr);
    CHECK(read().back().find(" heap ") != std::string::npos && read().back().find(" heapheld ") != std::string::npos);
    without.NoteAllocator();   // the mod off: these numbers alone
    CHECK(read().back().find("scene memory: heap ") != std::string::npos);
    unsetenv("SC4_PERFMEM");
    const std::size_t noted = read().size();
    sc4::SceneMemory silent;
    silent.NoteAllocator();   // and nothing unasked
    CHECK(read().size() == noted);
    owned.reset();
    for (SC43DGridElement* e : city.elements) delete dynamic_cast<Look*>(e->model);
}

// 520,000 ground textures (95 % of a 512 city's things), each in 2.6 quadrants of 512 x 512.
void Big() {
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from) { return std::chrono::duration<double, std::milli>(Clock::now() - from).count(); };
    auto owned = std::make_unique<cStaticScene>(models);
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
        auto* look = new Look;
        look->cell = i % 20 != 0;
        e->model = look;
    }
    const auto sync = [&](const char* what) {
        const std::uint64_t before = scene.sent.bytes;
        auto from = Clock::now();
        CHECK(scene.Extract(*city.grid, nullptr, false));
        const double extract = ms(from);
        from = Clock::now();
        CHECK(scene.drawing.Acquire());
        std::printf("%-24s extract %8.3f ms, read %8.3f ms, %.2f MB\n", what, extract, ms(from), static_cast<double>(scene.sent.bytes - before) / 1e6);
    };
    sync("first load");
    const double n = static_cast<double>(city.elements.size());
    std::printf("per thing: %.1f bytes sent, %.1f on the city's side, %.2f quadrants\n", static_cast<double>(scene.sent.bytes) / n,
                32.0 + 24.0 / scene::kThingsPerPage, static_cast<double>(entries) / n);
    scene.AllLists();
    for (SC43DGridElement* e : city.elements) e->flags ^= 0x8;   // as another zoom, twice: all lists go, all come
    sync("all lists go");
    scene.AllLists();
    for (SC43DGridElement* e : city.elements) e->flags ^= 0x8;
    sync("all lists come");
    scene.AllLists();
    const auto from = Clock::now();
    scene.Extract(*city.grid, nullptr, false);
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
    const std::filesystem::path log = std::filesystem::temp_directory_path() / ("sc4_staticscene_" + std::to_string(getpid()) + ".log");
    setenv("SC4_PERFLOG", log.c_str(), 1);
    unsetenv("SC4_PERFMEM");
    platform::MarkMainThread();
    if (argc > 1 && std::strcmp(argv[1], "big") == 0) Big();
    else {
        Threads();
        ManyGo();
        Replaced();
        Memory(log);
        Held(log);
        Pieces();
    Paged();
        Ready();
    }
    std::filesystem::remove(log);
    if (failures == 0) std::printf("sc4_staticscene: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
