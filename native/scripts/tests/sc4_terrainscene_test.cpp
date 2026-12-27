// The terrain view drawn from the drawing's copy of the terrain (built-in mod "simthread"; sc4/GroundScene.h, sc4/TerrainFeed.h):
// a simulation thread changes heights, water, flags, texture layers, levelled cells, night, sea, terrain type and the grid under the
// city lock while the drawing prepares its picture without it. Every draw must equal the live terrain, and give what the same view
// gives drawn live. City reads in the free part abort (OCB_THREADCHECK). Run it with SAN=thread too.
#include <climits>
#include <cstdio>
#include <cstring>
#include <set>

#include "platform/CityLock.h"
#include "sc4/GroundScene.h"
#include "sc4/cSTETerrainView3D.h"
#include "city_owner.h"

using namespace sc4;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
constexpr int kCells = 70;   // three tiles a side, the last with a few vertices
struct Random {
    std::uint32_t seed;
    int operator()(int n) { seed = seed * 1664525u + 1013904223u; return static_cast<int>((seed >> 8) % static_cast<std::uint32_t>(n)); }
};

cSTETerrain* gTerrain = nullptr;
cSTETerrainView3D* gView = nullptr;

struct Buffer : IPixelBuffer {
    int Width() const override { return 0x101; }
    int Height() const override { return 16; }
    std::uint32_t Pixel(int x, int y) const override { return 0x204060u + static_cast<std::uint32_t>(x * 3 + y * 5); }
};
struct Host : ITerrainViewHost {
    std::vector<std::uint32_t> textures = {1, 2, 3};
    std::uint32_t light = 1;
    mutable int late = 0;   // so many questions for a texture find none
    std::set<std::uint32_t> told;   // the drawing's table
    static int Id(std::uint32_t instance, int sub) { return static_cast<int>(instance * 4 + 1000) + sub; }
    const std::vector<std::uint32_t>& TexturesUsedInTerrainType(int) const override { return textures; }
    std::shared_ptr<TerrainTextureBinding> LoadTerrainTexture(std::uint32_t instance) override {
        auto binding = std::make_shared<TerrainTextureBinding>();
        if (platform::SimThreadActive()) told.insert(instance);   // as app/NativeTerrainView.cpp
        if (!DrawnIds(instance, binding->ids)) return nullptr;
        return binding;
    }
    static bool DrawnIds(std::uint32_t instance, std::vector<int>& ids) {
        if (instance == 0x103) return false;   // the base texture is taken
        ids = {Id(instance, 0), Id(instance, 1)};
        return true;
    }
    bool DrawnTexture(std::uint32_t instance, std::vector<int>& ids) const override {
        if ((late > 0 && late--) || !told.count(instance)) return false;
        DrawnIds(instance, ids);
        return true;
    }
    std::shared_ptr<TerrainTextureBinding> LoadGridTexture() override { return LoadTerrainTexture(900); }
    std::shared_ptr<TerrainTextureBinding> LoadWaterTexture(int zoom, bool) override { return LoadTerrainTexture(500 + static_cast<std::uint32_t>(zoom)); }
    std::shared_ptr<IPixelBuffer> GetBuffer(std::uint32_t, int) override { return std::make_shared<Buffer>(); }
    bool pipes = false;   // the view of the pipes; what they are changes with every tick
    std::uint32_t laid = 1;
    unsigned Pipe(int x, int z) const {
        platform::AssertNotPreparing("pipes");
        return (static_cast<std::uint32_t>(x * 7919 + z * 104729) + laid) * 2654435761u >> 8;
    }
    bool GetBoolPlumbingDisplay() const override { return pipes; }
    std::uint8_t PlumbingCellFlags(int x, int z) const override { return Pipe(x, z) & 15; }
    bool PlumbingQuery58(int x, int z) const override { return Pipe(x, z) & 16; }
    bool PlumbingQuery40(int x, int z) const override { return Pipe(x, z) & 32; }
    bool NetworkHiddenTriangles(int x, int z, bool& flipped, bool& even, bool& odd) const override {
        flipped = Pipe(x, z) & 64; even = Pipe(x, z) & 128; odd = Pipe(x, z) & 256;
        return Pipe(x, z) & 512;
    }
    bool CellHasOccupantType(int x, int z, std::uint32_t, bool& listOk) const override { listOk = Pipe(x, z) & 1024; return Pipe(x, z) & 2048; }
    bool HasTuningExemplar() override { platform::AssertNotPreparing("tuning"); return false; }
    bool HasLighting() const override { return true; }
    void GetPointLight(const float*, const float*, std::uint8_t out[3]) const override { out[0] = static_cast<std::uint8_t>(light); out[1] = 20; out[2] = 30; }
    void GetNormalLight(const float n[3], float rgba[4]) const override {
        platform::AssertNotPreparing("light");
        for (int i = 0; i < 3; ++i) rgba[i] = static_cast<float>(light % 64) / 80.0f + n[i] * 0.1f + 0.1f;
        rgba[3] = 1.0f;
    }
    void ApplyTerrainLighting(const TerrainRect& r) override {
        for (int z = r.top; z <= r.bottom; ++z)
            for (int x = r.left; x <= r.right; ++x)
                for (int i = 0; i < 6; ++i)
                    gTerrain->Vertices()[static_cast<std::size_t>(gTerrain->GetVertIndex(x, z))].surface[i] = static_cast<std::uint8_t>(light * 7 + static_cast<std::uint32_t>(x + z * 3 + i * 11));
        gTerrain->Note(scene::kPartColours, r);
    }
};

