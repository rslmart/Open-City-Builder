// The static view that stays on the card (render/scene/CityBase.h, built-in mod "modernbase") over a real quad grid and its scene (sc4/StaticScene.h), with
// and without the records of the mod "simthread": things come, go, move and change, and what the base draws is always what a whole new walk of the grid
// draws, in its order. Then each reason by itself: what it makes stale, and that no more than that is written down again.
#include <algorithm>
#include <cstdio>
#include <functional>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

#include "render/scene/CityBase.h"
#include "sc4/StaticScene.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
constexpr int kSide = 40, kPoints = kSide * 2 + 1;   // quadrants, each two cells wide; the ground's points
constexpr int kBlock = scene::CityBase::kSide;
constexpr int kBlocks = (kSide / kBlock) * (kSide / kBlock);
float gGround[kPoints][kPoints];                     // [x][z]
std::uint32_t gSeed = 1;
std::uint32_t Random(std::uint32_t n) {
    gSeed = gSeed * 1664525u + 1013904223u;
    return (gSeed >> 8) % n;
}

enum Kind { kCell, kPlain, kSilent, kKinds };   // a ground texture, a plain model, one that nobody can tell anything of
struct Look final : s3d::cS3DModelInstanceBasic {
    Kind kind = kPlain;
    float height = 0.0f;
    std::uint32_t changes = 0, picture = 0;
    int passes = 1;
    bool old = false, late = false;   // it has no corners in its last pass; its picture is not there yet
    int parts = 1;          // runs in a pass, told apart by their corners
    bool swapped = false;   // ... that have changed places
    void GetWorldBounds(cS3DBoundingBox& out) override { out = {}; }
    void GetTransform(cS3DTransform& out) override { out = {}; out.translation[1] = height; }
    void GetSortValue(std::uint32_t& out) const override { out = picture; }
    int Draw(SC4DrawContext* context, bool) override { return context->SetShade({height, 0.0f, 0.0f}), 1; }   // written down where nobody can tell
};
struct Models final : IMoverModels {
    s3d::cS3DMeshAndMaterial records;
    const s3d::cS3DMeshAndMaterial* PlainRecords(s3d::cIS3DModelInstance* model) override { return dynamic_cast<Look*>(model)->kind == kPlain ? &records : nullptr; }
    scene::MoverResource* Take(s3d::cIS3DModelInstance*, const s3d::cS3DMeshAndMaterial&) override { return new scene::MoverResource; }
    void Free(scene::MoverResource* r) override { delete r; }
    bool IsSprite(s3d::cIS3DModelInstance*) override { return false; }
    bool ReadSprite(s3d::cIS3DModelInstance*, SC4DrawContext&, bool, scene::Sprite&) override { return false; }
    bool IsCell(s3d::cIS3DModelInstance* model) override { return dynamic_cast<Look*>(model)->kind == kCell; }
    bool ReadCell(s3d::cIS3DModelInstance* model, bool again, std::uint32_t& told, bool, scene::GroundCell& out) override {
        const Look& look = *dynamic_cast<Look*>(model);
        if (again && told == look.changes) return false;
        told = look.changes;
        out.present = true;
        out.altitude = look.height;
        out.sortValue = look.picture;
        return true;
    }
} models;

using Drawn = std::tuple<int, std::uint32_t, float>;   // pass, thing, what it looks like

