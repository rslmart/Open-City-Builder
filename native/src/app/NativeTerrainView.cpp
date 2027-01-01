#include "app/FshTexture.h"
#include <algorithm>
#include <array>
#include <cfloat>
#include "app/NativeCity.h"
#include "app/NativeGroundScene.h"
#include "app/NativeSceneTextures.h"
#include "app/NativeWaterRipple.h"
#include "app/NativeVolcanoLava.h"
#include "app/NativeLighting.h"
#include "sc4/CameraControl.h"
#include "sc4/cSC4City.h"
#include "sc4/LightingManager.h"
#include "app/NativeTerrainView.h"

#include <initializer_list>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "app/NativeModelMaker.h"
#include "app/NativeRenderProperties.h"
#include "app/NativeUi.h"
#include "render/gd/CityCards.h"
#include "render/gd/IGZGDriver.h"
#include "s3d/FSH.h"
#include "gz/cGZPersistResourceManager.h"
#include "sc4/DrawContext.h"
#include "sc4/Exemplar.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Render3D.h"
#include "sc4/ViewUtilities.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "sc4/TerrainSelection.h"
#include "app/NativePlumbing.h"
#include "sc4/OccupantManager.h"
#include "sc4/PipeConnectionOccupant.h"
#include "sc4/PipeOccupant.h"
#include "sc4/PlumbingSimulator.h"

namespace native {
extern sc4::cSTETerrainView3D* g_terrainView;
namespace {

constexpr std::uint32_t kFshType = 0x7ab50e44, kFshGroup = kTerrainTextureGroup;

// The view's message-server registrations (cSTETerrainView3D::Init: grid toggle, terrain and water changed, camera
// changes, night factor). Without them the view never re-read the heights a brush changed.
class ViewMessageTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 0x452294aa && iid != 1) return false;   // cIGZMessageTarget2
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        if (!g_terrainView || !message) return true;
        sc4::TerrainViewMessage m;
        m.type = message->GetType();
        void* standard = nullptr;
        if (message->QueryInterface(kGZIID_cIGZMessage2Standard, &standard) && standard) {
            auto* s = static_cast<cIGZMessage2Standard*>(standard);
            m.data1 = static_cast<std::uint32_t>(s->GetData1());
            m.data2 = static_cast<std::uint32_t>(s->GetData2());
            s->Release();
        }
        if (std::getenv("SC4_TVDEBUG")) std::fprintf(stderr, "terrain view: message %08x %08x %08x\n", m.type, m.data1, m.data2);
        return g_terrainView->DoMessage(m);
    }
} g_viewMessages;

gd::cIGZGDriver* g_driver = nullptr;

// FSH frames -> driver textures (every level), one binding per resource.
std::shared_ptr<sc4::TerrainTextureBinding> LoadFsh(std::uint32_t instance, std::uint32_t group = kFshGroup) {
    std::vector<std::uint8_t> bytes;
    if (!LoadResourceBytes(kFshType, group, instance, bytes)) return nullptr;
    s3d::FshFile file;
    if (!file.Open(bytes.data(), bytes.size())) return nullptr;
    auto binding = std::make_shared<sc4::TerrainTextureBinding>();
    for (std::uint32_t i = 0; i < file.FrameCount(); ++i) {
        std::vector<s3d::FshLevel> levels;
        if (std::getenv("SC4_DUMPFSH")) { s3d::FshFrameInfo info; if (file.GetFrame(i, info)) std::fprintf(stderr, "fsh %08x frame %u code %#x %dx%d mips %u tag %08x\n", instance, i, info.code, info.width, info.height, info.mipCount, info.tag); }
        if (!ReadFshLevels(file, i, levels)) { binding->ids.push_back(0); continue; }
        if (std::getenv("SC4_DUMPFSH")) {
            std::vector<std::uint8_t> rgba;
            int width = 0, height = 0;
            file.DecodeRgba8(i, rgba, width, height);
            char name[96];
            std::snprintf(name, sizeof name, "/tmp/fsh_%08x_%u.ppm", instance, i);
            if (FILE* f = std::fopen(name, "wb")) {
                std::fprintf(f, "P6 %d %d 255\n", width, height);
                for (std::size_t q = 0; q + 3 < rgba.size(); q += 4) std::fwrite(&rgba[q], 1, 3, f);
                std::fclose(f);
            }
        }
        binding->ids.push_back(static_cast<int>(CreateFshTexture(*g_driver, levels)));
        CountTexture(TextureKind::Terrain, levels);
    }
    return binding;
}

