// cSC4CellTextureModel: a lot base texture cell drawn on the terrain. Covered: the unlocked cell is handed to the terrain
// view's cell draw (cSTETerrainView3D::DrawTexturedTerrainQuad) with its cell, texture coordinates and alpha, forced only
// in a view update of reason 8, and draws nothing itself; a locked lot's flat quad keeps the strip, its corners lit by
// the lighting manager (straight up) with the spec's
// alpha; the combine colour is the spec colour times the global light's red, and combine mode 3 under kNoAddSigned (29)
// draws as mode 1 at half alpha. And the drawing's record of a cell (built-in mod "simthread") makes the calls its own draw makes.
#include <utility>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <vector>

#include "render/gd/GDriverBase.h"
#include "render/scene/GroundDrawing.h"
#include "render/scene/StaticDrawing.h"
#include "sc4/CellTextureModel.h"
#include "sc4/DrawContext.h"
#include "sc4/RenderProperties.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Host final : sc4::ICellTextureModelHost {
    bool locked = false;
    float corners[4] = {10.0f, 12.0f, 11.0f, 15.0f};   // not planar: the diagonals disagree at the centre
    std::uint32_t frame = 0x5150;
    sc4::CellTextureBinding binding{&frame, 1, false};
    int quads = 0, quadX = -1, quadZ = -1;
    float quadUVs[8] = {}, quadAlpha = -1.0f;
    bool quadForced = false;
    bool LockedLotAltitude(int, int, float& altitude) override { altitude = 20.0f; return locked; }
    void CellCornerAltitudes(int, int, float out[4]) override { for (int i = 0; i < 4; ++i) out[i] = corners[i]; }
    void DrawTerrainQuad(SC4DrawContext&, int x, int z, const float uvs[8], float alpha, bool force) override {
        ++quads;
        quadX = x;
        quadZ = z;
        for (int i = 0; i < 8; ++i) quadUVs[i] = uvs[i];
        quadAlpha = alpha;
        quadForced = force;
    }
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t) override { return &binding; }
    int lightQueries = 0;
    float normalY = 0.0f;
    bool LightColor(const cS3DVector3& position, const cS3DVector3& normal, std::uint8_t rgb[3]) override {
        ++lightQueries;
        normalY = normal.y;
        rgb[0] = static_cast<std::uint8_t>(position.x - 592.0f);   // cell 37: x 592 / 608
        rgb[1] = static_cast<std::uint8_t>(position.y);            // the lot's altitude, 20
        rgb[2] = 9;
        return true;
    }
};

struct Lighting final : IS4LightingManager {
    void GetGlobalLight(cS3DVector3& out) override { out = cS3DVector3{0.5f, 0.9f, 0.9f}; }
    bool GetModelLight(s3d::cIS3DModelInstance*, cS3DVector3&) override { return false; }
};

struct Driver final : gd::cGDriverBase {
    int arrays = 0, elements = 0, lastPrimitive = -1, lastCount = 0;
    std::vector<std::uint16_t> lastIndices;
    void DrawArrays(gd::eGDPrimType primitive, int, int count) override {
        ++arrays;
        lastPrimitive = static_cast<int>(primitive);
        lastCount = count;
    }
    void DrawElements(gd::eGDPrimType primitive, int count, gd::eGDType, const void* indices) override {
        ++elements;
        lastPrimitive = static_cast<int>(primitive);
        lastCount = count;
        const auto* p = static_cast<const std::uint16_t*>(indices);
        lastIndices.assign(p, p + count);
    }
    void InterleavedArrays(gd::eGDVertexFormat, int, const void*) override {}
    void SetTexture(std::uint32_t, std::uint32_t) override {}
    float texColor[4] = {-1, -1, -1, -1};
    void TexEnv(gd::eGDTextureEnvTarget, gd::eGDTextureEnvParamType, const float* values) override {
        for (int i = 0; i < 4; ++i) texColor[i] = values[i];
    }
    using gd::cGDriverBase::TexEnv;
};

sc4::LotBaseTextureSpecification Spec() {
    sc4::LotBaseTextureSpecification spec;
    spec.textureId = 0x2500;
    spec.cellX = 37;
    spec.cellZ = 99;
    spec.alpha = 0xff;
    spec.combineMode = 0xff;   // opaque: drawn in the first pass
    spec.frame = 0;
    return spec;
}

