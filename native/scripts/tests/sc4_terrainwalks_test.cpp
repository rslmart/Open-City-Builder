// The picks on the drawing's copy of the ground (scene::GroundDrawing::Surface) against the same picks on the live terrain, and when
// the copy is not used: a packet not prepared yet, or a tile that never came.
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <thread>

#include "app/NativeGroundScene.h"
#include "platform/CityLock.h"
#include "s3d/Camera.h"
#include "sc4/CameraControl.h"
#include "sc4/GroundScene.h"
#include "sc4/TerrainWalks.h"
#include "sc4/cSTETerrainView3D.h"
#include "city_owner.h"

using namespace sc4;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct NoHost : ITerrainViewHost {
    std::vector<std::uint32_t> none;
    const std::vector<std::uint32_t>& TexturesUsedInTerrainType(int) const override { return none; }
    std::shared_ptr<TerrainTextureBinding> LoadTerrainTexture(std::uint32_t) override { return nullptr; }
    std::shared_ptr<TerrainTextureBinding> LoadWaterTexture(int, bool) override { return nullptr; }
    std::shared_ptr<TerrainTextureBinding> LoadGridTexture() override { return nullptr; }
    std::shared_ptr<IPixelBuffer> GetBuffer(std::uint32_t, int) override { return nullptr; }
    bool HasTuningExemplar() override { return false; }
    bool ReadTuningFloat(std::uint32_t, float&) override { return false; }
    bool ReadTuningFloatVector(std::uint32_t, std::vector<float>&) override { return false; }
    bool HasLighting() const override { return false; }
    void GetPointLight(const float*, const float*, std::uint8_t out[3]) const override { out[0] = out[1] = out[2] = 0; }
    void ApplyTerrainLighting(const TerrainRect&) override {}
    void RegisterMessage(std::uint32_t) override {}
    void RedisplayTerrain(const TerrainRect&) override {}
    bool GetBoolPlumbingDisplay() const override { return false; }
};

void Picture(cGroundScene& ground) {
    ground.Extract({}, {}, nullptr);
    CHECK(!ground.HasSurface());   // sent, but not prepared: the live terrain is asked
    platform::CityFreePart part;
    ground.drawing.Prepare();   // a read of the city here aborts
}

// The simulation thread, with one extraction for each time it is asked.
struct Extraction final : platform::CityWorkerHooks {
    cGroundScene& ground;
    std::atomic<bool> wanted{false};
    explicit Extraction(cGroundScene& g) : ground(g) {}
    bool CanTick() override { return wanted; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        ground.Extract({}, {}, nullptr);
        wanted = false;
        return 0;
    }
    void Run() {
        wanted = true;
        const WithoutCity window;
        for (int i = 0; i < 5000 && wanted; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(!wanted);
    }
};

struct Answers { int dry = 0, wet = 0, wetter = 0, marched = 0, flipped = 0, edge = 0; };

// Many slanted rays, some of which start or end outside the city: every answer is the same to the bit.
Answers Compare(cSTETerrain& terrain, cSTETerrainView3D& view, cGroundScene& ground) {
    Answers n;
    CHECK(ground.HasSurface());
    const auto copy = ground.drawing.CurrentSurface();
    for (int i = 0; i < 6000; ++i) {
        const float to[3] = {static_cast<float>(i * 37 % 1240) - 60.0f, 20.0f, static_cast<float>(i * 101 % 1250) - 65.0f};
        const float dir[3] = {static_cast<float>(i % 7 - 3) * 0.3f, -0.2f - static_cast<float>(i % 5) * 0.2f, static_cast<float>(i % 11 - 5) * 0.2f};
        const float from[3] = {to[0] - dir[0] * 900.0f, to[1] - dir[1] * 900.0f, to[2] - dir[2] * 900.0f};
        float dryY = 0.0f;
        for (bool water : {false, true}) {
            float live[3] = {}, painted[3] = {};
            int cell[2] = {};
            const bool hit = view.Pick(from, dir, live, water);
            CHECK(PickCells(copy, from, dir, painted, water, cell) == hit && std::memcmp(live, painted, sizeof live) == 0);
            if (!hit) continue;
            ++(water ? n.wet : n.dry);
            if (!water) dryY = live[1];
            else if (live[1] > dryY + 1.0f) ++n.wetter;
            n.flipped += copy.Flipped(cell[0], cell[1]);
            n.edge += cell[0] == 0 || cell[1] == 0 || cell[0] == copy.CellsX() - 1 || cell[1] == copy.CellsZ() - 1;
        }
        cS3DVector3 live{0, 0, 0}, painted{0, 0, 0};
        const cS3DVector3 origin{from[0], from[1], from[2]}, direction{dir[0], dir[1], dir[2]};
        const bool hit = MarchDown(copy.CellsX(), copy.CellsZ(), [&](float x, float z) { return terrain.GetAltitude(x, z); }, origin, direction, live);
        CHECK(MarchDown(copy.CellsX(), copy.CellsZ(), [&](float x, float z) { return AltitudeBetween(copy, x, z); }, origin, direction, painted) == hit);
        CHECK(std::memcmp(&live, &painted, sizeof live) == 0);
        n.marched += hit;
    }
    return n;
}

// A 1024 city's camera has its eye 16384 m out (app/NativeCityView.cpp): looking near the north edge, the ray through the view's
// middle walks 861 cells from there to the ground, past the walk's old limit of 768.
void GiantCity() {
    cSTETerrain terrain;
    terrain.AddRef();
    CHECK(terrain.Init(1024, 1024));
    for (auto& vertex : terrain.Vertices()) vertex.altitude = 270.0f;
    const float size = 1024.0f * 16.0f, at = 128.0f * 16.0f + 8.0f;   // the middle of cell 128,128
    s3d::cS3DCamera camera;
    camera.AddRef();   // ours: the control's reference is not the last one
    cSC4CameraControl control;
    control.SetDistance(size);
    control.SetCitySize(size, size);
    control.Init({at, 270.0f, at}, &camera);
    control.SetViewportSize(1024, 768);
    CHECK(control.SetZoomAndRotation(3, 0));
    cS3DVector3 origin, direction;
    CHECK(camera.GetEyeRay({512.0f, 384.0f}, origin, direction));
    float hit[3] = {};
    int cell[2] = {};
    CHECK(PickCells(LiveSurface(terrain), &origin.x, &direction.x, hit, false, cell) && cell[0] == 128 && cell[1] == 128);
}

}  // namespace

