// The model shadows' overlay manager (app/NativeShadowOverlay): a building's shadow is drawn in the city's frame and, as the
// original's (static land manager 0, CreateOccupantShadow 0x100313fdb), in a region thumbnail's frame. Then the built-in mod
// "keptshadows": one check per input that must drop the kept arrays, all under SC4_SHADOWCHECK, which compares them with fresh ones.
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <cstddef>
#include <vector>

#include "app/NativeDecalOverlay.h"
#include "app/NativeGroundScene.h"
#include "app/NativeModelMaker.h"
#include "app/NativeRenderProperties.h"
#include "app/NativeShadowOverlay.h"
#include "app/NativeTerrainView.h"
#include "platform/CityLock.h"
#include "fake_gdriver.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/CellTextureModel.h"
#include "sc4/DrawContext.h"
#include "sc4/LightingManager.h"
#include "sc4/ModelMaker.h"
#include "sc4/OverlayManager.h"
#include "sc4/Render3D.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/cSTETerrain.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static cSC4LightingManager* g_lighting = nullptr;
static bool g_keptShadows = false, g_culled = false;
static std::int32_t g_colStart[16] = {}, g_colEnd[16] = {};   // the terrain view's tables
static cSTEOverlayManager *g_landDecals = nullptr, *g_waterDecals = nullptr;
static int g_held = 0;   // the model textures that shadows hold
namespace native {
void HoldModelTexture(std::uint64_t, int by) { g_held += by; }
cSC4LightingManager* LightingManager();
cSC4LightingManager* LightingManager() { return g_lighting; }
static int g_masksLoaded = 0;
unsigned int FshTextureId(unsigned int, unsigned int) { return ++g_masksLoaded, 9; }   // the soft-edge mask
bool TerrainViewCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) {
    if (!g_culled) return false;   // draw everything
    rowBegin = 0; rowEnd = 16; colStart = g_colStart; colEnd = g_colEnd;
    return true;
}
cSTEOverlayManager* DecalOverlayManager(int index) { return index == 0 ? g_landDecals : index == 1 ? g_waterDecals : nullptr; }
bool BuiltinModOn(const char* key) { return g_keptShadows && std::strcmp(key, "keptshadows") == 0; }
}  // namespace native

namespace {

// 16 x 16 flat cells of 16 m.
struct FlatTerrain final : ILightingTerrain {
    void AddRef() override {}
    void Release() override {}
    bool IsInitialized() override { return true; }
    float CellSize() override { return 16.0f; }
    int CellCountX() override { return 16; }
    int CellCountZ() override { return 16; }
    void GetAltitudes(const SC4RectInt& rect, float* out, std::ptrdiff_t rowStride, std::ptrdiff_t colStride) override {
        for (int z = rect.top; z <= rect.bottom; ++z)
            for (int x = rect.left; x <= rect.right; ++x) out[(z - rect.top) * rowStride + (x - rect.left) * colStride] = 0.0f;
    }
    void TerrainNormal(float, float, cS3DVector3& out) override { out = {0.0f, 1.0f, 0.0f}; }
    void DoLighting(const SC4RectInt&) override {}
    void RedisplayTerrain(bool, bool, const SC4RectInt&, std::uint32_t) override {}
};

struct QuietServer final : cIGZMessageServer2 {   // SetTimeOfDay works the night fade out only with a message server
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool MessageSend(cIGZMessage2*) override { return true; }
    bool MessagePost(cIGZMessage2*, bool) override { return true; }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
};

struct LightHost final : ILightingHost {
    QuietServer server;
    FlatTerrain terrain;
    cSC4RenderProperties properties;
    cSCPropertyHolder* holder = new cSCPropertyHolder();
    LightHost() { holder->AddRef(); }
    ~LightHost() override { holder->Release(); }
    cISCPropertyHolder* LightingProperties() override { holder->AddRef(); return holder; }
    cIGZMessageServer2* MessageServer() override { return &server; }
    ILightingTerrain* TerrainMap() override { return &terrain; }
    ILightingTerrain* Terrain() override { return &terrain; }
    SC4ViewUtilities* ViewUtilities() override { return nullptr; }
    cSC4RenderProperties* RenderProperties() override { return &properties; }
    int CurrentSeasonMonth() override { return 3; }
    void ForceFullRedraw() override {}
    ILightingColorMap* CreateColorMap(std::uint32_t) override { return nullptr; }
    bool OccupantHasNetworkFlag(cISC4Occupant*, std::uint32_t) override { return false; }
};

// Everything a picture hands to the driver: per draw the texture, the count and every byte of the vertices.
struct PictureDriver final : sc4test::FakeGDriver {
    std::vector<std::byte> picture;
    std::uint32_t stage = 0, wrapS = 0, wrapT = 0;   // of stage 0, and at every draw both 2: clamp
    unsigned unclamped = 0;
    void TexStage(std::uint32_t at) override { stage = at; }
    void TexParameter(gd::eGDTextureTarget, gd::eGDTextureParamType type, gd::eGDTextureParam value) override {
        if (stage == 0 && static_cast<int>(type) == 2) wrapS = static_cast<std::uint32_t>(value);
        if (stage == 0 && static_cast<int>(type) == 3) wrapT = static_cast<std::uint32_t>(value);
    }
    void InterleavedArrays(gd::eGDVertexFormat format, int stride, const void* data) override {
        FakeGDriver::InterleavedArrays(format, stride, data);
        data_ = static_cast<const std::byte*>(data);
    }
    void DrawArrays(gd::eGDPrimType primitive, int first, int count) override {
        FakeGDriver::DrawArrays(primitive, first, count);
        unclamped += wrapS != 2 || wrapT != 2;
        const std::uint32_t head[2] = {lastTexture, static_cast<std::uint32_t>(count)};
        const auto* h = reinterpret_cast<const std::byte*>(head);
        picture.insert(picture.end(), h, h + sizeof head);
        picture.insert(picture.end(), data_ + 32 * first, data_ + 32 * (first + count));
    }
private:
    const std::byte* data_ = nullptr;
};

// The simulation thread's tick (built-in mod "simthread"): it removes one shadow, as a demolished building does.
struct RemoveTick final : platform::CityWorkerHooks {
    std::uint32_t id = 0;
    bool done = false;
    bool CanTick() override { return !done; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        native::RemoveShadowOverlay(id);
        done = true;
        return 1;
    }
};

}  // namespace