// A strip of values (the water color ramps, the rock layer heights): frame 0 of an FSH, read pixel by pixel as 0x00RRGGBB.
class FshPixels final : public sc4::IPixelBuffer {
public:
    explicit FshPixels(const std::vector<std::uint8_t>& bytes) {
        s3d::FshFile file;
        s3d::FshFrameInfo frame;
        if (!file.Open(bytes.data(), bytes.size()) || !file.GetFrame(0, frame)) return;
        if (frame.code != 0x7b) {
            file.DecodeRgba8(0, rgba_, w_, h_);
            return;
        }
        // The 8-bit strips (the heights of the city edge's rock layers, Windows 0x00757300) have a plain gray palette: the
        // byte is the color.
        const std::size_t count = static_cast<std::size_t>(std::max(frame.width, 0)) * static_cast<std::size_t>(std::max(frame.height, 0));
        if (count == 0 || !file.HoldsPixels(frame, count)) return;
        rgba_.assign(count * 4, 255);
        for (std::size_t i = 0; i < count; ++i) rgba_[i * 4] = rgba_[i * 4 + 1] = rgba_[i * 4 + 2] = frame.pixels[i];
        w_ = frame.width;
        h_ = frame.height;
    }
    bool Valid() const { return w_ > 0 && h_ > 0; }
    int Width() const override { return w_; }
    int Height() const override { return h_; }
    std::uint32_t Pixel(int x, int y) const override {
        if (x < 0 || y < 0 || x >= w_ || y >= h_) return 0;
        const std::uint8_t* p = &rgba_[(static_cast<std::size_t>(y) * w_ + x) * 4];
        return (static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
    }
private:
    std::vector<std::uint8_t> rgba_;
    int w_ = 0, h_ = 0;
};

// The occupants of a city cell (occupant manager GetOccupantsByStandardCityCells, every type), borrowed for the call;
// false when the query fails.
template <typename Fn>
bool ForCellOccupants(int x, int z, Fn&& fn) {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return false;
    auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
    const int cell[2] = {x, z};
    sc4::OccupantList list;
    const bool ok = manager->GetOccupantsByStandardCityCells(list, cell, cell, 0u, 0xffffffffu);
    for (sc4::cISC4Occupant* occupant : list) fn(occupant);
    manager->ReleaseOccupantList(list);
    manager->Release();
    return ok;
}

// The terrain view's selection (cSTESelectedTerrainArea, made by Init through CreateSelection) and the renderer it draws
// with: the GOG Windows build registers it as a render layer (AddRenderLayer(selection, 5, 1000)), drawn after the models.
sc4::cSTESelectedTerrainArea* g_selection = nullptr;
sc4::cSC43DRender* g_selectionRender = nullptr;

class SelectionObject final : public cISC4ViewObject3D {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return --refs_; }
    void DrawViewObject(SC4DrawContext& context) override {
        if (g_selection) g_selection->Draw(context);
    }

private:
    std::uint32_t refs_ = 1;
};
SelectionObject g_selectionObject;