int main() {
    platform::MarkMainThread();
    GiantCity();
    cSTETerrain terrain;
    terrain.AddRef();
    CHECK(terrain.Init(70, 70));   // 71 x 71 vertices: three tiles a side, the last ones not full
    for (int z = 0; z <= 70; ++z)
        for (int x = 0; x <= 70; ++x) {
            const auto at = static_cast<std::size_t>(terrain.GetVertIndex(x, z));
            terrain.Vertices()[at].altitude = 40.0f + 30.0f * std::sin(static_cast<float>(x) * 0.31f) + 25.0f * std::cos(static_cast<float>(z) * 0.23f);
            terrain.WaterDepth()[at] = 30.0f - terrain.Vertices()[at].altitude;   // a sea at 30 m
        }
    terrain.AltitudesChanged();
    NoHost host;
    cSTETerrainView3D view(&host);
    view.Init(&terrain);
    cGroundScene ground(terrain, {nullptr, nullptr, nullptr, nullptr, nullptr});
    Picture(ground);
    Answers n = Compare(terrain, view, ground);
    CHECK(n.dry > 1000 && n.wet > 1000 && n.wetter > 100 && n.marched > 1000 && n.edge > 50 && n.flipped == 0);

    // Hills, diagonals and water change: the next picture has them.
    for (std::uint32_t z = 0; z < 70; ++z)
        for (std::uint32_t x = z % 2; x < 70; x += 2) (z < 35 ? terrain.FlipInternalTriangulation(x, z, true) : terrain.FlipExternalTriangulation(x, z, true));
    terrain.SetAltitudeAtVertex(33, 40, 180.0f);
    for (float& depth : terrain.WaterDepth()) depth += 6.0f;
    terrain.Note(scene::kPartWater, {0, 0, 70, 70});
    Picture(ground);
    n = Compare(terrain, view, ground);
    CHECK(n.flipped > 1000 && n.wetter > 100);

    // A packet of the simulation thread's step: the last picture's ground answers until it is prepared, then the new one does.
    Extraction step(ground);
    platform::CityStartWorker(platform::SimThreadMode::Normal, &step);
    terrain.SetAltitudeAtVertex(20, 20, 150.0f);
    step.Run();
    CHECK(ground.HasSurface());
    ground.drawing.Prepare();
    Compare(terrain, view, ground);
    {   // Without the city the main thread has the copy, whatever it does; with it the live terrain, but for a paint. Under a packet that lists
        // nothing (the changes went over the limit twice, and nobody took the whole one between) there is no ground until the next whole one: the
        // tiles are then of one moment and the packet's range of heights of another.
        native::g_groundScene = &ground;
        const auto away = [&](bool there) {
            const float highest = terrain.MaxHeight(), altitude = terrain.GetAltitudeAtVertex(50, 50);
            const WithoutCity window;
            const auto copy = native::PaintedGround();
            CHECK(window.Open() && native::GroundIsAway() && copy.has_value() == there);
            if (copy) CHECK(copy->CellsX() == 70 && copy->Altitude(50, 50) == altitude && copy->in.highest == highest);
        };
        const auto over = [&] { ground.drawing.link.Remove(ground.drawing.link.Insert(new scene::LightResource, 1u << 30)); };
        CHECK(!native::GroundIsAway() && !native::PaintedGround());
        away(true);
        over();
        step.Run();
        CHECK(!ground.drawing.link.Lost());
        const float before = terrain.MaxHeight();
        terrain.SetAltitudeAtVertex(50, 50, 900.0f);   // or as high as it may be
        terrain.FindMinAndMaxHeights();   // as the terrain's tools do
        CHECK(terrain.MaxHeight() > before);
        over();
        ground.Extract({}, {}, nullptr);
        ground.drawing.Prepare();
        CHECK(ground.drawing.link.Lost() && !ground.HasSurface());
        away(false);
        Picture(ground);
        Compare(terrain, view, ground);
        away(true);
        ground.drawing.Drop();
        away(false);   // as before a city's first picture: no ground, and not the live one
        native::g_groundScene = nullptr;
    }
    step.Run();
    ground.Outdated();   // the city goes before it is read
    ground.drawing.Prepare();
    CHECK(!ground.HasSurface());
    platform::CityShutdownRelease();

    std::printf(failures ? "sc4_terrainwalks: %d FAILED\n" : "sc4_terrainwalks: all ok\n", failures);
    return failures ? 1 : 0;
}