// The driver's side: what is on the card, and what the draws of a picture show of it.
struct Cards final : gd::ICityCards {
    gd::CardTape* tape = nullptr;
    std::vector<gd::CardCorner> corners;
    std::vector<std::uint32_t> list;
    std::vector<Drawn> drawn;
    std::vector<std::pair<std::uint32_t, std::array<std::uint8_t, sizeof(gd::CardCorner)>>> triangles;   // of the last Draw: state, corner; to the byte
    std::size_t sent = 0;   // indices
    int begun = 0, lists = 0;
    bool full = false;
    std::uint64_t Serial() const override { return 1; }
    void Record(gd::CardTape* to) override { tape = to; }
    bool Full() const override { return full; }
    void BeginPictures() override { ++begun, full = false; }
    bool Put(std::size_t at, const gd::CardCorner* from, std::size_t count) override {
        if (corners.size() < at + count) corners.resize(at + count);
        std::copy_n(from, count, corners.begin() + static_cast<std::ptrdiff_t>(at));
        return true;
    }
    std::size_t List(const std::vector<std::uint32_t>& indices, const gd::CardRanges& changed) override {
        std::size_t now = 0;
        const bool whole = changed.size() == 1 && changed[0] == std::pair<std::size_t, std::size_t>{0, indices.size()};
        CHECK(indices.size() == list.size() || whole);
        list.resize(indices.size());
        for (const auto& [from, to] : changed) {
            CHECK(from < to && to <= indices.size());
            std::copy_n(indices.begin() + static_cast<std::ptrdiff_t>(from), to - from, list.begin() + static_cast<std::ptrdiff_t>(from));
            now += to - from;
        }
        sent += now, ++lists;
        return now * sizeof indices[0];
    }
    void Look(const gd::CardMove&, const float (&)[3]) override {}
    void Draw(const gd::CardRun* runs, std::size_t count, const std::vector<gd::CardState>&) override {
        for (std::size_t i = 0; i < count; ++i)
            for (std::uint32_t at = runs[i].first; at < runs[i].first + runs[i].count; at += 3) {
                if (list[at] == list[at + 1] && list[at] == list[at + 2]) {   // room: no triangle
                    CHECK(list[at] == 0);
                    continue;
                }
                for (std::uint32_t k = 0; k < 3; ++k) std::memcpy(triangles.emplace_back(runs[i].state, decltype(triangles)::value_type::second_type{}).second.data(), &corners[list[at + k]], sizeof(gd::CardCorner));
                const gd::CardCorner& c = corners[list[at]];
                CHECK(runs[i].state == (c.pictures & 1));
                drawn.push_back({static_cast<int>(c.place[2]), static_cast<std::uint32_t>(c.place[0]), c.place[1]});
            }
    }
    void Drop() override {}
    gd::CardBytes Bytes() const override { return {}; }
};

struct City {
    explicit City(bool records) : base(cards) {
        for (auto& row : gGround)
            for (float& point : row) point = 0.0f;
        scene.drawing.listener = &base;
        if (!records) scene.tells = &base;
    }
    ~City() {
        scene.BeginEpoch();
        for (SC43DGridElement* e : elements) delete dynamic_cast<Look*>(e->model);
    }
    cStaticScene scene{models};
    SC4QuadGrid grid{static_cast<float>(kSide), 1.0f};
    Cards cards;
    scene::CityBase base;
    SC4DrawContext recorder;
    std::vector<SC43DGridElement*> elements;
    float projection[4] = {0.003f, 0.0001f, 0.005f, 1.2f};
    double (*clock)() = nullptr;   // the Update is timed by it, as for the perf log