// The record's draw, lit by the drawing's own light, against the draw of a second model that stays live, lit by the manager: over two
// zooms, two rotations and a change of the cell; the light is another one at each step.
struct RecordHost final : sc4::ICellTextureModelHost {
    scene::GroundDrawing& ground;
    bool locked;
    std::uint32_t frames[2][2] = {{11, 12}, {21, 22}};
    sc4::CellTextureBinding bindings[2] = {{frames[0], 2, false}, {frames[1], 2, true}};
    RecordHost(scene::GroundDrawing& g, bool l) : ground(g), locked(l) {}
    bool LockedLotAltitude(int, int, float& altitude) override { altitude = 20.0f; return locked; }
    void CellCornerAltitudes(int, int, float out[4]) override { out[0] = out[1] = out[2] = out[3] = 5.0f; }
    void DrawTerrainQuad(SC4DrawContext& context, int x, int z, const float uvs[8], float alpha, bool force) override {
        const float all[12] = {static_cast<float>(x), static_cast<float>(z), alpha, force ? 1.0f : 0.0f, uvs[0], uvs[1], uvs[2], uvs[3], uvs[4], uvs[5], uvs[6], uvs[7]};
        context.DrawPrims(0, 1, 3, all);
    }
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t instance) override {   // zoom 1 has one of its own
        return instance == 0x2500 ? &bindings[0] : instance == 0x2501 ? &bindings[1] : nullptr;
    }
    bool late = false;
    bool DrawnTexture(std::uint32_t instance, sc4::CellTextureBinding& out) override {
        if (late) out.late = true;
        return !late && ICellTextureModelHost::DrawnTexture(instance, out);
    }
    bool LightColor(const cS3DVector3& position, const cS3DVector3& normal, std::uint8_t rgb[3]) override {
        const cS3DVector3 colour = ground.LightColorAt(normal, position);
        rgb[0] = scene::LightByte(colour.x); rgb[1] = scene::LightByte(colour.y); rgb[2] = scene::LightByte(colour.z);
        return true;
    }
};
struct SameLight final : IS4LightingManager {
    scene::GroundDrawing& ground;
    explicit SameLight(scene::GroundDrawing& g) : ground(g) {}
    void GetGlobalLight(cS3DVector3& out) override { out = ground.GlobalLight(); }
    bool GetModelLight(s3d::cIS3DModelInstance*, cS3DVector3&) override { return false; }
    std::uint64_t ModelLightRevision() const override { return ground.LightRevision(); }
};
struct StrideDriver final : gd::cGDriverBase {
    int VertexFormatStride(gd::eGDVertexFormat format) const override { return static_cast<int>(format) == 10 ? 24 : 16; }
};