struct Recorder : ITerrainDrawContext {
    TerrainFrustumPlanes frustum;
    int zoom = 0, rotation = 0, pass = 0, depthOffset = 0;
    std::uint64_t hash = 14695981039346656037ull;
    std::size_t draws = 0;
    Recorder(int z, int r, bool part) : zoom(z), rotation(r) {
        frustum.minZ = part ? 200.0f : -50.0f; frustum.maxZ = part ? 700.0f : 2000.0f;
        frustum.leftOrigin[0] = part ? 300.0f : -10.0f; frustum.leftDir[1] = 1;
        frustum.rightOrigin[0] = 5000; frustum.rightDir[1] = 1;
        frustum.planeB = 1; frustum.planeD = 100000;
    }
    void Add(const void* data, std::size_t bytes) {
        for (std::size_t n = 0; n < bytes; ++n) hash = (hash ^ static_cast<const std::uint8_t*>(data)[n]) * 1099511628211ull;
    }
    int Zoom() const override { return zoom; }
    int Rotation() const override { return rotation; }
    int Pass() const override { return pass; }
    int DepthOffset() const override { return depthOffset; }
    void SetDepthOffset(int o) override { depthOffset = o; }
    bool DrawEnabled() const override { return true; }
    void EnableVertexColors(bool, bool) override {}
    const TerrainFrustumPlanes& DrawFrustum() const override { return frustum; }
    const TerrainFrustumPlanes& ViewFrustum() const override { return frustum; }
    void GetVisibleEdges(int& a, int& b) const override { a = 5; b = 4; }
    void SetTexture(int id, int) override { Add(&id, sizeof id); }
    void SetVertexBuffer(int format, int count, const void* v) override {
        Add(v, static_cast<std::size_t>(count) * (format == 0xb ? sizeof(TerrainSurfacePoint) : format == 10 ? sizeof(TerrainBorderPoint) : sizeof(TerrainWaterBoxPoint)));
    }
    void SetIndexBuffer(int count, const std::uint16_t* i) override { Add(i, static_cast<std::size_t>(count) * sizeof *i); }
    void DrawPrimsIndexed(int, int first, int count) override { Add(&first, sizeof first); Add(&count, sizeof count); ++draws; }
    void DrawPrims(int, int format, int count, const void* v) override { SetVertexBuffer(format, count, v); ++draws; }
};
std::uint64_t Draw(int zoom, int rotation, bool part) {
    for (TerrainSurfacePoint& p : cSTETerrainView3D::S().points) p.diffuse[3] = 0;   // left by the draw before where no triangle uses it
    Recorder dc(zoom, rotation, part);
    for (dc.pass = 0; dc.pass < 2; ++dc.pass) CHECK(gView->Update(dc));
    CHECK(dc.draws > 0);
    return dc.hash;
}