    static Look& LookOf(SC43DGridElement& e) { return *dynamic_cast<Look*>(e.model); }
    static void Place(SC43DGridElement& e, int x, int z, int wide) {
        e.x0 = x, e.z0 = z, e.x1 = x + wide, e.z1 = z + wide;
        e.boundsMinX = static_cast<float>(x), e.boundsMinZ = static_cast<float>(z);
        e.boundsMaxX = static_cast<float>(x + wide), e.boundsMaxZ = static_cast<float>(z + wide);
    }
    SC43DGridElement& Add(int x, int z, int wide, Kind kind) {
        auto* e = new SC43DGridElement;
        e->flags = 0x8;
        Place(*e, x, z, wide);
        grid.AddElement(e, 0);
        elements.push_back(e);
        auto* look = new Look;
        look->kind = kind;
        look->picture = 1 + Random(5);
        look->height = static_cast<float>(1 + Random(1000));
        look->passes = 1 + static_cast<int>(Random(3));
        look->old = Random(20) == 0;
        e->model = look;
        scene.Moved(*e);
        return *e;
    }
    void Change(SC43DGridElement& e) {
        Look& look = LookOf(e);
        ++look.changes;
        look.height += 1.0f;
        if (look.kind != kSilent) scene.Changed(e);
    }
    void Move(SC43DGridElement& e, int x, int z, int wide) {
        ++e.refCount;
        grid.RemoveElement(&e);
        Place(e, x, z, wide);
        grid.AddElement(&e, 0);
        --e.refCount;
        scene.Moved(e);
    }
    void Remove(std::size_t i) {
        delete dynamic_cast<Look*>(std::exchange(elements[i]->model, nullptr));
        scene.Gone(std::exchange(elements[i]->thing, 0u));
        grid.RemoveElement(elements[i]);
        elements[i] = elements.back();
        elements.pop_back();
    }
    void Ground(int x, int z) {
        gGround[x][z] += 1.0f;
        base.GroundChanged(x, z);
    }
    void Step() {
        const std::uint32_t kind = elements.size() < 600 ? 0 : Random(12);
        const auto place = [] { return static_cast<int>(Random(kSide - 7)); };
        if (kind < 3) return void(Add(place(), place(), static_cast<int>(Random(7)), static_cast<Kind>(Random(kKinds))));
        const std::size_t i = Random(static_cast<std::uint32_t>(elements.size()));
        SC43DGridElement& e = *elements[i];
        if (kind < 6) Remove(i);
        else if (kind < 7) e.flags ^= 0x8, grid.SetQuadrantFlagsForElement(&e, 0), scene.Changed(e);   // in the static view or not
        else if (kind < 8) Ground(static_cast<int>(Random(kPoints)), static_cast<int>(Random(kPoints)));
        else if (kind < 10) Move(e, place(), place(), static_cast<int>(Random(7)));
        else Change(e);
    }