class ViewHost final : public sc4::ITerrainViewHost {
public:
    std::shared_ptr<sc4::ITerrainSelection> CreateSelection(sc4::cSTETerrain& terrain) override {
        auto selection = std::make_shared<sc4::cSTESelectedTerrainArea>(this);
        selection->Init(terrain);
        g_selection = selection.get();
        if (std::getenv("SC4_SELECTIONDEBUG")) std::fprintf(stderr, "selection: created %p\n", static_cast<void*>(g_selection));
        return selection;
    }
    bool RenderPropertyBool(std::uint32_t index) const override { return RenderBool(index); }
    // The texture binding factory's binding of exactly {type, group, instance} (the model texture cache, FshTextureId, tries
    // the model group first and holds other images under the same instances), kept for the session.
    unsigned SelectionTexture(const sc4::SelectionTextureKey& key) override {
        if (key.type != kFshType) return 0;
        static std::map<std::pair<std::uint32_t, std::uint32_t>, std::shared_ptr<sc4::TerrainTextureBinding>> cache;
        auto it = cache.find({key.group, key.instance});
        if (it == cache.end()) it = cache.emplace(std::make_pair(key.group, key.instance), LoadFsh(key.instance, key.group)).first;
        return it->second && !it->second->ids.empty() ? it->second->ids.front() : 0u;
    }
    void AddRenderLayer(const void* object, int layer, int priority) override {
        if (std::getenv("SC4_SELECTIONDEBUG")) std::fprintf(stderr, "selection: add layer %p (current %p) render %p\n", object, static_cast<const void*>(g_selection), static_cast<void*>(g_selectionRender));
        if (object && object == g_selection && g_selectionRender)
            g_selectionRender->AddViewObject(&g_selectionObject, layer, static_cast<std::uint32_t>(priority));
    }
    void RemoveRenderLayer(const void* object) override {
        if (std::getenv("SC4_SELECTIONDEBUG")) std::fprintf(stderr, "selection: remove layer %p (current %p)\n", object, static_cast<const void*>(g_selection));
        if (object && object == g_selection) {
            if (g_selectionRender) g_selectionRender->RemoveViewObject(&g_selectionObject);
            g_selection = nullptr;
        }
    }
    std::shared_ptr<sc4::TerrainTextureBinding> LoadWaterTexture(int zoom, bool polluted) override {
        // 0x10074d478: {FSH, 0x891b0e1a, 0x9187300 + zoom} (polluted: 0x9187400 + zoom)
        return LoadFsh(static_cast<std::uint32_t>((polluted ? 0x9187400 : 0x9187300) + zoom));
    }
    std::shared_ptr<sc4::TerrainTextureBinding> LoadLotTexture() override { return LoadFsh(0x912220f, 0x1abe787d); }
    // Init (i386 0x004f74a4): spTextureBindingFactory vslot 0x14 with 0xa990b2f0 -> +0x88, the grid DrawGrid lays over the terrain
    // (the FSH {0x7ab50e44, 0x1abe787d, 0xa990b2f0} in SimCity_2.dat).
    // The factory hands out one binding per id (the port's FSH bindings hold no deleter): loaded once, not once per city.
    std::shared_ptr<sc4::TerrainTextureBinding> LoadGridTexture() override {
        static const std::shared_ptr<sc4::TerrainTextureBinding> grid = LoadFsh(0xa990b2f0, 0x1abe787d);
        return grid;
    }
    // The grid switch's preference: SL::spPreferences byte 1, read by Init when the view was not restored from a city file and
    // written back by Shutdown (i386 0x004f74a4 / Shutdown).
    bool PreferenceDisplayGrid() const override { return SL::spPreferences && SL::spPreferences[1] != 0; }
    // kRenderSnapshot (Windows 0x00756d20 reads it at render properties +0x39c): no water glare in a snapshot frame
    bool RenderFlag738() const override { return RenderBool(kRenderSnapshot); }
    void StorePreferenceDisplayGrid(bool on) override { if (SL::spPreferences) SL::spPreferences[1] = on ? 1 : 0; }
    std::shared_ptr<sc4::IPixelBuffer> GetBuffer(std::uint32_t instance, int) override {
        std::vector<std::uint8_t> bytes;
        if (!LoadResourceBytes(kFshType, kFshGroup, instance, bytes)) return nullptr;
        auto buffer = std::make_shared<FshPixels>(bytes);
        return buffer->Valid() ? buffer : nullptr;
    }
    void SetTerrain(sc4::cSTETerrain* terrain) { terrain_ = terrain; }
    // The pipe view's overlay (DrawPlumbingInfo): the plumbing simulator's watered grid (i386 vslot 0x1c, the cell value),
    // IsCellWatered (0x2c) and AreWateredBuildingsInCell (0x20).
    std::uint8_t PlumbingCellFlags(int x, int z) const override {
        const sc4::cSC4PlumbingSimulator* plumbing = NativePlumbingSimulator();
        return plumbing ? plumbing->GetSupplyValue(x, z) : 0;
    }
    bool PlumbingQuery58(int x, int z) const override {
        const sc4::cSC4PlumbingSimulator* plumbing = NativePlumbingSimulator();
        return plumbing && plumbing->IsCellWatered(x, z);
    }
    bool PlumbingQuery40(int x, int z) const override {
        const sc4::cSC4PlumbingSimulator* plumbing = NativePlumbingSimulator();
        return plumbing && plumbing->AreWateredBuildingsInCell(x, z);
    }
    // The network manager's FindPipeOccupant (vslot 0x28), else FindPipeConnectionOccupant (0x2c): the piece's hidden
    // triangles (pipe vslot 0x1bc).
    bool NetworkHiddenTriangles(int x, int z, bool& first, bool& even, bool& odd) const override {
        bool found = false;
        ForCellOccupants(x, z, [&](sc4::cISC4Occupant* occupant) {
            if (found) return;
            if (auto* pipe = dynamic_cast<sc4::cSC4PipeOccupant*>(occupant)) {
                pipe->GetHiddenTriangles(first, even, odd);
                found = true;
            }
        });
        if (found) return true;
        ForCellOccupants(x, z, [&](sc4::cISC4Occupant* occupant) {
            if (found) return;
            if (auto* connection = dynamic_cast<sc4::cSC4PipeConnectionOccupant*>(occupant)) {
                connection->GetHiddenTriangles(first, even, odd);
                found = true;
            }
        });
        return found;
    }
    bool CellHasOccupantType(int x, int z, std::uint32_t type, bool& listOk) const override {
        bool has = false;
        listOk = ForCellOccupants(x, z, [&](sc4::cISC4Occupant* occupant) { if (occupant->GetType() == type) has = true; });
        return has;
    }
    bool GetBoolPlumbingDisplay() const override { return terrain_ && terrain_->GetPlumbingInfoDisplayState(); }
    bool WaterSurfaceDisplayState() const override { return !terrain_ || terrain_->GetWaterSurfaceDisplayState(); }
    void ApplyTerrainLighting(const sc4::TerrainRect& rect) override { if (terrain_) terrain_->DoLighting(rect); }
    void RegisterMessage(std::uint32_t type) override { if (SL::spMS2) SL::spMS2->AddNotification(&g_viewMessages, type); }
    void UnregisterMessage(std::uint32_t type) override { if (SL::spMS2) SL::spMS2->RemoveNotification(&g_viewMessages, type); }
    bool HasLighting() const override { return true; }
    void GetNormalLight(const float normal[3], float rgba[4]) const override {
        if (sc4::cSC4LightingManager* lighting = native::LightingManager()) {
            const cS3DVector3 c = lighting->GetColor(cS3DVector3{normal[0], normal[1], normal[2]});
            rgba[0] = c.x; rgba[1] = c.y; rgba[2] = c.z; rgba[3] = 1.0f;
            return;
        }
        const float dot = normal[0] * 0.35f + normal[1] * 0.80f + normal[2] * 0.45f;
        const float v = 0.55f + 0.45f * (dot > 0.0f ? dot : 0.0f);
        rgba[0] = rgba[1] = rgba[2] = v > 1.0f ? 1.0f : v;
        rgba[3] = 1.0f;
    }
    // cSTETerrainView3D::UpdateLevelCellLighting (i386 0x10074f272): SL::spLightingManager slot [24] GetColor(position, normal,
    // r, g, b) at the cell's center, normal straight up.
    void GetPointLight(const float pos[3], const float normal[3], std::uint8_t out[3]) const override {
        sc4::cSC4LightingManager* lighting = native::LightingManager();
        if (!lighting) return;
        lighting->GetColor(cS3DVector3{pos[0], pos[1], pos[2]}, cS3DVector3{normal[0], normal[1], normal[2]}, out[0], out[1], out[2]);
    }
    std::shared_ptr<sc4::TerrainTextureBinding> LoadTerrainTexture(std::uint32_t instance) override {
        auto it = cache_.find(instance);
        if (it == cache_.end()) it = cache_.emplace(instance, LoadFsh(instance)).first;
        if (platform::SimThreadActive() && told_.insert(instance).second) {   // the drawing's table, once
            scene::Texture texture;
            if (it->second) texture.ids.assign(it->second->ids.begin(), it->second->ids.end());
            g_sceneTextures.Set({kFshGroup, instance}, std::move(texture));
        }
        return it->second;
    }
    bool DrawnTexture(std::uint32_t instance, std::vector<int>& ids) const override {
        scene::TextureKey none;
        const scene::Texture* texture = SceneTexture({kFshGroup, instance}, none, {});
        if (texture) ids.assign(texture->ids.begin(), texture->ids.end());
        return texture != nullptr;
    }
    // The terrain view's tuning exemplar {0x6534284a, 0x88cd66e9, 1} (cSTETerrainView3D::ReadTuningParameters @ 0x10074e18c).
    bool HasTuningExemplar() override {
        const bool has = Tuning() != nullptr;
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "terrain view: tuning exemplar %s\n", has ? "found" : "MISSING");
        return has;
    }
    bool ReadTuningFloat(std::uint32_t id, float& out) override {
        cIGZVariant* value = Property(id);
        return value && value->GetValFloat32(out);
    }
    bool ReadTuningBool(std::uint32_t id, bool& out) override {
        cIGZVariant* value = Property(id);
        std::uint8_t byte = 0;
        if (!value || !value->GetValUint8(byte)) return false;
        out = byte != 0;
        return true;
    }
    // Windows cSTETerrainView3D::ReadPlumbingTuningData (0x00755c50): a color property is four bytes R, G, B, A, which Windows keeps
    // as the ARGB word A << 24 | R << 16 | G << 8 | B. The port's vertex takes the color as R, G, B, A bytes (memcpy of the word,
    // like the defaults in DrawPlumbingInfo), so the word here holds the bytes in that memory order.
    bool ReadPlumbingColor(std::uint32_t id, std::uint32_t& out) override {
        cIGZVariant* value = Property(id);
        const std::uint8_t* p = value && value->GetCount() >= 4 ? value->RefUint8() : nullptr;
        if (!p) return false;
        std::memcpy(&out, p, 4);
        return true;
    }
    // Windows cSTETerrainView3D::SetDisplayGridFlag (0x00755e80): the terrain (+0x14) vslot 0x110 RedisplayTerrain(false, false,
    // the whole city, 0).
    void RedisplayTerrain(const sc4::TerrainRect& rect) override { if (terrain_) terrain_->RedisplayTerrain(false, false, rect, 0); }
    bool ReadTuningFloatVector(std::uint32_t id, std::vector<float>& out) override {
        cIGZVariant* value = Property(id);
        if (!value) return false;
        const float* data = value->RefFloat32();
        out.assign(data, data + value->GetCount());
        return true;
    }
    const std::vector<std::uint32_t>& TexturesUsedInTerrainType(int terrainType) const override {
        return sc4::cSTETerrain::TexturesUsedInTerrainType(terrainType);
    }