// One change of the city, with the lock: what the game's code writes, and the messages and calls that go with it.
struct City {
    Host& host;
    Random random{77};
    void Message(std::uint32_t type, const TerrainRect& r) {
        TerrainViewMessage m;
        m.type = type;
        m.data1 = static_cast<std::uint32_t>(r.left) << 16 | static_cast<std::uint32_t>(r.right);
        m.data2 = static_cast<std::uint32_t>(r.top) << 16 | static_cast<std::uint32_t>(r.bottom);
        gView->DoMessage(m);
    }
    TerrainRect Rect(int side) {
        const int x = random(kCells), z = random(kCells);
        return {x, z, std::min(x + random(side), kCells), std::min(z + random(side), kCells)};
    }
    template <class Fn>
    static void Each(const TerrainRect& r, Fn&& fn) {
        for (int z = r.top; z <= r.bottom; ++z)
            for (int x = r.left; x <= r.right; ++x) fn(static_cast<std::size_t>(gTerrain->GetVertIndex(x, z)));
    }
    void Change() {
        ++host.laid;
        cSTETerrain& t = *gTerrain;
        const TerrainRect all{0, 0, kCells, kCells}, r = Rect(12);
        const auto x = static_cast<std::uint32_t>(random(kCells)), z = static_cast<std::uint32_t>(random(kCells));
        switch (random(13)) {
        case 0: case 1:   // terraform
            Each(r, [&](std::size_t i) { t.SetAltitude(static_cast<std::int32_t>(i), static_cast<float>(random(400)) * 0.5f); });
            t.RecomputeWaterLevel(r);
            t.FindMinAndMaxHeights();
            Message(0x278e6003, r);
            Message(0x678e6e3a, r);
            gView->SetLightingUpdateRect(&r);
            break;
        case 2:   // a flood
            Each(r, [&](std::size_t i) { t.WaterDepth()[i] = static_cast<float>(random(20)); });
            t.Note(scene::kPartWater, r);
            Message(0x678e6e3a, r);
            break;
        case 3: t.HideTerrainCell(x, z, random(2) == 0); break;
        case 4: t.HideEvenTriangle(x, z, random(2) == 0); break;
        case 5: t.FlipInternalTriangulation(x, z, random(2) == 0); break;
        case 6: case 7:   // a season
            Each(r, [&](std::size_t i) {
                for (int layer = 0; layer < 3; ++layer) {
                    const auto key = static_cast<std::uint16_t>(random(4) | random(2) << 12);
                    std::memcpy(&t.Vertices()[i].surface[6 + layer * 4], &key, 2);
                    t.Vertices()[i].surface[8 + layer * 4] = static_cast<std::uint8_t>(random(256));
                }
            });
            t.Note(scene::kPartLayers, r);
            if (!cSTETerrainView3D::Follows()) cSTETerrainView3D::MarkTextureSpanInfoDirty(r.top - 1, r.bottom);
            break;
        case 8: gView->LevelCell(static_cast<int>(x) % 9, static_cast<int>(z) % 9 + 28, static_cast<float>(random(90))); break;
        case 9: gView->RemoveCellLevelling(static_cast<int>(x) % 9, static_cast<int>(z) % 9 + 28); break;
        case 10: {   // dusk
            ++host.light;
            TerrainViewMessage night;
            night.type = 0xc9da96ea;
            const float factor = static_cast<float>(random(100)) / 100.0f;
            std::memcpy(&night.data2, &factor, 4);
            gView->DoMessage(night);
            break;
        }
        case 11:
            if (random(4)) break;
            t.SetSeaLevel(static_cast<float>(40 + random(40)));
            Message(0x278e6003, all);
            Message(0x678e6e3a, all);
            break;
        case 12:
            if (random(3) == 0) t.SetTerrainTypeRaw(random(3));
            else gView->SetDisplayGridFlag(random(2) == 0);
            break;
        }
    }
};
struct Hooks : platform::CityWorkerHooks {
    explicit Hooks(City& c) : city(c) {}
    City& city;
    int ticks = 0;
    bool CanTick() override { return true; }
    double next = 0;   // some pictures shall find nothing changed
    double MsUntilTick() override { return std::max(0.0, next - platform::PerfNowMs()); }
    std::uint32_t Tick(std::uint32_t) override { ++ticks; city.Change(); next = platform::PerfNowMs() + 0.4; return 0; }
};
}  // namespace

