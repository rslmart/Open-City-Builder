// The ground as the drawing keeps it (render/scene/GroundDrawing.h): a "city" on one thread changes overlays, heights, hill shade,
// light and view at random, sends them, and builds the shadow and decal arrays from its own state for every packet; the drawing on
// another thread must build the same bytes from the link alone. Also with a reader that falls behind the byte limit, over several
// cities of different sizes. Run it with SAN=thread too.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <mutex>
#include <thread>

#include "render/scene/GroundDrawing.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
using namespace scene;

std::uint64_t Hash(const void* data, std::size_t bytes, std::uint64_t h) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    for (std::size_t n = 0; n < bytes; ++n) h = (h ^ p[n]) * 1099511628211ull;
    return h;
}
std::uint64_t Sum(const ShadowArrays& shadows, const DecalArrays& decals) {
    std::uint64_t h = 14695981039346656037ull;
    for (const ShadowBatch& batch : shadows.batches) {
        h = Hash(&batch.look.resource, sizeof batch.look.resource, h);
        h = Hash(&batch.look.alpha, sizeof batch.look.alpha, h);
        h = Hash(&batch.look.texture, sizeof batch.look.texture, h);
        h = Hash(&batch.first, sizeof batch.first, h);
    }
    h = Hash(shadows.vertices.data(), shadows.vertices.size() * sizeof(GroundVertex), h);
    for (const DecalDraw& d : decals.draws) {
        const std::size_t values[7] = {static_cast<std::size_t>(d.layer), static_cast<std::size_t>(d.mode), static_cast<std::size_t>(d.texture),
                                       static_cast<std::size_t>(d.wrapU), static_cast<std::size_t>(d.wrapV), d.first, d.count};
        h = Hash(values, sizeof values, h);
    }
    return Hash(decals.vertices.data(), decals.vertices.size() * sizeof(GroundVertex), h);
}

struct City {
    explicit City(GroundLink& l) : link(l) {}
    GroundLink& link;
    int cells = 0, verts = 0, tiles = 0;
    std::uint32_t epoch = 0, seed = 7;
    std::uint64_t serial = 0;
    int made = 0, freed = 0;
    struct Overlay { OverlayResource value; bool alive = false; Handle handle; };
    struct Tile { Handle handle; };
    std::map<std::pair<int, int>, std::pair<float, Handle>> levels;   // raised lots' cells, by z, x
    std::uint32_t added = 0;
    std::vector<Overlay> overlays[kGroundLayers];
    std::vector<float> values[3];   // heights, crests, splits
    std::vector<float>&heights = values[0], &crests = values[1], &splits = values[2];
    std::vector<Tile> tilesSent[3];
    std::vector<std::int32_t> colStart, colEnd;
    ShadowView shadows;
    DecalView decals;
    HillShade hill;
    std::mutex mutex;
    std::map<std::uint64_t, std::uint64_t> sums;   // by packet

    std::uint32_t Random(std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }
    float Real(float n) { return static_cast<float>(Random(4096)) / 4096.0f * n; }

    // the arrays' source
    std::uint32_t Slots(int layer) const { return static_cast<std::uint32_t>(overlays[layer].size()); }
    const OverlayResource* Overlay(int layer, std::uint32_t slot) const { return overlays[layer][slot].alive ? &overlays[layer][slot].value : nullptr; }
    int TextureId(const OverlayResource& o) const { return o.textureId; }
    std::uint64_t ResourceId(const OverlayResource& o) const { return o.resourceId; }
    float Height(int x, int z) const { return heights[static_cast<std::size_t>(z * verts + x)]; }
    bool Flipped(int x, int z) const { return splits[static_cast<std::size_t>(z * verts + x)] != 0.0f; }
    MeshCell Mesh(int x, int z) const {
        const auto at = levels.find({z, x});
        return at == levels.end() ? MeshCell{} : MeshCell{true, true, true, at->second.first};
    }
    float Falloff(const cS3DVector2& p) const { return hill.Strength(crests[static_cast<std::size_t>(static_cast<int>(p.y / 16.0f) * verts + static_cast<int>(p.x / 16.0f))]); }
    void Visiting(int, std::uint32_t, const OverlayResource&, int) const {}
    void OutOfView(const OverlayResource&) const {}