private:
    sc4::cISCPropertyHolder* Tuning() {
        if (!tuning_ && SL::spRM) {
            void* resource = nullptr;
            const bool got = SL::spRM->GetResource(cGZPersistResourceKey{0x6534284a, 0x88cd66e9, 1}, 0xa52160f5, &resource, 0, nullptr);
            if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "terrain view: tuning GetResource %d %p\n", int(got), resource);
            if (got && resource) tuning_ = static_cast<sc4::cISCResExemplar*>(resource)->AsISCPropertyHolder();
        }
        return tuning_;
    }
    cIGZVariant* Property(std::uint32_t id) {
        sc4::cISCPropertyHolder* holder = Tuning();
        sc4::cISCProperty* property = holder ? holder->GetProperty(id) : nullptr;
        return property ? property->GetPropertyValue() : nullptr;
    }
    sc4::cISCPropertyHolder* tuning_ = nullptr;
    sc4::cSTETerrain* terrain_ = nullptr;
    std::map<std::uint32_t, std::shared_ptr<sc4::TerrainTextureBinding>> cache_;
    std::set<std::uint32_t> told_;
};

// ITerrainDrawContext over the recovered SC4DrawContext and the renderer's view utilities.
class DrawContext final : public sc4::ITerrainDrawContext {
public:
    DrawContext(SC4DrawContext& dc, SC4ViewUtilities& vu, int pass) : dc_(dc), vu_(vu), pass_(pass) {
        Frustum(draw_, vu.DrawFrustumBounds(), vu.DrawEdges(), vu.DrawPlanes());
        Frustum(view_, vu.ViewFrustumBounds(), vu.ViewEdges(), vu.ViewPlanes());
    }
    int Zoom() const override { return vu_.Zoom(); }
    int Rotation() const override { return vu_.Rotation(); }
    int Pass() const override { return pass_; }
    int DepthOffset() const override { return dc_.GetDepthOffset(); }
    bool DrawEnabled() const override { return RenderBool(kRenderTerrain); }
    void EnableVertexColors(bool on, bool second) override { if (gd::cIGZGDriver* driver = dc_.Driver()) driver->EnableVertexColors(on, second); }
    bool GridSuppressed() const override { return RenderBool(kRenderSnapshot); }   // Windows DrawGrid 0x00757650: no grid in a snapshot
    const sc4::TerrainFrustumPlanes& DrawFrustum() const override { return draw_; }
    const sc4::TerrainFrustumPlanes& ViewFrustum() const override { return view_; }
    void GetVisibleEdges(int& a, int& b) const override { vu_.GetVisibleEdges(a, b); }
    void SetRenderState(const cSC4PackedRenderState& state) override { dc_.SetRenderState(state); }
    void SetTexture(int texture, int stage) override { dc_.SetTexture(texture, stage); }
    void SetTexFiltering(int a, int b, int stage) override { dc_.SetTexFiltering(a, b, stage); }
    void SetTexWrapModes(int u, int v, int stage) override { dc_.SetTexWrapModes(u, v, stage); }
    void SetTexEnvMode(int mode, int stage) override { dc_.SetTexEnvMode(mode, stage); }
    void SetTexTransform4(const float m[16], int stage) override {
        cS3DMatrix4 matrix;
        std::memcpy(&matrix, m, sizeof matrix);
        dc_.SetTexTransform4(matrix, stage);
    }
    void ClearTexTransform(int stage) override { dc_.ClearTexTransform(stage); }
    void ResetModelViewTransform() override { dc_.ResetModelViewTransform(); }
    void GetModelViewMatrix(float m[16]) const override { dc_.GetModelViewMatrix(m); }
    void SetDepthOffset(int offset) override { dc_.SetDepthOffset(offset); }
    void SetDepthFunc(int function) override { dc_.SetDepthFunc(function); }
    void SetBlendFunc(int s, int d) override { dc_.SetBlendFunc(s, d); }
    void EnableTextureStateFlag(bool on, int stage) override { dc_.EnableTextureStateFlag(on, stage); }
    void EnableBlendStateFlag(bool on) override { dc_.EnableBlendStateFlag(on); }
    void EnableCullFaceFlag(bool on) override { dc_.EnableCullFaceFlag(on); }
    void EnableDepthMaskFlag(bool on) override { dc_.EnableDepthMaskFlag(on); }
    void SetVertexBuffer(int format, int count, const void* vertices) override { dc_.SetVertexBuffer(format, static_cast<std::uint32_t>(count), vertices); }
    void SetIndexBuffer(int count, const std::uint16_t* indices) override { dc_.SetIndexBuffer(static_cast<std::uint32_t>(count), indices); }
    void DrawPrimsIndexed(int primitive, int first, int count) override { dc_.DrawPrimsIndexed(primitive, first, count); }
    void DrawPrims(int mode, int format, int count, const void* vertices) override { dc_.DrawPrims(mode, format, count, vertices); }

private:
    static void Frustum(sc4::TerrainFrustumPlanes& out, const FrustumBounds& f, const ViewEdgeBlock& e, const ViewPlaneBlock& p) {
        out.minZ = f.clippedMin[2];
        out.maxZ = f.clippedMax[2];
        out.leftOrigin[0] = e.leftOriginX; out.leftOrigin[1] = e.leftOriginZ;
        out.leftDir[0] = e.leftDirX; out.leftDir[1] = e.leftDirZ;
        out.rightOrigin[0] = e.rightOriginX; out.rightOrigin[1] = e.rightOriginZ;
        out.rightDir[0] = e.rightDirX; out.rightDir[1] = e.rightDirZ;
        out.planeA = p.up[0]; out.planeB = p.up[1]; out.planeC = p.up[2]; out.planeD = p.upD;   // the bottom edge plane (corner 2): terrain under it is not visible
    }
    SC4DrawContext& dc_;
    SC4ViewUtilities& vu_;
    int pass_;
    sc4::TerrainFrustumPlanes draw_, view_;
};