int main() {
    Host host;
    City city{host};
    Random random{5};
    cSTETerrain terrain;
    terrain.AddRef();
    gTerrain = &terrain;
    TerrainTuning tuning;
    tuning.seaLevel = 50.0f;
    tuning.minSeaLevel = 0.0f;
    tuning.maxSeaLevel = 200.0f;
    terrain.Init(kCells, kCells, tuning);
    const TerrainRect all{0, 0, kCells, kCells};
    City::Each(all, [&](std::size_t i) { terrain.SetAltitude(static_cast<std::int32_t>(i), static_cast<float>(random(200))); });
    terrain.RecomputeWaterLevel(all);
    terrain.FindMinAndMaxHeights();
    cSTETerrainView3D::StaticInit(&host);
    cSTETerrainView3D view(&host);
    gView = &view;
    CHECK(view.Init(&terrain));
    terrain.SetCellChangedCallback([](std::uint32_t z, std::uint32_t x) {
        if (!cSTETerrainView3D::Follows()) gView->SetTriangleIndicesForCell(static_cast<int>(z), static_cast<int>(x));
    });
    for (int i = 0; i < 60; ++i) city.Change();   // without the mod's scene
    Draw(0, 0, false);

    Hooks hooks(city);
    platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
    cSTEOverlayManager* const none[scene::kGroundLayers] = {};
    unsigned late = 0, prepared = 0;
    int followed = 0, free = 0;
    for (int life = 0; life < 2; ++life) {   // the scene goes and comes while the view stands
        auto* ground = new cGroundScene(terrain, none);
        cSTETerrainView3D::SetFeed(&ground->feed);
        int zoom = 0, rotation = 0;
        {   // A load: the view draws from the copy from its end on, before anything is in that; until then what else asks it is told by the
            // terrain. The first packet has it all.
            view.Follow(&ground->drawing);
            bool same = true;
            for (std::uint32_t z = 0; z < 8; ++z)
                for (std::uint32_t x = 0; x < 8; ++x) same &= cSTETerrainView3D::Flipped(&terrain, x, z) == terrain.IsTriangulationFlipped(x, z);
            CHECK(same && !ground->drawing.HasTerrain());
            ground->Extract({}, {}, nullptr, view.CityState(zoom, rotation));
            ground->drawing.Prepare();
            view.TakeGround();
            const char* what = "";
            int x = 0, z = 0;
            CHECK(ground->drawing.HasTerrain() && view.DifferencesFromTerrain(what, x, z) == 0);
            std::uint64_t first = 0;
            hooks.next = platform::PerfNowMs() + 60000;   // the city stands still
            {   // Its textures were loaded by the city before, without a simulation thread (a tutorial city), and nobody has the city to load them now.
                const WithoutCity away;
                const platform::CityFreePart part;
                first = Draw(zoom, rotation, false);
            }
            hooks.next = 0;
            view.Follow(nullptr);
            CHECK(Draw(zoom, rotation, false) == first);
        }
        for (int picture = 0; picture < 220; ++picture) {
            if (random(12) == 0) zoom = random(5);
            if (random(12) == 0) rotation = random(4);
            if (random(20) == 0) host.late = random(3);
            const scene::TerrainState state = view.CityState(zoom, rotation);
            ground->Extract({}, {}, nullptr, state);
            {
                const WithoutCity away;
                const platform::CityFreePart part;
                free += away.Open();
                ground->drawing.Prepare();
                view.TakeGround();
                if (random(4) == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            if (random(5) == 0) city.Change();     // a tool of the main thread, between the packet and the draw
            if (random(25) == 0) zoom = random(5);
            const bool copy = ground->CatchUp(view.CityState(zoom, rotation));
            CHECK(copy);
            view.Follow(copy ? &ground->drawing : nullptr);
            followed += cSTETerrainView3D::Follows();
            const char* what = "";
            int x = 0, z = 0;
            if (const std::size_t n = view.DifferencesFromTerrain(what, x, z)) {
                std::printf("FAIL picture %d: %zu differences, the first: %s at %d, %d\n", picture, n, what, x, z);
                ++failures;
            }
            host.late = 0;
            const bool part = random(2) == 0;
            const std::uint64_t drawn = Draw(zoom, rotation, part);
            if (random(6) == 0) {   // the same live, which is also what a lost copy falls back to
                view.Follow(nullptr);
                if (Draw(zoom, rotation, part) != drawn) {
                    std::printf("FAIL picture %d: drawn live it differs\n", picture);
                    ++failures;
                }
                if (random(2)) city.Change();
            }
            if (failures > 10) break;
        }
        {   // The changes went over the link's limit: a picture is drawn live, and by its end the view goes by the copy again, older as that is. The
            // next packet has it all; a cell that was levelled for the live picture and no longer is stands level nowhere.
            view.RemoveCellLevelling(40, 5);
            ground->drawing.link.Remove(ground->drawing.link.Insert(new scene::LightResource, 1u << 30));
            CHECK(!ground->CatchUp(view.CityState(zoom, rotation)));
            view.Follow(nullptr);
            view.LevelCell(40, 5, 77.0f);
            Draw(zoom, rotation, false);
            view.Follow(&ground->drawing);
            view.RemoveCellLevelling(40, 5);
            city.Change();
            ground->Extract({}, {}, nullptr, view.CityState(zoom, rotation));
            std::uint64_t copied = 0;
            {
                const WithoutCity away;
                const platform::CityFreePart part;
                CHECK(ground->drawing.Take());
                view.TakeGround();
                copied = Draw(zoom, rotation, false);
            }
            CHECK(ground->CatchUp(view.CityState(zoom, rotation)));
            view.TakeGround();
            const char* what = "";
            int x = 0, z = 0;
            CHECK(view.DifferencesFromTerrain(what, x, z) == 0 && copied != 0);
            if (*what) std::printf("over the limit: %s at %d, %d\n", what, x, z);
        }
        {   // Another night's water: with the daylight of the picture before, all is drawn as in that one.
            const auto packet = [&](float night) {
                hooks.next = platform::PerfNowMs() + 60000;   // the city stands still
                TerrainViewMessage message;
                message.type = 0xc9da96ea;
                std::memcpy(&message.data2, &night, 4);
                view.DoMessage(message);
                ground->drawing.link.Insert(new scene::LightResource, sizeof(scene::LightResource));   // (no lighting manager here)
                ground->Extract({}, {}, nullptr, view.CityState(zoom, rotation));
                const platform::CityFreePart part;
                ground->drawing.Prepare();
                view.TakeGround();
                return Draw(zoom, rotation, false);
            };
            cSTETerrainView3D::S().waterNightColorAdjustment[0] = 0.5f;
            view.Follow(&ground->drawing);
            const std::uint64_t dusk = packet(0.25f);
            const scene::Daylight day = ground->drawing.Day();
            const std::uint64_t night = packet(0.75f);
            ground->drawing.HoldDaylight(&day);
            const std::uint64_t held = Draw(zoom, rotation, false);
            ground->drawing.HoldDaylight(nullptr);
            CHECK(day.night == 0.25f && dusk != night && held == dusk && Draw(zoom, rotation, false) == night);
            hooks.next = 0;
        }
        // The pipes: drawn without the city, while it changes, as they are with it, from the cells that went with the packet.
        host.pipes = true;
        int changed = 0;
        for (int picture = 0; picture < 40; ++picture) {
            zoom = picture / 4 % 5;
            const bool part = picture % 2 == 0;
            ++host.laid;
            const scene::TerrainState state = view.CityState(zoom, rotation);
            view.TakePipes(all);
            ground->Extract({}, {}, nullptr, state);
            ground->drawing.Prepare();
            view.TakeGround();
            CHECK(ground->CatchUp(view.CityState(zoom, rotation)));
            view.Follow(&ground->drawing);
            const std::uint64_t locked = Draw(zoom, rotation, part);
            const std::uint32_t laid = host.laid;
            {
                const WithoutCity away;
                const platform::CityFreePart open;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                CHECK(Draw(zoom, rotation, part) == locked);
            }
            changed += host.laid != laid;
        }
        {   // Paused, all are taken and then all change. Only the cells in view and a few around them are asked for; a view that has jumped shows
            // what changed there with the next packet, and hears which places that is.
            const auto packet = [&](const TerrainRect& seen) {
                const scene::TerrainState state = view.CityState(zoom, rotation);
                const std::vector<TerrainRect> places = view.TakePipes(seen);
                ground->Extract({}, {}, nullptr, state);
                ground->drawing.Prepare();
                view.TakeGround();
                return places;
            };
            const auto copied = [&] { const platform::CityFreePart part; return Draw(zoom, rotation, true); };   // rows 12 to 44, from column 19
            packet(all);
            view.Follow(&ground->drawing);
            const std::uint64_t old = copied();
            host.laid += 7;
            const std::uint64_t now = Draw(zoom, rotation, true);   // with the city
            for (const TerrainRect& place : packet({0, 50, 1, 60})) CHECK(place.right < 18 && place.top >= 34 && place.left <= place.right && place.right / 32 == place.left / 32);
            const std::uint64_t before = copied();
            CHECK(old != now && before != now);
            const std::vector<TerrainRect> places = packet({19, 12, kCells, 44});
            CHECK(copied() == now);
            TerrainRect whole{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
            for (const TerrainRect& r : places) whole = {std::min(whole.left, r.left), std::min(whole.top, r.top), std::max(whole.right, r.right), std::max(whole.bottom, r.bottom)};
            CHECK(places.size() == 6 && whole.left <= 19 && whole.top <= 12 && whole.right >= kCells - 2 && whole.bottom >= 44);
            CHECK(packet(all).size() > 0 && packet(all).empty() && !ground->feed.any);
        }
        host.pipes = false;
        CHECK(changed > 10);
        late += ground->terrainCount.live;
        prepared += ground->terrainCount.prepared;
        cSTETerrainView3D::SetFeed(nullptr);
        delete ground;
        for (int i = 0; i < 20; ++i) city.Change();
        const char* what = "";
        int x = 0, z = 0;
        view.CityState(zoom, rotation);
        Draw(zoom, rotation, false);
        CHECK(view.DifferencesFromTerrain(what, x, z) == 0);
        if (*what) std::printf("live: %s at %d, %d\n", what, x, z);
    }
    // the terrain's last holder lets it go before the scene does, as at every quit from a city (seen by the address check)
    auto* gone = new cSTETerrain();
    gone->AddRef();
    CHECK(gone->Init(4, 4));
    auto* last = new cGroundScene(*gone, none);
    gone->Release();
    delete last;
    platform::CityShutdownRelease();
    CHECK(free > 0 && followed > 0 && hooks.ticks > 100 && late > 0 && prepared > 0);
    std::printf("terrain scene: %d ticks, %u draws as prepared, %u with later changes\n", hooks.ticks, prepared, late);

    view.Shutdown();
    cSTETerrainView3D::StaticShutdown();
    std::printf(failures ? "sc4_terrainscene: %d FAILED\n" : "sc4_terrainscene: all ok\n", failures);
    return failures ? 1 : 0;
}