void RecordDraws(bool locked, std::uint8_t alpha, std::uint8_t combineMode, bool noAddSigned) {
    scene::GroundDrawing ground(1u << 20);
    ground.link.BeginEpoch(1);
    scene::Handle handle;
    const auto light = [&](float level, std::uint64_t revision) {
        auto* now = new scene::LightResource;
        now->light.global = {level, 0.3f, 0.2f};
        if (handle) ground.link.Change(handle, now, sizeof *now);
        else handle = ground.link.Insert(now, sizeof *now);
        ground.link.PacketBody().light = revision;
        ground.link.Publish();
        ground.Prepare();
    };
    RecordHost host(ground, locked);
    SameLight lighting(ground);
    StrideDriver driver;
    sc4::cSC4RenderProperties properties;
    properties.SetBoolValue(29, noAddSigned);
    sc4::SetCellTextureModelHost(&host);
    sc4::LotBaseTextureSpecification spec = Spec();
    spec.red = 200; spec.green = 100; spec.blue = 50;
    spec.alpha = alpha;
    spec.combineMode = combineMode;
    spec.frame = 1;
    spec.rotation = 3;
    spec.flip = 1;
    sc4::cSC4CellTextureModel live, told;
    live.Init(spec);
    told.Init(spec);
    scene::GroundCell cell;
    std::uint32_t changes = 0;
    CHECK(told.ReadRecord(false, changes, false, cell) && cell.zoom == 0xff);
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    context.SetLightingManager(&lighting);
    context.SetRenderProperties(&properties);
    std::uint64_t first = 0;
    const int views[6][2] = {{0, 0}, {1, 0}, {1, 2}, {1, 2}, {0, 2}, {0, 2}};
    for (int step = 0; step < 6; ++step) {
        light(0.5f + 0.1f * static_cast<float>(step), static_cast<std::uint64_t>(step) + 1);
        context.SetZoomAndRotation(views[step][0], views[step][1]);
        context.SetViewUpdateReason(step == 2 ? 8 : 0);
        if (step == 3) {   // another specification, as UpdateExistingModels: the drawing's copy keeps the view it was drawn in
            spec.rotation = 1;
            spec.frame = 0;
            for (sc4::cSC4CellTextureModel* model : {&live, &told}) {
                model->UpdateTextures(1, spec);
                model->SetupVertices(true, true, nullptr, nullptr);
            }
            scene::GroundCell now;
            CHECK(told.ReadRecord(true, changes, false, now) && now.keeps);
            const scene::GroundCell last = std::exchange(cell, now);
            cell.KeepOf(last);
            CHECK(!told.ReadRecord(true, changes, false, now));   // nothing more to tell
        } else if (step == 2) {   // only the ground changed: the model has no texture any more, so the drawing looks it up again
            for (sc4::cSC4CellTextureModel* model : {&live, &told}) model->SetupVertices(true, true, nullptr, nullptr);
            CHECK(told.ReadRecord(true, changes, false, cell) && !cell.keeps && cell.zoom == scene::GroundCell::kNoView);
        }
        if (step == 5) {   // its lot was locked (LotCellLocked): the texture stays that of the zoom it was drawn in, not the one of step 3
            for (sc4::cSC4CellTextureModel* model : {&live, &told}) model->SetupVertices(true, true, nullptr, nullptr);
            scene::GroundCell now;
            CHECK(told.ReadRecord(true, changes, false, now) && now.keepsTexture && now.texture != cell.texture);
            const scene::GroundCell last = std::exchange(cell, now);
            cell.KeepOf(last);
        }
        CHECK(host.bindings[0].uses + host.bindings[1].uses == (step == 0 ? 0 : 1));   // the live one's: a cell that is drawn elsewhere holds none
        std::uint32_t sort = 0;
        live.GetSortValue(sort);
        CHECK(sort == cell.sortValue);
        if (cell.zoom != views[step][0]) {   // its texture is not there yet: nothing is drawn, and the next draw is a first one still
            SC4DrawContext::Tape tape;
            tape.summing = true;
            const std::uint64_t none = tape.sum;
            const std::uint8_t zoom = cell.zoom;
            host.late = true;
            context.SetSceneLight(&ground);
            context.RecordOn(&tape);
            CHECK(sc4::cSC4CellTextureModel::DrawRecord(context, cell) == 1);
            context.RecordOn(nullptr);
            host.late = false;
            CHECK(tape.sum == none && cell.zoom == zoom && std::exchange(cell.late, false));
        }
        for (int pass = 0; pass < 2; ++pass) {
            context.SetRenderPass(pass);
            std::uint64_t sums[2];
            int results[2];
            for (int i = 0; i < 2; ++i) {
                SC4DrawContext::Tape tape;
                tape.summing = true;
                context.SetSceneLight(i == 0 ? nullptr : &ground);
                context.RecordOn(&tape);
                results[i] = i == 0 ? live.Draw(&context, false) : sc4::cSC4CellTextureModel::DrawRecord(context, cell);
                context.RecordOn(nullptr);
                sums[i] = tape.sum;
                if (pass == 1 && cell.texture != 0) CHECK(scene::TextureUses::Named(cell.texture));   // by the tape
            }
            CHECK(sums[0] == sums[1] && results[0] == results[1]);
            if (pass == 1 && step == 0) first = sums[0];
            if (pass == 1 && step == 1) CHECK(first != 0 && sums[0] != first);
        }
    }
    CHECK(!scene::TextureUses::Named(cell.texture));
    sc4::SetCellTextureModelHost(nullptr);
    ground.Drop();
    ground.link.FreeReturned([](scene::GroundResource* r) { delete static_cast<scene::LightResource*>(r); });
}

int DrawOnce(Host& host, Driver& driver, int reason = 0, std::uint8_t alpha = 0xff) {
    sc4::SetCellTextureModelHost(&host);
    sc4::cSC4CellTextureModel model;
    sc4::LotBaseTextureSpecification spec = Spec();
    spec.alpha = alpha;
    model.Init(spec);
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    context.SetZoomAndRotation(4, 0);
    context.SetViewUpdateReason(reason);
    if (alpha != 0xff) context.SetRenderPass(1);   // a translucent cell waits for the second pass
    const int result = model.Draw(&context, false);
    sc4::SetCellTextureModelHost(nullptr);
    return result;
}

}  // namespace