// Without the city nothing is drawn from the terrain itself. cSC43DRender::Draw leaves no view that would (FollowGroundCopy); this is the last stop.
bool GroundIsOurs() {
    if (sc4::cSTETerrainView3D::Follows() || platform::OwnsCityLock()) return true;
    platform::ThreadCheckFail("the terrain is drawn without the city, and not from its copy");
    return false;
}

// Built-in mod "simthread": the terrain is drawn from the drawing's copy of it. The lock is still held, so that what was written
// after the packet is in the picture too: only the rectangles that changed are drawn again, and each must show its last change.
// False: there is no copy.
bool FollowGround(sc4::cSTETerrainView3D& view, int zoom, int rotation) {
    if (!g_groundScene || &g_groundScene->Terrain() != view.Terrain()) return false;
    const bool copy = g_groundScene->CatchUp(view.CityState(zoom, rotation));
    view.Follow(copy ? &g_groundScene->drawing : nullptr);
    if (!copy || !GroundSceneCheck()) return copy;
    const char* what = "";
    int x = 0, z = 0;
    const std::size_t differences = view.DifferencesFromTerrain(what, x, z);
    g_groundScene->terrainCount.differences += static_cast<unsigned>(differences);
    if (differences) std::fprintf(stderr, "scenecheck: terrain: %zu differences, the first: %s at %d, %d\n", differences, what, x, z);
    return true;
}