    // What the thing shows: from its record if it has one, as the renderer (cSC43DRender::DrawStaticThing).
    float Height(std::uint32_t thing) {
        const Look& look = *dynamic_cast<Look*>(scene.Model(thing));
        const scene::GroundCell* cell = scene.drawing.Cell(thing);
        const scene::StaticModel* model = scene.drawing.Model(thing);
        CHECK(scene.tells ? !cell && !model : look.kind == kCell ? cell != nullptr : (model != nullptr) == (look.kind == kPlain));
        float height = cell ? cell->altitude : model ? model->transform.translation[1] : look.height;
        if (look.kind == kCell) {   // it lies on the ground's cell under its first corner
            const cS3DBoundingBox& box = scene.drawing.Box(thing);
            height += 1000.0f * gGround[static_cast<int>(box.min[0]) * 2][static_cast<int>(box.min[2]) * 2];
        }
        return height;
    }
    unsigned Record(std::uint32_t thing, int pass, Cards& cards) {
        const Look& look = *dynamic_cast<Look*>(scene.Model(thing));
        const cS3DBoundingBox& box = scene.drawing.Box(thing);
        if (look.kind == kCell) cards.tape->Ground(static_cast<std::uint32_t>(box.min[0]) * 2, static_cast<std::uint32_t>(box.min[2]) * 2);
        const std::uint32_t state = thing % 2;
        if (cards.tape->states.empty()) cards.tape->states.resize(2);
        for (int part = 0; part < look.parts; ++part) {
            const auto first = static_cast<std::uint32_t>(cards.tape->corners.size()), index = static_cast<std::uint32_t>(cards.tape->indices.size());
            for (std::uint32_t i = 0; i < 3; ++i) {
                gd::CardCorner c{};
                c.place[0] = static_cast<float>(thing), c.place[1] = Height(thing), c.place[2] = static_cast<float>(pass), c.pictures = state;
                c.uv[0][0] = static_cast<float>(look.swapped ? look.parts - 1 - part : part);
                cards.tape->corners.push_back(c);
                cards.tape->indices.push_back(first + i);
            }
            cards.tape->runs.push_back({state, index, 3});
        }
        const bool last = pass + 1 == look.passes;
        if (last && look.old) ++cards.tape->refused;
        return (last ? 0u : scene::CityBase::kAgain) | (look.late ? scene::CityBase::kLate : 0u);
    }
    std::uint32_t SortValue(std::uint32_t thing) const {
        std::uint32_t value = 0;
        scene.Model(thing)->GetSortValue(value);
        return value;
    }
    // Brings the base up to date for these quadrants, draws it, and compares: today's draws of the same quadrants, each thing in its place.
    bool Same(int x0 = 0, int z0 = 0, int x1 = kSide - 1, int z1 = kSide - 1, const scene::StaticReach& reach = {}) {
        scene.Extract(grid, nullptr, false, &recorder, false, nullptr, reach);
        scene.drawing.Acquire();
        const auto sortValue = [this](std::uint32_t thing) { return SortValue(thing); };
        if (!base.Update(scene.drawing, x0, z0, x1, z1, projection, [this](std::uint32_t thing, int pass) { return Record(thing, pass, cards); }, sortValue, clock)) return false;
        cards.drawn.clear(), cards.triangles.clear();
        base.Draw({}, {1, 1, 1}, [this](std::uint32_t thing, int pass) { cards.drawn.push_back({pass, thing, Height(thing)}); });
        std::vector<std::tuple<int, std::uint32_t, std::uint32_t>> order;   // pass, the key's opposite, thing
        std::vector<bool> seen;
        scene.drawing.Walk(x0, z0, x1, z1, [&](std::uint32_t thing, const cS3DBoundingBox& box) {
            for (int pass = 0; pass < dynamic_cast<Look*>(scene.Model(thing))->passes; ++pass) order.push_back({pass, ~scene::DepthKey(box, projection, SortValue(thing)), thing});
            if (seen.size() <= thing) seen.resize(thing + 1);
            seen[thing] = true;
        });
        std::ranges::sort(order);
        std::vector<Drawn> wanted, shown;
        for (const auto& [pass, key, thing] : order) wanted.push_back({pass, thing, Height(thing)});
        for (const Drawn& one : cards.drawn)   // the base draws whole blocks: what is out of these quadrants is clipped
            if (const std::uint32_t thing = std::get<1>(one); thing < seen.size() && seen[thing]) shown.push_back(one);
        return shown == wanted;
    }
    // What the base draws of everything is, to the byte and in order, what one written from nothing draws (after Same() of everything).
    bool AsFromNothing() {
        const auto after = cards.triangles;
        Cards other;
        scene::CityBase anew(other);
        const auto sortValue = [this](std::uint32_t thing) { return SortValue(thing); };
        const bool room = anew.Update(scene.drawing, 0, 0, kSide - 1, kSide - 1, projection, [this, &other](std::uint32_t thing, int pass) { return Record(thing, pass, other); }, sortValue);
        anew.Draw({}, {1, 1, 1}, [](std::uint32_t, int) {});
        return room && other.triangles == after;
    }
};

void Lives(bool records) {
    City city(records);
    std::size_t written = 0, pictures = 0, olds = 0;
    for (int i = 0; i < 700; ++i) city.Step();
    CHECK(city.Same() && city.base.AllWritten());
    for (; pictures < 1500 && failures == 0; ++pictures) {
        for (std::uint32_t n = Random(4); n > 0; --n) city.Step();
        const int x = static_cast<int>(Random(kSide - 12)), z = static_cast<int>(Random(kSide - 12));
        CHECK(pictures % 3 == 0 ? city.Same() : city.Same(x, z, x + 11, z + 11));
        if (pictures % 99 == 0) CHECK(city.AsFromNothing());
        written += city.base.written;
        olds = std::max(olds, city.base.Count().olds);
    }
    std::printf("citybase: %s: %zu pictures, %.2f of %d blocks written down for each, %zu draws as ever\n", records ? "records" : "models", pictures, static_cast<double>(written) / static_cast<double>(pictures), kBlocks, olds);
    CHECK(written > pictures && written < pictures * 8 && olds > 10);
}