int main() {
    {   // a cell on the ground: the terrain view's cell draw, with the cell, the rotation's texture coordinates and the alpha
        Host host;
        Driver driver;
        CHECK(DrawOnce(host, driver) == 1);
        CHECK(host.quads == 1 && host.quadX == 37 && host.quadZ == 99 && !host.quadForced);
        CHECK(host.quadAlpha == 1.0f);
        const float uvs[8] = {0, 0, 1, 0, 0, 1, 1, 1};   // rotation 0: (a, b), (c, a), (b, d), (d, c) of the four tables
        for (int i = 0; i < 8; ++i) CHECK(host.quadUVs[i] == uvs[i]);
        CHECK(driver.elements == 0 && driver.arrays == 0);   // the model draws nothing itself
    }
    {   // a view update of reason 8: the cell is drawn outside the terrain's draw region too; a translucent cell's alpha
        Host host;
        Driver driver;
        CHECK(DrawOnce(host, driver, 8, 0x80) == 1);
        CHECK(host.quads == 1 && host.quadForced);
        CHECK(std::fabs(host.quadAlpha - 128.0f / 255.0f) < 1e-6f);
        Host other;
        CHECK(DrawOnce(other, driver, 7) == 1 && other.quads == 1 && !other.quadForced);
    }
    {   // a locked lot: flat at the lot's altitude, the strip as before
        Host host;
        host.locked = true;
        Driver driver;
        CHECK(DrawOnce(host, driver) == 1);
        CHECK(driver.elements == 0 && driver.arrays == 1 && host.quads == 0);
        CHECK(driver.lastPrimitive == 1 && driver.lastCount == 4);
    }
    {   // the locked lot's corners: the lighting manager's colour at each corner, straight up, with the spec's alpha
        Host host;
        host.locked = true;
        Driver driver;
        sc4::SetCellTextureModelHost(&host);
        sc4::cSC4CellTextureModel model;
        sc4::LotBaseTextureSpecification spec = Spec();
        spec.alpha = 0xc0;
        spec.combineMode = 0xff;
        model.Init(spec);
        SC4DrawContext context;
        context.SetDriver(&driver);
        context.Init();
        context.SetZoomAndRotation(4, 0);
        context.SetRenderPass(1);
        model.Draw(&context, false);
        // lit on the zoom change and again on the rotation change (both on the first draw, as the original)
        CHECK(host.lightQueries == 8 && host.normalY == 1.0f);
        CHECK(model.VertexColor(0)[0] == 0 && model.VertexColor(1)[0] == 16 && model.VertexColor(3)[0] == 16);
        CHECK(model.VertexColor(2)[1] == 20 && model.VertexColor(2)[2] == 9 && model.VertexColor(2)[3] == 0xc0);
        sc4::SetCellTextureModelHost(nullptr);
    }
    {   // the combine colour: the spec colour times the global light's red (0.5), the alpha as is; mode 3 under render
        // property 29 draws as mode 1 at half the alpha
        Host host;
        Lighting lighting;
        sc4::cSC4RenderProperties properties;
        for (int pass = 0; pass < 2; ++pass) {
            Driver driver;
            sc4::SetCellTextureModelHost(&host);
            sc4::cSC4CellTextureModel model;
            sc4::LotBaseTextureSpecification spec = Spec();
            spec.red = 200;
            spec.green = 100;
            spec.blue = 50;
            spec.alpha = 0x80;
            spec.combineMode = pass == 0 ? 2 : 3;
            model.Init(spec);
            SC4DrawContext context;
            context.SetDriver(&driver);
            context.Init();
            context.SetZoomAndRotation(4, 0);
            context.SetRenderPass(1);
            context.SetLightingManager(&lighting);
            if (pass == 1 && properties.NumBoolProperties() > 29) {
                properties.SetBoolValue(29, true);
                context.SetRenderProperties(&properties);
            }
            model.Draw(&context, false);
            const float k = 1.0f / 255.0f;
            CHECK(std::fabs(driver.texColor[0] - 200 * k * 0.5f) < 1e-4f && std::fabs(driver.texColor[1] - 100 * k * 0.5f) < 1e-4f);
            CHECK(std::fabs(driver.texColor[2] - 50 * k * 0.5f) < 1e-4f);
            CHECK(std::fabs(driver.texColor[3] - (pass == 0 ? 0x80 : 0x40) * k) < 1e-4f);
            sc4::SetCellTextureModelHost(nullptr);
        }
        CHECK(properties.NumBoolProperties() > 29);
    }
    for (const bool locked : {false, true}) {
        RecordDraws(locked, 0xff, 0xff, false);
        RecordDraws(locked, 0x80, 2, false);
        RecordDraws(locked, 0x80, 3, true);
    }
    if (failures == 0) std::printf("sc4_celltexturemodel: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