// One pass of the terrain view as a renderer view object.
class PassObject final : public cISC4ViewObject3D {
public:
    PassObject(sc4::cSC43DRender& render, sc4::cSTETerrainView3D& view, int pass) : render_(render), view_(view), pass_(pass) {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {   // made with new for the renderer, which releases it with its view-object lists
        if (--refs_ == 0) { delete this; return 0; }
        return refs_;
    }
    void DrawViewObject(SC4DrawContext& context) override {
        SC4ViewUtilities* utilities = render_.DrawnView();
        if (!utilities) return;
        DrawContext draw(context, *utilities, pass_);
        if (std::getenv("SC4_DEBUG")) {
            static int printed = 0;
            if (printed++ < 4) {
                const sc4::TerrainFrustumPlanes& f = draw.DrawFrustum();
                std::fprintf(stderr, "terrain pass %d: zoom %d rot %d draw frustum z %.1f..%.1f left (%.1f,%.1f)+(%.1f,%.1f) right (%.1f,%.1f)+(%.1f,%.1f) plane %.3f %.3f %.3f %.3f\n", pass_, draw.Zoom(), draw.Rotation(), f.minZ, f.maxZ,
                             f.leftOrigin[0], f.leftOrigin[1], f.leftDir[0], f.leftDir[1], f.rightOrigin[0], f.rightOrigin[1], f.rightDir[0], f.rightDir[1], f.planeA, f.planeB, f.planeC, f.planeD);
            }
        }
        if (!platform::tPreparingPicture) FollowGround(view_, draw.Zoom(), draw.Rotation());   // else ReadyTerrainView did
        if (!GroundIsOurs()) return;
        view_.Update(draw);
        if (std::getenv("SC4_DEBUG")) {
            static int cull = 0;
            if (cull++ < 2) {
                int b = 0, e = 0; const std::int32_t* cs = nullptr; const std::int32_t* ce = nullptr;
                view_.GetCullingInfo(&b, &e, &cs, &ce);
                std::fprintf(stderr, "terrain cull rows %d..%d first-row cols %d..%d last-row cols %d..%d\n", b, e, cs ? cs[b] : -1, ce ? ce[b] : -1, cs && e > 0 ? cs[e - 1] : -1, ce && e > 0 ? ce[e - 1] : -1);
            }
        }
    }

private:
    sc4::cSC43DRender& render_;
    sc4::cSTETerrainView3D& view_;
    int pass_;
    std::uint32_t refs_ = 1;
};

// The view's three overlay managers as the terrain caches them at DoPostCityInit (Windows view +0xa8 / +0xb0 / vslot 0xb0 with
// 0). The port makes the managers with the city view (AttachDecalOverlays), which may come after that, so the terrain keeps a
// stable handle per manager and its host resolves the manager itself at each call (AddOverlayDecal): the terrain-paint brush
// (BrushFnPaint) refuses without one, as the original does without a view.
class OverlayManagerHandle final : public cIGZUnknown {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
};
OverlayManagerHandle g_overlayHandles[3];

// The view as the terrain holds it (cISTETerrainView at +0x110): RedisplayTerrain re-lights through it, and with it
// set the terrain posts the "terrain changed" messages the view re-reads its heights from.
class TerrainViewLink final : public sc4::ITerrainView {
public:
    explicit TerrainViewLink(sc4::cSTETerrainView3D& view) : view_(view) {}
    cIGZSerializable* Serializable() override { return &view_; }
    bool Init(sc4::cSTETerrain* terrain) override { return view_.Init(terrain); }
    void Shutdown() override { view_.Shutdown(); }
    void MarkTextureSpanInfoDirty(std::int32_t firstRow, std::int32_t lastRow) override {
        if (!sc4::cSTETerrainView3D::Follows()) sc4::cSTETerrainView3D::MarkTextureSpanInfoDirty(firstRow, lastRow);   // else the copy brings it
    }
    void SetLightingUpdateRect(const sc4::TerrainRect* r) override { view_.SetLightingUpdateRect(r); }
    void ChangeTerrainType(std::int32_t terrainType) override { sc4::cSTETerrainView3D::ChangeTerrainType(terrainType); }
    void SetUpTexturesForCurrentTerrainTypeAndZoom(std::int32_t zoom) override { sc4::cSTETerrainView3D::SetUpTexturesForCurrentTerrainTypeAndZoom(zoom); }
    float MaxDisplayAltitude() const override { return view_.DisplayAltitudeHigh(); }
    float MinDisplayAltitude() const override { return view_.DisplayAltitudeLow(); }
    cIGZUnknown* OverlayManager(std::uint32_t index) override { return index < 3 ? &g_overlayHandles[index] : nullptr; }
    // The view's terrain-facing table (Windows 0x00ab43e8): +0x38 MarkSelected(cells, highlight color, clear first) for the
    // cells an edge reconcile is about to touch, +0x4c ClearCurrentSelections.
    void HighlightCells(const std::vector<sc4::TerrainPointI>& points, bool color, bool clear) override {
        std::vector<std::pair<int, int>> cells;
        cells.reserve(points.size());
        for (const sc4::TerrainPointI& p : points) cells.emplace_back(p.x, p.z);
        view_.MarkSelected(cells, color ? 1 : 0, clear);
    }
    void ClearCurrentSelections() override { view_.ClearCurrentSelections(); }
private:
    sc4::cSTETerrainView3D& view_;
};

}  // namespace

sc4::cSTETerrainView3D* g_terrainView = nullptr;
namespace {
// The closed city's view: out of reach of picks and culling at once, released when the next city's view is linked to its terrain
// (the old terrain's Shutdown still calls into it through the link when the city closes after its screen).
sc4::cSTETerrainView3D* g_retiredTerrainView = nullptr;
}  // namespace

namespace {
sc4::cSTETerrainView3D* g_loadedTerrainView = nullptr;   // the city file's view, until AttachTerrainView takes it
}  // namespace

void KeepLoadedTerrainView(sc4::cSTETerrainView3D* view) {
    if (g_loadedTerrainView) g_loadedTerrainView->Release();
    g_loadedTerrainView = view;
}

void NativeTerrainGridCommand(bool toggle) {
    if (!g_terrainView) { std::printf("terraingrid: no terrain view\n"); return; }
    if (toggle && SL::spMS2) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(0x277a9364);
        SL::spMS2->MessageSend(message);
        message->Release();
    }
    std::printf("terraingrid: grid %d\n", int(g_terrainView->GetDisplayGridFlag()));
}

void NativeLevelCellsCommand(bool one, int x, int z) {
    if (!g_terrainView) { std::printf("levelcells: no terrain view\n"); return; }
    if (!one) { std::printf("levelcells: %zu\n", g_terrainView->LevelledCellCount()); return; }
    float height = 0.0f;
    if (g_terrainView->CellLevelHeight(x, z, height)) std::printf("levelcells: cell %d %d level at %.3f\n", x, z, height);
    else std::printf("levelcells: cell %d %d not level\n", x, z);
}

cIGZMessageTarget2* TerrainViewListener() { return &g_viewMessages; }

void DetachTerrainView() {
    if (!g_terrainView) return;
    if (g_retiredTerrainView) g_retiredTerrainView->Release();
    g_retiredTerrainView = g_terrainView;
    g_terrainView = nullptr;
}