// Each reason alone. The things are in the middle of their blocks.
void Reasons(bool records) {
    City city(records);
    for (int x = kBlock / 2; x < kSide; x += kBlock)
        for (int z = kBlock / 2; z < kSide; z += kBlock)
            for (const Kind kind : {kCell, kPlain}) city.Add(x, z, 1, kind);
    const auto written = [&city](std::size_t blocks) { return city.Same() && city.base.written == blocks; };
    city.clock = [] { static double at = 0.0; return at += 1.0; };
    const auto was = [&city](scene::Stale by, std::uint32_t blocks) { return city.base.TakeLongestUpdate().stale[static_cast<std::size_t>(by)] == blocks; };
    CHECK(written(kBlocks) && was(scene::Stale::All, kBlocks) && written(0));
    SC43DGridElement& cell = *city.elements[0];
    city.Move(cell, cell.x0, cell.z0, 1);       // out of its quadrants' lists and in again: the same things, in another order
    CHECK(written(0));                          // an update with nothing to write: what it spared is not the next one's
    city.Change(cell);
    CHECK(written(1));
    scene::CityBase::UpdateWork work = city.base.TakeLongestUpdate();
    CHECK(work.stale[static_cast<std::size_t>(records ? scene::Stale::Cell : scene::Stale::Record)] == 1 && work.same == 0 && work.reordered == 0);
    city.Move(*city.elements[1], cell.x0, cell.z0, 1), city.Change(cell);   // the other one goes last now
    CHECK(written(1));
    work = city.base.TakeLongestUpdate();
    CHECK(work.reordered == 4);
    city.Change(cell);                          // its record is another: other corners in their places, and the list on the card is still right
    const int lists = city.cards.lists;
    CHECK(written(1) && written(0) && city.cards.lists == lists);
    City::LookOf(cell).picture += 7;            // another picture has another place in the order
    city.Change(cell);
    CHECK(written(1) && written(0) && city.cards.lists > lists);
    city.base.TakeLongestUpdate();
    city.Change(*city.elements[1]);
    CHECK(written(1) && was(scene::Stale::Record, 1) && written(0));
    city.Add(12, 12, 0, kPlain);                // one comes
    CHECK(written(1) && written(0));
    city.Move(*city.elements.back(), 13, 12, 0);   // moves in its block
    CHECK(written(1) && written(0));
    city.base.TakeLongestUpdate();
    city.Move(*city.elements.back(), 28, 12, 0);   // to another
    CHECK(written(2) && was(scene::Stale::List, 2) && written(0));
    city.Remove(city.elements.size() - 1);      // goes
    CHECK(written(1) && written(0));
    city.base.TakeLongestUpdate();
    city.Ground(kBlock, kBlock);                // the ground changes under one: the point is a corner of four cells
    CHECK(written(1) && was(scene::Stale::Ground, 1) && written(0));
    city.LookOf(cell).old = City::LookOf(*city.elements[1]).old = false;   // or its block would never be a match
    city.LookOf(cell).late = true;              // its picture is on its way: again until it is there
    city.Change(cell);
    CHECK(written(1));
    city.base.TakeLongestUpdate();
    CHECK(written(1));                          // for nothing: what comes out is what was there
    const scene::CityBase::UpdateWork again = city.base.TakeLongestUpdate();
    CHECK(again.stale[static_cast<std::size_t>(scene::Stale::Late)] == 1 && again.same == 1);
    city.LookOf(cell).late = false;
    CHECK(written(1) && written(0));
    city.base.AllStale();                       // another view
    CHECK(written(kBlocks) && written(0));
    city.Change(cell);                          // one that is not looked at waits, and the rest is drawn without it
    CHECK(city.Same(20, 20, 30, 30) && city.base.written == 0 && city.base.Count().blocks == kBlocks - 1);
    CHECK(written(1));
    city.Add(27, 12, 2, kPlain);                // it reaches into a view that does not show its own block
    CHECK(city.Same(28, 12, 31, 15) && city.base.written == 2);
    CHECK(written(0));
    city.base.AllStale();                       // the pictures have no room any more: all of them anew, once
    CHECK(written(kBlocks));
    city.Change(cell), city.cards.full = true, city.cards.begun = 0;
    CHECK(written(kBlocks) && city.cards.begun == 1);
    city.base.Forget();
    CHECK(city.base.Count().processBytes == 0 && city.base.Count().blocks == 0);
}