    void SendOverlay(struct Overlay& o) {
        auto* copy = new OverlayResource;
        ++made;
        copy->layer = o.value.layer; copy->slot = o.value.slot; copy->added = o.value.added; copy->drawMode = o.value.drawMode; copy->textureId = o.value.textureId;
        copy->flags = o.value.flags; copy->rect = o.value.rect; copy->texMatrix = o.value.texMatrix; copy->shadowMatrix = o.value.shadowMatrix;
        copy->alpha = o.value.alpha; std::memcpy(copy->color, o.value.color, sizeof copy->color); copy->texture = o.value.texture;
        if (o.handle) link.Change(o.handle, copy, sizeof *copy);
        else o.handle = link.Insert(copy, sizeof *copy);
    }
    void SendTile(int tile, std::size_t which) {
        constexpr GroundResource::Kind kinds[3] = {GroundResource::Kind::Heights, GroundResource::Kind::Crests, GroundResource::Kind::Splits};
        auto* copy = new TileResource(kinds[which]);
        ++made;
        copy->tilesX = copy->tilesZ = tiles;
        copy->tile = tile;
        const int left = tile % tiles * kTileSide, top = tile / tiles * kTileSide;
        for (int z = top; z < std::min(verts, top + kTileSide); ++z)
            for (int x = left; x < std::min(verts, left + kTileSide); ++x)
                copy->values[(z - top) * kTileSide + x - left] = values[which][static_cast<std::size_t>(z * verts + x)];
        Tile& t = tilesSent[which][static_cast<std::size_t>(tile)];
        if (t.handle) link.Change(t.handle, copy, sizeof *copy);
        else t.handle = link.Insert(copy, sizeof *copy);
    }
    void Level(int x, int z) {   // raised, higher or back on the ground
        const auto at = levels.find({z, x});
        if (at != levels.end() && Random(3) == 0) {
            link.Remove(at->second.second);
            levels.erase(at);
            return;
        }
        auto& [height, handle] = levels[{z, x}];
        height = 260.0f + Real(20.0f);
        SendLevel(x, z, height, handle);
    }
    void SendLevel(int x, int z, float height, Handle& handle) {
        auto* copy = new LevelResource;
        ++made;
        copy->cell = {x, z, height, {}};
        if (handle) link.Change(handle, copy, sizeof *copy);
        else handle = link.Insert(copy, sizeof *copy);
    }
    void Everything() {
        link.BeginEpoch(++epoch);
        link.BeginBaseline();
        for (auto& sent : tilesSent) sent.assign(static_cast<std::size_t>(tiles * tiles), {});
        for (int t = 0; t < tiles * tiles; ++t)
            for (std::size_t which = 0; which < 3; ++which) SendTile(t, which);
        for (auto& layer : overlays)
            for (auto& o : layer) { o.handle = {}; if (o.alive) SendOverlay(o); }
        for (auto& [at, level] : levels) level.second = {}, SendLevel(at.second, at.first, level.first, level.second);
        link.EndBaseline();
    }
    void Load(int size) {
        cells = size; verts = size + 1; tiles = (verts + kTileSide - 1) / kTileSide;
        heights.assign(static_cast<std::size_t>(verts * verts), 0.0f);
        crests = splits = heights;
        for (float& h : heights) h = 240.0f + Real(20.0f);
        for (auto& layer : overlays) layer.clear();
        levels.clear();
        colStart.assign(static_cast<std::size_t>(size), 0);
        colEnd.assign(static_cast<std::size_t>(size), size);
        shadows.strength = 0.6f; shadows.sea = decals.sea = 250.0f;
        shadows.maxX = shadows.maxZ = decals.maxX = decals.maxZ = size;
        hill = {true, 50.0f, 0.6f, 0.0f};
        shadows.rows = decals.rows = {true, 0, size, colStart.data(), colEnd.data()};
        Everything();
    }
    void Fill(struct Overlay& o, int layer, std::uint32_t slot) {
        o.alive = true;
        OverlayResource& v = o.value;
        v.layer = static_cast<std::uint8_t>(layer);
        v.slot = slot;
        v.added = ++added;
        v.flags = (Random(8) ? kEnabled : 0) | (layer == kShadowLayer || (layer <= kWaterLayer && Random(2)) ? kShadow : kDecal | kSmoothDecal) | (Random(4) ? 0 : kTransformed);
        v.drawMode = static_cast<std::uint8_t>(Random(4));
        v.textureId = static_cast<int>(Random(5));
        v.texture = &link;   // there is one
        const int left = static_cast<int>(Random(static_cast<std::uint32_t>(cells))), top = static_cast<int>(Random(static_cast<std::uint32_t>(cells)));
        v.rect = {left, top, std::min(cells, left + 1 + static_cast<int>(Random(4))), std::min(cells, top + 1 + static_cast<int>(Random(4)))};
        for (auto& row : v.texMatrix.m) for (float& m : row) m = Real(0.1f);
        for (auto& row : v.shadowMatrix.m) for (float& m : row) m = Real(0.1f);
        v.alpha = Real(1.0f);
        for (float& c : v.color) c = Real(1.0f);
    }
    void Step() {
        const std::uint32_t kind = Random(21);
        if (kind == 20) Level(static_cast<int>(Random(static_cast<std::uint32_t>(cells))), static_cast<int>(Random(static_cast<std::uint32_t>(cells))));
        else if (kind < 14) {
            const int layer = static_cast<int>(Random(kGroundLayers));
            auto& slots = overlays[layer];
            std::uint32_t slot = Random(60);
            if (slot >= slots.size()) { slot = static_cast<std::uint32_t>(slots.size()); slots.emplace_back(); }
            auto& o = slots[slot];
            if (o.alive && Random(3) == 0) {
                o.alive = false;
                link.Remove(o.handle);
                o.handle = {};
            } else {
                Fill(o, layer, slot);
                SendOverlay(o);
            }
        } else if (kind < 16) {
            const std::size_t vertex = Random(static_cast<std::uint32_t>(heights.size()));
            const std::size_t which = Random(3);
            if (which == 2) splits[vertex] = 1.0f - splits[vertex];
            else values[which][vertex] += which == 0 ? 3.0f : 20.0f;
            const int x = static_cast<int>(vertex) % verts, z = static_cast<int>(vertex) / verts;
            SendTile(z / kTileSide * tiles + x / kTileSide, which);
        } else if (kind == 16) hill.nightFade = Real(1.0f);
        else if (kind == 17) shadows.rgb[0] = static_cast<std::uint8_t>(Random(255));
        else if (kind == 18) colEnd[Random(static_cast<std::uint32_t>(cells))] = static_cast<std::int32_t>(Random(static_cast<std::uint32_t>(cells)));
        else shadows.rows.rowEnd = decals.rows.rowEnd = cells - static_cast<int>(Random(4));
    }
    void Publish() {
        if (link.WantsBaseline()) Everything();
        GroundPicture& body = link.PacketBody();
        body.serial = ++serial;
        if (!link.Lost()) {
            body.vertsX = body.vertsZ = verts;
            body.hill = hill;
            body.shadows.Set(shadows);
            body.decals.Set(decals);
            ShadowArrays s;
            DecalArrays d;
            BuildShadows(shadows, *this, s);
            BuildDecals(decals, *this, d.vertices, [&](const DecalDraw& draw) { d.draws.push_back(draw); });
            std::lock_guard<std::mutex> lock(mutex);
            sums[serial] = Sum(s, d);
        }
        link.Publish();
        Free();
    }
    void Free() {
        link.FreeReturned([this](GroundResource* r) {
            ++freed;
            if (r->kind == GroundResource::Kind::Overlay) delete static_cast<OverlayResource*>(r);
            else if (r->kind == GroundResource::Kind::Level) delete static_cast<LevelResource*>(r);
            else delete static_cast<TileResource*>(r);
        });
    }
};
void CheckPlacedOverlays() {
    GroundDrawing drawing(1u << 20);
    City city(drawing.link);
    city.Load(12);
    city.shadows.rows.rowEnd = city.decals.rows.rowEnd = 4;

    const auto add = [&](int layer, int slot, int top, int texture) -> auto& {
        auto& slots = city.overlays[layer];
        if (slots.size() <= static_cast<std::size_t>(slot)) slots.resize(slot + 1);
        auto& o = slots[slot];
        city.Fill(o, layer, slot);
        o.value.flags = kEnabled | kShadow | kDecal;
        o.value.rect = {1, top, 3, top + 1};
        o.value.alpha = 1;
        o.value.textureId = texture;
        city.SendOverlay(o);
        return o;
    };
    const auto sameVertices = [](const auto& a, const auto& b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(GroundVertex)) == 0);
    };
    const auto compare = [&](const ViewRows& rows) {
        ShadowArrays shadows;
        DecalArrays decals;
        auto shadowView = city.shadows;
        auto decalView = city.decals;
        shadowView.rows = decalView.rows = rows;
        BuildShadows(shadowView, city, shadows);
        BuildDecals(decalView, city, decals.vertices, [&](const DecalDraw& draw) { decals.draws.push_back(draw); });
        CHECK(shadows.live == drawing.shadows.live && shadows.batches == drawing.shadows.batches && sameVertices(shadows.vertices, drawing.shadows.vertices));
        CHECK(decals.draws == drawing.decals.draws && sameVertices(decals.vertices, drawing.decals.vertices));
    };
    auto& sign = add(kLandLayer, 0, 8, 0);
    auto& water = add(kWaterLayer, 0, 2, 2);
    city.Publish();
    drawing.Prepare();
    compare(city.shadows.rows);
    CHECK(drawing.decalsUsed.size() == 2 && drawing.decalsUsed.front()->textureId == 0);
    const Handle oldSign = std::exchange(sign.handle, {});
    sign.value.textureId = 7;
    city.SendOverlay(sign);
    city.link.Remove(oldSign);   // an old handle for the same slot goes away after its replacement arrives
    city.link.Remove(std::exchange(water.handle, {}));
    water.alive = false;
    add(kWaterLayer, 1, 8, 3);
    city.Publish();
    drawing.Prepare();
    compare(city.shadows.rows);
    CHECK(drawing.decalsUsed.size() == 2 && drawing.decalsUsed.front()->textureId == 7);
    ViewRows scrolled = city.shadows.rows;
    scrolled.rowBegin = 7;
    scrolled.rowEnd = 12;
    drawing.Build(&scrolled);
    compare(scrolled);
    CHECK(!drawing.decals.draws.empty() && drawing.decals.draws.front().texture == 7);
    drawing.Drop();
    city.Free();
    CHECK(city.made == city.freed);
}
}  // namespace