bool TerrainCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) {
    if (!g_terrainView) return false;
    g_terrainView->GetCullingInfo(&rowBegin, &rowEnd, &colStart, &colEnd);
    return colStart && colEnd;
}
scene::MeshCell TerrainViewCellMesh(int x, int z) {
    scene::MeshCell cell;
    if (!g_terrainView) return cell;
    cell.level = g_terrainView->CityCellLevel(x, z, cell.height);
    if (cell.level) return cell;
    g_terrainView->CellTriangles(x, z, cell.even, cell.odd);
    return cell;
}
// The whole viewport's row tables: what a pass drawn every frame outside the terrain draw needs (with the backing store the terrain
// is drawn only where the view changed, so its draw-frustum tables cover that region alone).
bool TerrainViewCullingInfo(int& rowBegin, int& rowEnd, const std::int32_t*& colStart, const std::int32_t*& colEnd) {
    if (!g_terrainView) return false;
    g_terrainView->GetViewCullingInfo(&rowBegin, &rowEnd, &colStart, &colEnd);
    return colStart && colEnd;
}
// Built-in mod "simthread": the camera that the caller goes by may have moved without a message to the terrain view (the drawing has one
// of its own; the city's follows it in a step). Main thread.
static void NoteView(sc4::cSC43DRender& render) {
    static std::array<float, 5> before{};
    const sc4::cSC4CameraControl* control = render.GetCameraControl();
    if (!g_terrainView || !control) return;
    const std::array<float, 5> now{control->LevelOffset().x, control->LevelOffset().y, control->PixelPerWorld(), static_cast<float>(control->Rotation()), control->PitchAngle()};
    if (now == before) return;
    before = now;
    g_terrainView->ViewMoved();
}
scene::ViewRows NextTerrainViewRows(sc4::cSC43DRender& render, SC4DrawContext* context) {
    NoteView(render);
    scene::ViewRows rows;
    rows.known = TerrainViewCullingInfo(rows.rowBegin, rows.rowEnd, rows.colStart, rows.colEnd);
    SC4ViewUtilities* utilities = render.GetViewUtilities();
    static sc4::TerrainFrustumCull next;
    if (!g_terrainView || !context || !utilities || !g_terrainView->NextViewCull(DrawContext(*context, *utilities, 0), next)) return rows;
    return {true, next.rowBegin, next.rowEnd, next.colStart.data(), next.colEnd.data()};
}

namespace {
ViewHost g_viewHost;

}  // namespace

scene::TerrainState TerrainViewCityState(sc4::cSC43DRender& render) {
    SC4ViewUtilities* utilities = render.GetViewUtilities();
    if (!g_terrainView || !utilities || !g_groundScene || g_terrainView->Terrain() != &g_groundScene->Terrain()) return {};
    const scene::TerrainState state = g_terrainView->CityState(utilities->Zoom(), utilities->Rotation());
    if (!state.plumbing || platform::CitySimThreadMode() != platform::SimThreadMode::Normal) {   // lockstep and a tutorial city draw them with the city
        g_groundScene->feed.pipes.clear();
        return state;
    }
    // The cells that this view shows, between the lowest and the highest ground, and not those that were drawn last: it may have jumped.
    const auto& corner = utilities->ViewFrustumBounds().corner;   // four near ones, then the far ones
    float low[2] = {FLT_MAX, FLT_MAX}, high[2] = {-FLT_MAX, -FLT_MAX};
    for (int i = 0; i < 4; ++i)
        for (const float height : {state.lowest, state.highest}) {
            const float along = (height - corner[i][1]) / (corner[i + 4][1] - corner[i][1]);
            for (int axis = 0; axis < 2; ++axis) {
                const float at = corner[i][axis * 2] + along * (corner[i + 4][axis * 2] - corner[i][axis * 2]);
                low[axis] = std::min(low[axis], at);
                high[axis] = std::max(high[axis], at);
            }
        }
    constexpr float kCell = 16.0f, kMost = 100000.0f;
    const auto cell = [&](float at) { return static_cast<std::int32_t>(std::clamp(at, -kMost, kMost) / kCell); };
    const auto changed = g_terrainView->TakePipes({cell(low[0]), cell(low[1]), cell(high[0]), cell(high[1])});
    for (const sc4::TerrainRect& r : changed)
        render.RedrawPlace({{static_cast<float>(r.left) * kCell, state.lowest, static_cast<float>(r.top) * kCell},
                            {static_cast<float>(r.right + 1) * kCell, state.highest, static_cast<float>(r.bottom + 1) * kCell}});
    return state;
}
// Before a picture whose static view is drawn without the city. The shadows and decals are
// drawn within the rows that are in view, which the terrain's own draw would only work out later.
bool ReadyTerrainView(sc4::cSC43DRender& render) {
    if (!g_terrainView) return true;
    const DrawContext draw(*render.GetDrawContext(), *render.GetViewUtilities(), 0);
    if (!FollowGround(*g_terrainView, draw.Zoom(), draw.Rotation())) return false;
    if (const sc4::cSC4LightingManager* lighting = LightingManager()) g_groundScene->CatchUpLight(*lighting);
    NoteView(render);
    g_terrainView->ComputeViewFrustumOptimizationInfo(draw);
    return true;
}
static bool FollowsCopy() {
    return g_groundScene && g_terrainView && g_terrainView->Follows() && g_groundScene->drawing.HasTerrain() && g_terrainView->Terrain() == &g_groundScene->Terrain();
}
void FollowDrawnView(sc4::cSC43DRender& render) {
    if (!FollowsCopy()) return;
    NoteView(render);
    g_terrainView->ComputeViewFrustumOptimizationInfo(DrawContext(*render.GetDrawContext(), *render.GetViewUtilities(), 0));
}
void BuildDrawnGround() {
    if (!g_groundScene) return;
    if (!FollowsCopy()) return g_groundScene->drawing.Build();
    scene::ViewRows rows;
    rows.known = TerrainViewCullingInfo(rows.rowBegin, rows.rowEnd, rows.colStart, rows.colEnd);
    rows.rowBegin = std::max(0, rows.rowBegin);
    rows.rowEnd = std::min(static_cast<int>(g_terrainView->Terrain()->CellCountZ()), rows.rowEnd);
    g_groundScene->drawing.Build(&rows);
}
void FollowStepGround() {
    if (g_terrainView && g_groundScene && &g_groundScene->Terrain() == g_terrainView->Terrain()) g_terrainView->Follow(&g_groundScene->drawing);
}
void PrepareTerrainView() {
    if (g_terrainView) g_terrainView->TakeGround();
}
void LoadTerrainSceneTexture(std::uint32_t instance) { g_viewHost.LoadTerrainTexture(instance); }