// A pass that was taken and then refused leaves no corner behind, and the thing after it is whole. And what is a hash match.
void Refused() {
    City city(true);
    SC43DGridElement& one = city.Add(kBlock / 2, kBlock / 2, 0, kPlain);
    SC43DGridElement& two = city.Add(kBlock / 2, kBlock / 2, 0, kPlain);
    Look& first = City::LookOf(one);
    first.passes = 2, first.old = true, first.late = true;   // late: its block is written again by every Update
    City::LookOf(two).passes = 1, City::LookOf(two).old = false;
    city.clock = [] { static double at = 0.0; return at += 1.0; };
    CHECK(city.Same() && city.base.Count().corners == 6 && city.cards.corners.size() >= 6);
    for (std::size_t i = 0; i < 6 && i < city.cards.corners.size(); ++i) {   // the first thing's first pass, then the other's
        const gd::CardCorner& c = city.cards.corners[i];
        CHECK(c.place[0] == static_cast<float>((i < 3 ? one : two).thing - 1) && c.place[1] == city.Height((i < 3 ? one : two).thing - 1) && c.place[2] == 0.0f);
    }
    const auto again = [&city] {
        city.base.TakeLongestUpdate();
        city.Same();   // (with two runs a pass the fake driver counts a thing twice)
        return city.base.TakeLongestUpdate();
    };
    scene::CityBase::UpdateWork work = again();
    CHECK(work.same == 0 && work.refused == 1);
    first.passes = 1, first.old = false, first.parts = 2;
    again();
    work = again();
    CHECK(work.same == 1 && work.refused == 0);
    first.swapped = true;   // the two runs change places
    work = again();
    CHECK(work.same == 0);
}

// Of the list only what changed goes to the card; all of it when its room has run out.
void Parts() {
    City city(true);
    for (int x = 1; x < kSide; x += 2)
        for (int z = 1; z < kSide; z += 2)
            for (int i = 0; i < 8; ++i) city.Add(x, z, 0, kPlain);
    CHECK(city.Same());
    const std::size_t length = city.cards.list.size(), corners = city.base.Count().corners;
    const auto sentBy = [&city](auto&& change) {
        city.cards.sent = 0;
        change();
        CHECK(city.Same() && city.AsFromNothing());
        return city.cards.sent;
    };
    const std::size_t one = sentBy([&city] { city.Add(9, 9, 0, kPlain); });
    CHECK(one > 0 && one < length / 4 && city.cards.list.size() == length);
    const std::size_t gone = sentBy([&city] { city.Remove(100); });
    CHECK(gone > 0 && gone < length / 4 && city.cards.list.size() == length);
    const std::size_t many = sentBy([&city] {
        for (int i = 0; i < 2000; ++i) city.Add(1 + i % 39, 1 + i % 37, 0, kPlain);
    });
    CHECK(many == city.cards.list.size() && city.cards.list.size() > length);
    std::printf("citybase: of a list of %zu indices (%zu corners): one more thing sends %zu, one less %zu\n", length, corners, one, gone);
}

// What is out of the packet's reach is not sent: it is not taken for empty once it is there. The lists that are as they were before come without a word.
void NotSent() {
    City city(true);
    for (int i = 0; i < 900; ++i) city.Step();
    CHECK(city.Same());
    city.scene.AllLists(), city.base.AllStale();   // a turn
    const scene::StaticReach near{0, 0, 19, 21};
    CHECK(city.Same(0, 0, 19, 21, near));
    const std::size_t blocks = city.base.Count().blocks;
    CHECK(blocks == 30);
    CHECK(city.Same(4, 4, 30, 30));             // the next packet has the rest
    CHECK(city.base.written >= 33 && city.base.written < 49);
    CHECK(city.Same());
}
}  // namespace

int main() {
    for (const bool records : {true, false}) Lives(records), Reasons(records);
    NotSent();
    Refused();
    Parts();
    if (failures == 0) std::puts("sc4_citybase: all passed");
    return failures != 0;
}