int main() {
    CheckPlacedOverlays();
    GroundDrawing drawing(200 * 1024);
    City city(drawing.link);
    city.Load(20);
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (int i = 0; i < 2500; ++i) {
            if (i == 800) city.Load(70);    // another city, larger ...
            if (i == 1600) city.Load(33);   // ... and smaller again
            for (int n = 0; n < 6; ++n) city.Step();
            city.Publish();
            if (i % 4 == 0) std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
        done = true;
    });
    unsigned drawn = 0, bad = 0, empty = 0;
    std::uint64_t seen = 0;
    for (bool last = false; !last;) {
        last = done;
        drawing.Prepare();
        const std::uint64_t serial = drawing.link.Current().body.serial;
        if (serial == seen) continue;
        CHECK(serial > seen);
        seen = serial;
        if (!drawing.Ready(serial)) { ++empty; continue; }
        std::uint64_t expected;
        {
            std::lock_guard<std::mutex> lock(city.mutex);
            expected = city.sums.at(serial);
        }
        bad += Sum(drawing.shadows, drawing.decals) != expected;
        ++drawn;
        if (drawn % 300 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(150));   // it falls behind
    }
    writer.join();
    CHECK(bad == 0 && drawn > 100);
    CHECK(!drawing.shadows.batches.empty() && !drawing.decals.draws.empty());

    // The reader stands still: the writer runs over the limit, and one baseline brings the arrays back.
    city.Publish();   // (what it still owes from before)
    drawing.Prepare();
    const std::uint64_t resets = drawing.link.Resets();
    for (int i = 0; i < 2000; ++i) { city.Step(); city.Publish(); }
    CHECK(drawing.link.Lost());
    drawing.Prepare();
    CHECK(!drawing.Ready(city.serial));
    city.Publish();
    drawing.Prepare();
    CHECK(drawing.link.Resets() == resets + 1 && drawing.Ready(city.serial) && Sum(drawing.shadows, drawing.decals) == city.sums.at(city.serial));

    // Nothing changed: nothing is built again.
    const unsigned builds = drawing.shadowBuilds + drawing.decalBuilds;
    city.Publish();
    drawing.Prepare();
    CHECK(drawing.shadowBuilds + drawing.decalBuilds == builds && drawing.Ready(city.serial));
    // The drawing's own view moves without a packet: the arrays go by its rows, and are the packet's again with that one's.
    const scene::ViewRows none{true, 0, 0, nullptr, nullptr};
    drawing.Build(&none);
    CHECK(!drawing.Ready(city.serial) && Sum(drawing.shadows, drawing.decals) != city.sums.at(city.serial));
    drawing.Build();
    CHECK(drawing.Ready(city.serial) && Sum(drawing.shadows, drawing.decals) == city.sums.at(city.serial));
    CHECK(!drawing.HasSurface(city.serial));   // this city never sends the water: no picks on the copy
    // Steps are taken and nothing is built: the arrays may be drawn on, so what they were built from stays until the next build.
    const std::vector<const OverlayResource*> used = drawing.shadowsUsed;
    for (int i = 0; i < 20; ++i) {
        for (int n = 0; n < 20; ++n) city.Step();
        city.Publish();
        CHECK(drawing.Take());
    }
    std::uint64_t named = 0;
    for (const OverlayResource* overlay : used) named += overlay->resourceId + overlay->textureId;   // (the address sanitizer's)
    const std::size_t kept = drawing.link.KeptBytes();
    drawing.Build();
    city.Publish();
    drawing.Take();
    city.Free();
    CHECK(!used.empty() && named < ~std::uint64_t{0} && drawing.link.KeptBytes() < kept && Sum(drawing.shadows, drawing.decals) == city.sums.at(city.serial));

    // Decals over a whole city need much room; it goes back after 120 builds in a row of views that need little of it.
    city.Load(200);
    for (std::uint32_t slot = 0; slot < 4; ++slot) {
        auto& o = city.overlays[kLandLayer].emplace_back();
        city.Fill(o, kLandLayer, slot);
        o.value.flags = kEnabled | kDecal;
        o.value.textureId = 1;
        o.value.alpha = 1.0f;
        o.value.rect = {0, 0, 199, 199};
        city.SendOverlay(o);
    }
    city.Publish();
    drawing.Prepare();
    const std::size_t whole = drawing.ArrayBytes();
    CHECK(whole >= 4 * 200 * 200 * 6 * sizeof(GroundVertex) && Sum(drawing.shadows, drawing.decals) == city.sums.at(city.serial));
    int rows = 2;
    const auto few = [&](int builds) {
        for (int i = 0; i < builds; ++i) {
            rows = 5 - rows;   // another view each time: 2 and 3 rows
            const scene::ViewRows view{true, 0, rows, city.colStart.data(), city.colEnd.data()};
            drawing.Build(&view);
        }
    };
    few(100);
    drawing.Build();   // the count starts again
    few(120);
    CHECK(drawing.ArrayBytes() == whole);
    few(1);
    CHECK(drawing.decals.vertices.size() == 4 * 3 * 200 * 6 && drawing.ArrayBytes() < whole / 8);

    drawing.Drop();
    city.Free();
    CHECK(city.made == city.freed);
    std::printf("ground drawing: %u pictures the same, %u without a packet, %llu resets, %llu packets skipped\n%s\n", drawn, empty,
                static_cast<unsigned long long>(drawing.link.Resets()), static_cast<unsigned long long>(drawing.link.Skipped()),
                failures ? "FAILED" : "all ground drawing tests passed");
    return failures ? 1 : 0;
}