void DrawTerrainViewTexturedQuad(SC4DrawContext& dc, std::uint32_t x, std::uint32_t z, const float* uvs, float alpha, bool force) {
    if (!g_terrainView || !GroundIsOurs()) return;
    sc4::TerrainSurfacePoint quad[4];
    const std::uint16_t* indices = g_terrainView->TexturedTerrainQuad(x, z, uvs, alpha, force, quad);
    if (!indices) return;
    if (gd::cardTape) gd::cardTape->Ground(x, z);   // the mod "modernbase": what is written down now lies on this cell
    dc.SetIndexBuffer(6, indices);
    dc.SetVertexBuffer(0xb, 4, quad);
    dc.DrawPrimsIndexed(0, 0, 6);
}

sc4::ITerrainViewHost* NativeTerrainViewHost() { return &g_viewHost; }

bool AttachTerrainView(sc4::cSC43DRender& render, sc4::cSTETerrain& terrain, gd::cIGZGDriver* driver) {
    g_driver = driver;
    ViewHost& host = g_viewHost;
    host.SetTerrain(&terrain);
    if (std::getenv("SC4_DEBUG")) {
        for (int t = 0; t < 5; ++t) std::fprintf(stderr, "terrain type %d uses %zu textures\n", t, sc4::cSTETerrain::TexturesUsedInTerrainType(t).size());
        std::fprintf(stderr, "terrain type of this city: %d\n", terrain.TerrainType());
    }
    sc4::cSTETerrainView3D::StaticInit(&host);
    sc4::cSTETerrainView3D::SetTerrainSize(terrain.CellCountX(), terrain.CellCountZ());
    // The original's terrain draws with the view it read from the city file (cSTETerrain::Read sets +0x110; DoPostCityInit
    // 0x10073847e makes one through GZCOM only when there is none and Inits it). A loaded view keeps its saved grid switch
    // (Init reads the preference only when the view was not restored from a stream).
    sc4::cSTETerrainView3D* view = nullptr;
    if (g_loadedTerrainView && g_loadedTerrainView->Host() == &host) {
        view = g_loadedTerrainView;   // the reference the read gave
        g_loadedTerrainView = nullptr;
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "terrain: drawing with the city file's terrain view (grid %d)\n", int(view->GetDisplayGridFlag()));
    } else {
        KeepLoadedTerrainView(nullptr);
        view = new sc4::cSTETerrainView3D(&host);
        view->AddRef();
    }
    // DoPostCityInit (Windows 0x00749540, the renderer's 0x26d31ec1 handler 0x007cb0b0 calls it through terrain vslot 0xa0): the
    // terrain takes its view (the original makes or reuses +0xe8; here the link to the view chosen above) and runs its own
    // DoPostCityInit in the original's order: the zoom, the view's Init, the display on, the land simulator's catch-up
    // (weather vslot 0x14), the normals and cliff textures, the surface textures and colors (they are derived data: the file
    // stores altitudes and flags only), and the view's three overlay managers and wave system.
    g_selectionRender = &render;
    g_terrainView = view;
    // A cell whose hidden-triangle flags change (a road, a lot texture or a foundation came or went) gets its two triangles
    // again: the original's terrain writes the view's index table itself (cSTETerrainView3D::SetTriangleIndicesForCell).
    terrain.SetCellChangedCallback([](std::uint32_t z, std::uint32_t x) {
        if (g_terrainView && !g_terrainView->Follows()) g_terrainView->SetTriangleIndicesForCell(static_cast<int>(z), static_cast<int>(x));
    });
    static TerrainViewLink* link = nullptr;
    delete link;
    link = new TerrainViewLink(*view);
    if (g_retiredTerrainView) { g_retiredTerrainView->Release(); g_retiredTerrainView = nullptr; }
    terrain.SetView(link);
    const bool ok = terrain.DoPostCityInit();
    std::printf("city view: terrain view %s\n", ok ? "up" : "FAILED");
    if (!ok) { g_terrainView = nullptr; return false; }
    if (std::getenv("SC4_DEBUG")) {
        const auto& verts = terrain.Vertices();
        for (std::size_t idx : {std::size_t(129 * 64 + 64), std::size_t(129 * 30 + 40), std::size_t(129 * 100 + 90)}) {
            if (idx >= verts.size()) continue;   // a small city's grid (65 x 65) has fewer vertices
            const auto& v = verts[idx];
            std::fprintf(stderr, "terrain vertex %zu alt %.1f surface:", idx, v.altitude);
            for (int k = 0; k < 0x12; ++k) std::fprintf(stderr, " %02x", v.surface[k]);
            std::fprintf(stderr, "\n");
        }
    }
    // AddViewObject's list ids: 2 = drawn before the static view (view pass 0: the terrain), 0 = after it (view pass 2: the water)
    for (auto [pass, list] : {std::pair{0, 2}, std::pair{1, 0}}) {   // the renderer's list keeps the one reference
        auto* object = new PassObject(render, *view, pass);
        render.AddViewObject(object, list, 100);
        object->Release();
    }
    // cSTETerrainView3D::Init (0x004f74a4) makes the shore ripples at this + 0x70
    if (sc4::cSC4City* city = HostCity()) AttachWaterRipple(render, terrain, city->SizeX(), city->SizeZ());
    AttachVolcanoLava(render);
    return true;
}

}  // namespace native