// As PrepareScene does it: marked as preparing a picture, so any read of the city aborts.
void PrepareGround(sc4::cGroundScene& ground) {
    platform::CityFreePart part(false);
    ground.drawing.Prepare();
}

int main() {
    platform::MarkMainThread();
    setenv("SC4_SHADOWCHECK", "1", 1);
    setenv("SC4_SCENECHECK", "1", 1);
    LightHost host;
    SL::spRenderProperties = &host.properties;
    cSCPropertyHelp::SetPropertyValue(host.holder, kLightingPropSunDirection, 45.0f);
    cSCPropertyHelp::SetPropertyValue(host.holder, kLightingPropSunPitch, 30.0f);
    cSC4LightingManager lighting(&host);
    CHECK(lighting.Init());
    cRZMessage2Standard changed;
    changed.SetType(kLightingMessageTerrainChanged);
    lighting.DoMessage(&changed);
    lighting.DoZoomAndRotationChange(0, 0);
    g_lighting = &lighting;

    cSTETerrain terrain;
    CHECK(terrain.Init(16, 16));
    auto* render = new cSC43DRender();
    render->AddRef();
    native::AttachShadowOverlay(*render, terrain);

    // A 16 m wall in the middle of the city casts one shadow.
    std::uint32_t frame = 7;
    const CellTextureBinding binding{&frame, 1, false};
    const cS3DVector3 points[4] = {{-8.0f, 0.0f, 0.0f}, {8.0f, 0.0f, 0.0f}, {-8.0f, 16.0f, 0.0f}, {8.0f, 16.0f, 0.0f}};
    const cS3DVector2 uvs[4] = {{0.0f, 1.0f}, {1.0f, 1.0f}, {0.0f, 0.0f}, {1.0f, 0.0f}};
    cS3DBoundingBox box;
    box.min[0] = 120.0f; box.min[1] = 0.0f; box.min[2] = 128.0f;
    box.max[0] = 136.0f; box.max[1] = 16.0f; box.max[2] = 128.0f;
    cS3DTransform transform;
    transform.translation[0] = transform.translation[2] = 128.0f;
    transform.flags |= nS3D::kTransformTranslation;
    IShadowOverlay* overlay = native::TheShadowOverlay();
    CHECK(overlay != nullptr);
    CHECK(overlay && overlay->AddShadow(reinterpret_cast<std::uint64_t>(&binding), 4, points, uvs, box, transform) != 0xffffffffu);

    cISC4ViewObject3D* object = nullptr;
    for (int list = 0; list < 4; ++list)
        for (const auto& info : render->ViewObjects(list)) object = info.object;
    CHECK(object != nullptr);
    sc4test::FakeGDriver driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    if (object) {   // the first picture after a load is a step's: it loads the mask, for the drawing that plays it has no city
        platform::CityLockData().mode = platform::SimThreadMode::Normal;
        std::thread([&] { object->DrawViewObject(context); }).join();
        platform::CityLockData().mode = platform::SimThreadMode::Off;
        CHECK(native::g_masksLoaded == 1 && driver.drawArrayCalls == 0);
    }
    if (object) {
        object->DrawViewObject(context);
        CHECK(driver.drawArrayCalls == 1 && driver.lastDrawCount > 0);
        const int cityVertices = driver.lastDrawCount;
        host.properties.SetBoolValue(native::kRenderSnapshot, true);
        driver.drawArrayCalls = driver.lastDrawCount = 0;
        object->DrawViewObject(context);
        CHECK(driver.drawArrayCalls == 1 && driver.lastDrawCount == cityVertices);
    }

    CHECK(native::KeptShadows().pictures == 0);   // the mod is off: nothing was kept

    // The mod on, in another city of the same session. A dropped input rebuilds once, for its own reason, and the next picture keeps
    // the arrays; an input the arrays miss shows as a difference.
    cSTETerrain second;
    second.AddRef();
    TerrainTuning tuning;
    tuning.seaLevel = -10.0f;
    tuning.minSeaLevel = -100.0f;
    CHECK(second.Init(16, 16, tuning));
    host.properties.SetBoolValue(native::kRenderSnapshot, false);
    g_keptShadows = true;
    const native::KeptShadowStats& stats = native::KeptShadows();
    const auto rebuilds = [&](const char* cause) {
        const unsigned before = stats.rebuilds;
        object->DrawViewObject(context);
        const bool once = stats.rebuilds == before + 1 && std::strcmp(stats.cause, cause) == 0;
        object->DrawViewObject(context);
        if (!once || stats.rebuilds != before + 1 || stats.differences) std::printf("%s: %u rebuilds, cause %s, %u differences\n", cause, stats.rebuilds - before, stats.cause, stats.differences);
        return once && stats.rebuilds == before + 1 && stats.differences == 0;
    };
    for (int city = 0; object && city < 2; ++city) {   // twice: the second time everything but the city is as it was
        native::AttachShadowOverlay(*render, second);
        const auto add = [&] { return native::TheShadowOverlay()->AddShadow(reinterpret_cast<std::uint64_t>(&binding), 4, points, uvs, box, transform); };
        const std::uint32_t id = add();
        CHECK(rebuilds("first"));
        const std::uint32_t other = add();
        CHECK(rebuilds("shadows"));
        native::RemoveShadowOverlay(other);
        CHECK(rebuilds("shadows"));
        native::SetShadowOverlayEnabled(id, false);
        CHECK(rebuilds("shadows"));
        native::SetShadowOverlayEnabled(id, true);
        CHECK(rebuilds("shadows"));
        g_landDecals = new cSTEOverlayManager();   // the pre-built pieces' manager
        CHECK(rebuilds("shadows"));
        g_landDecals->Release();
        g_landDecals = nullptr;
        CHECK(rebuilds("shadows"));
        second.SetAltitude(second.GetVertIndex(8, 8), second.GetAltitudeAtVertex(8, 8) + 4.0f);
        CHECK(rebuilds("terrain"));
        second.FlipInternalTriangulation(8, 8, city == 0);
        CHECK(rebuilds("terrain"));
        CHECK(second.SetSeaLevel(second.GetSeaLevel() - 1.0f));
        CHECK(rebuilds("sea level"));
        lighting.DoZoomAndRotationChange(0, city + 1);
        CHECK(rebuilds("hill shadow"));
        LightingManagerTunables().nighttimeLight = {0.2f, 0.2f, 0.2f};
        lighting.ReadProperties();
        CHECK(rebuilds("hill shadow"));
        CHECK(lighting.SetTimeOfDay(0.0f) && lighting.NightShadowFade() > 0.0f);
        CHECK(rebuilds("night"));
        CHECK(lighting.SetTimeOfDay(12.0f));
        CHECK(rebuilds("night"));
        LightingManagerTunables().shadowStrength -= 0.1f;
        CHECK(rebuilds("colour"));
        host.properties.SetBoolValue(native::kRenderSnapshot, true);
        CHECK(rebuilds("snapshot"));
        host.properties.SetBoolValue(native::kRenderSnapshot, false);
        CHECK(rebuilds("snapshot"));
        for (std::int32_t& end : g_colEnd) end = 16;
        g_culled = true;
        CHECK(rebuilds("view"));
        g_colEnd[8] = 8;   // one row of the table, which changes in place
        CHECK(rebuilds("view"));
        g_culled = false;
        CHECK(rebuilds("view"));
        ++frame;
        CHECK(rebuilds("texture"));
    }

    // The ground's scene (built-in mod "simthread"): whatever changes, the picture is the serial path's to the byte. A change before the
    // packet is in the prepared arrays; one after it makes that picture a live one, and the next is prepared again.
    if (object) {
        g_keptShadows = false;
        native::AttachShadowOverlay(*render, second);
        g_landDecals = new cSTEOverlayManager();   // no terrain and no textures of its own: it only takes finished overlays
        g_waterDecals = new cSTEOverlayManager();
        native::g_groundScene = new cGroundScene(second, {native::ShadowOverlayManager(), g_landDecals, g_waterDecals, nullptr, nullptr});
        cGroundScene& ground = *native::g_groundScene;
        PictureDriver pictures;
        SC4DrawContext painter;
        painter.SetDriver(&pictures);
        painter.Init();
        std::vector<std::byte> before;
        const auto rows = [] {
            scene::ViewRows r;
            r.known = native::TerrainViewCullingInfo(r.rowBegin, r.rowEnd, r.colStart, r.colEnd);
            return r;
        };
        const auto extract = [&] { ground.Extract(native::NextShadowView(rows()), {}, g_lighting); };
        const auto draw = [&](bool prepared) {   // and compares with the picture without the scene
            const unsigned was = ground.shadowCount.prepared;
            pictures.picture.clear();
            object->DrawViewObject(painter);
            const std::vector<std::byte> drawn = pictures.picture;
            native::g_groundScene = nullptr;
            pictures.picture.clear();
            object->DrawViewObject(painter);
            native::g_groundScene = &ground;
            const bool good = drawn == pictures.picture && (ground.shadowCount.prepared == was + 1) == prepared && ground.shadowCount.differences == 0;
            if (!good) std::printf("scene: same %d, prepared %d, wanted %d (%s)\n", drawn == pictures.picture, ground.shadowCount.prepared == was + 1, prepared, ground.shadowCount.cause);
            before = drawn;
            return good;
        };
        const auto change = [&](const char* cause, auto&& fn) {   // before the packet, and again after it
            const std::vector<std::byte> old = before;
            fn(0);
            extract();
            PrepareGround(ground);
            bool good = draw(true) && before != old;
            extract();
            PrepareGround(ground);
            fn(1);
            good = draw(false) && std::strcmp(ground.shadowCount.cause, cause) == 0 && good;
            extract();
            PrepareGround(ground);
            return draw(true) && good;
        };
        const auto add = [&] { return native::TheShadowOverlay()->AddShadow(reinterpret_cast<std::uint64_t>(&binding), 4, points, uvs, box, transform); };
        std::uint32_t ids[2] = {};
        CHECK(change("overlays", [&](int n) { ids[n] = add(); }));
        CHECK(change("overlays", [&](int n) { native::SetShadowOverlayEnabled(ids[n], false); }));
        CHECK(change("overlays", [&](int n) { native::SetShadowOverlayEnabled(ids[n], true); }));
        CHECK(change("overlays", [&](int n) {   // a pre-built piece's shadow, on land and on water
            cS3DMatrix4 matrix;
            (n ? g_waterDecals : g_landDecals)->AddOverlay(native::ShadowOverlayManager()->Overlays()[0].texture, cRZRect{4, 4, 6, 6}, matrix, kOverlayFlagShadow);
        }));
        CHECK(change("overlays", [&](int n) { native::RemoveShadowOverlay(ids[n]); }));
        CHECK(change("overlays", [&](int n) { ids[n] = add(); }));   // in the free slots
        // Two pre-built pieces' shadows of two textures over each other, each in turn removed and added again as it was: its slot, its
        // texture and every value are the same, only which is the newer changes, and with it the winner.
        std::uint32_t otherFrame = 20;
        const CellTextureBinding otherBinding{&otherFrame, 1, false};
        const std::uint32_t model = native::TheShadowOverlay()->AddShadow(reinterpret_cast<std::uint64_t>(&otherBinding), 4, points, uvs, box, transform);
        IOverlayTexture* textures[2] = {native::ShadowOverlayManager()->Overlays()[0].texture, native::ShadowOverlayManager()->Overlays()[model].texture};
        const auto piece = [&](int n) { return g_landDecals->AddOverlay(textures[n], cRZRect{8, 8, 10, 10}, cS3DMatrix4{}, kOverlayFlagShadow); };
        std::uint32_t pieces[2] = {piece(0), piece(1)};
        extract();
        PrepareGround(ground);
        CHECK(draw(true));
        CHECK(change("overlays", [&](int n) {
            const std::uint32_t was = pieces[n];
            g_landDecals->RemoveOverlay(was);
            pieces[n] = piece(n);
            CHECK(pieces[n] == was);
        }));
        CHECK(change("terrain", [&](int) { second.SetAltitude(second.GetVertIndex(5, 5), second.GetAltitudeAtVertex(5, 5) + 4.0f); }));   // no message says so
        CHECK(change("view", [&](int) { CHECK(second.SetSeaLevel(second.GetSeaLevel() + 20.0f)); }));
        CHECK(change("light", [&](int n) { CHECK(lighting.SetTimeOfDay(n ? 0.0f : 5.5f)); }));
        CHECK(lighting.SetTimeOfDay(12.0f));
        CHECK(change("view", [&](int) { LightingManagerTunables().shadowStrength -= 0.1f; }));
        ++frame;   // a texture's number is only asked for when it is drawn: one live picture, then the overlay is sent again
        CHECK(draw(false) && std::strcmp(ground.shadowCount.cause, "texture") == 0);
        extract();
        PrepareGround(ground);
        CHECK(draw(true));
        for (std::int32_t& end : g_colEnd) end = 6;
        CHECK(change("view", [&](int n) { g_culled = true; g_colEnd[5] = n ? 16 : 5; }));
        g_culled = false;
        // nothing changed: nothing is built, and a tick's rewrite of equal values is no change
        extract();
        PrepareGround(ground);
        CHECK(draw(true));
        const unsigned builds = ground.drawing.shadowBuilds;
        native::SetShadowOverlayEnabled(ids[0], false);
        native::SetShadowOverlayEnabled(ids[0], true);
        CHECK(draw(true));
        extract();
        PrepareGround(ground);
        CHECK(draw(true) && ground.drawing.shadowBuilds == builds);
        // a thumbnail's picture between two others is a live one
        host.properties.SetBoolValue(native::kRenderSnapshot, true);
        CHECK(draw(false));
        host.properties.SetBoolValue(native::kRenderSnapshot, false);
        CHECK(draw(true));
        CHECK(pictures.unclamped == 0);   // Windows 0x00736dbb: a shadow's texture is clamped
        delete native::g_groundScene;
        native::g_groundScene = nullptr;
        g_landDecals->Release();
        g_waterDecals->Release();
        g_landDecals = g_waterDecals = nullptr;
        g_keptShadows = true;
        native::AttachShadowOverlay(*render, second);
        CHECK(rebuilds("first"));
    }

    // Together with the simulation thread: a shadow its tick removed while the main thread presented is gone from the next picture.
    if (object) {
        RemoveTick tick;
        tick.id = native::TheShadowOverlay()->AddShadow(reinterpret_cast<std::uint64_t>(&binding), 4, points, uvs, box, transform);
        CHECK(rebuilds("shadows"));
        platform::CityStartWorker(platform::SimThreadMode::Normal, &tick);
        {
            platform::CityReleaseWindow window;
            window.WaitForDay(5000);
        }
        CHECK(tick.done && rebuilds("shadows"));
        platform::CityShutdownRelease();
    }

    CHECK(g_held > 0);   // a removed shadow's too: its slot keeps it until it is used again, as the original's
    native::DetachShadowOverlay();
    CHECK(g_held == 0);
    render->Release();
    g_lighting = nullptr;
    CHECK(lighting.Shutdown());
    SL::spRenderProperties = nullptr;
    if (failures == 0) std::printf("all native shadow overlay tests passed\n");
    return failures == 0 ? 0 : 1;
}
