#include "platform/LiveCount.h"
#include "platform/CityLock.h"
#include "platform/Painting.h"
#include "platform/PerfLog.h"
#include "platform/SimClock.h"
#include "platform/SimProfile.h"
#include "app/CalloutView.h"
#include "app/FshTexture.h"
#include "app/NativeCityView.h"
#include "app/NativeWinMgr.h"
#include "gz/Cursor.h"
#include "app/NativeMods.h"
#include "app/NativeAnimationTicks.h"
#include "app/NativeAutomataViews.h"
#include "app/NativeCity.h"
#include "rz/cRZVersion.h"
#include "sc4/Exemplar.h"
#include "sc4/Simulator.h"
#include "sc4/StaticScene.h"
#include "sc4/ModelBackgroundLoader.h"
#include "app/NativeCitySystems.h"
#include "app/NativeViewFilterSet.h"
#include "sc4/View3DWin.h"
#include "sc4/PathInfo.h"
#include "sc4/UndergroundPieceModel.h"
#include "app/NativeModelMaker.h"
#include "app/TextureCounts.h"
#include "app/NativeMoverModels.h"
#include "app/NativeLighting.h"
#include "sc4/LightingManager.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

#include "render/SimGL.h"
#include "s3d/ModelProcessor.h"
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <typeinfo>
#include <utility>
#include <vector>

#include "sc4/LotDeveloper.h"
#include "sc4/Render3D.h"
#include "app/NativeAnimationCoordinator.h"
#include "app/NativeDecalOverlay.h"
#include "app/NativeEffects.h"
#include "app/NativeGroundScene.h"
#include "app/NativeSceneTextures.h"
#include "app/NativeShadowOverlay.h"
#include "app/TextureHold.h"
#include "app/TextureRelease.h"
#include "app/TurningLane.h"
#include "app/NativeTerrainView.h"
#include "app/NativeUi.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/cIGZPersistDBSerialRecord.h"
#include "render/gd/IGZGDriver.h"
#include "render/gd/GLGDriver.h"
#include "render/gd/TextureTable.h"
#include "s3d/FSH.h"
#include "sc4/CameraControl.h"
#include "sc4/QuadGrid.h"
#include <set>
#include "s3d/MaterialManager.h"
#include "s3d/ModelInstance.h"
#include "s3d/ModelInstanceAnimatedMesh.h"
#include "s3d/S3DModel.h"
#include "sc4/CellTextureModel.h"
#include "sc4/DrawContext.h"
#include "sc4/RenderProperties.h"
#include "sc4/SceneMemory.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/ModelMaker.h"
#include "sc4/ModelMakerUtility.h"
#include "sc4/OverlayManager.h"
#include "sc4/NetworkOccupantModel.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/OccupantFilters4.h"
#include "sc4/PlaceableObject.h"
#include "sc4/PowerPoleOccupant.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ViewUtilities.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "sc4/UndergroundConnectionOccupant.h"
#include "app/NativeNetworkManager.h"
#include "app/NativeZoneDeveloperHost.h"
#include "app/NativeRenderProperties.h"
#include "sc4/Lot.h"

namespace native {
bool NativeAddRetainingWallModels(sc4::cISC4Occupant* occupant, bool create, bool addToRenderer);   // app/NativeLotWalls.cpp
bool NativeCurrentInputControlIsPlayerDrive();   // app/NativePlayerDrive.cpp
}  // namespace native

namespace native {
// app/NativeTerrainHiding.cpp: the occupant side of the model maker's terrain hiding
bool TerrainHidingNetworkFlags(sc4::cISC4Occupant* occupant, std::uint32_t mask, std::uint32_t& flags);
bool TerrainHidingUndergroundTriangles(sc4::cISC4Occupant* occupant, bool& even, bool& odd);
int TerrainHidingFoundationUsage(sc4::cISC4Occupant* occupant);
bool TerrainHidingLotFlagsAt(int x, int z, std::uint32_t& flags);
void TerrainHidingDescribeCell(int x, int z);
void TerrainHidingDescribeDefaultFilter();

namespace {

constexpr std::uint32_t kFshType = 0x7ab50e44;
constexpr std::uint32_t kModelTextureGroup = 0x1abe787d;   // the S3D textures of buildings, props and flora
constexpr std::uint32_t kGZIID_cIS3DResModel = 0x9ad0e7e3;
constexpr std::uint32_t kGZCLSID_cS3DResModelFactory = 0x5ad0e81d;

gd::cIGZGDriver* g_driver = nullptr;
std::atomic<int> g_modelsLoaded = 0, g_modelsFailed = 0, g_instances = 0;   // an advisor's head is made without the city
int g_inserted = 0;

int TextureZoom() {   // -1 without a city view
    const SC4ViewUtilities* view = CityRenderer() ? CityRenderer()->GetViewUtilities() : nullptr;
    return view ? view->Zoom() : -1;
}

// ---- texture bindings -------------------------------------------------------------------------------------------
}  // namespace
// A material layer points at a texture binding whose first word points at the texture record that starts with the
// driver texture id; one binding per FSH, kept while something uses it (app/TextureHold.h).
struct TextureBinding {
    const std::uint32_t* record = &id;
    std::uint32_t id = 0;
    int width = 0, height = 0;   // SC4_TEXDEBUG
    std::uint32_t group = 0, instance = 0;   // the key it was asked for (the binding factory's GetTextureKey)
    TextureBinding* lit = nullptr;   // its lit twin (SwappedTexture), which it holds
    TextureHold hold;
    std::size_t bytes = 0;   // of its texture
    bool own = false;        // the main thread's cache, not the city's
};
namespace {
using TextureRecords = std::map<std::pair<std::uint32_t, std::uint32_t>, std::unique_ptr<TextureBinding>>;
TextureRecords& g_textureRecords = *new TextureRecords;   // never destroyed: a model resource may end after the statics
TextureRecords& g_ownRecords = *new TextureRecords;       // the main thread's: an advisor's head, in no picture of the city; never released
constexpr std::uint32_t kTurningLaneGroup = 0x0cbc4f30;   // port (mod "roadstyles"): ours, + the closed sides; the instance is the game's picture

// The picture of road piece `instance` (piece + 16 * surroundings + zoom) with a turning lane. The centre line is of the piece, from its
// two car paths and its nearest picture; false: a crossing, an end or a corner filler, or a picture without a yellow line.
bool PaintTurningLane(std::vector<s3d::FshLevel>& levels, std::uint32_t instance, unsigned closes) {
    platform::AssertCityOwner("PaintTurningLane");
    static std::map<std::uint32_t, turninglane::Line> lines;
    const std::uint32_t piece = instance & ~0xffu;
    const auto [found, made] = lines.try_emplace(piece);
    std::vector<std::uint8_t> bytes;
    s3d::FshFile file;
    std::vector<s3d::FshLevel> nearest;
    sc4::INetworkOccupantPathHost* host = sc4::NetworkOccupantPathHost();
    if (sc4::cISC4PathInfo* paths = made && host ? host->LoadPathInfo({0x296678f7, 0x69668828, piece}) : nullptr) {
        std::vector<std::uint32_t> cars;
        std::vector<turninglane::Line> ways;
        for (std::uint8_t side = 0; side < 4; ++side) {
            std::vector<std::uint32_t> keys;
            paths->GetPathsFromEntryEdge(1, side, keys);
            for (const std::uint32_t key : keys) {
                cars.push_back(key);
                turninglane::Line& way = ways.emplace_back();
                for (const cS3DVector3& p : paths->GetPath(key, nullptr)->points) way.push_back({p.x, -p.z});
            }
        }
        if (cars.size() == 2 && (cars[0] & 0xff) == ((cars[1] >> 8) & 0xff) && (cars[1] & 0xff) == ((cars[0] >> 8) & 0xff) && ways[0].size() > 1 &&
            ways[1].size() > 1 && LoadResourceBytes(kFshType, kModelTextureGroup, piece + 4, bytes) && file.Open(bytes.data(), bytes.size()) &&
            file.DecodeLevels(0, nearest) && nearest[0].width == nearest[0].height)
            found->second = turninglane::Centre(ways[0], ways[1], {nearest[0].rgba, nearest[0].width});
        paths->Release();
    }
    if (found->second.empty()) return false;
    for (s3d::FshLevel& level : levels)
        if (level.width != level.height || !turninglane::Paint({level.rgba, level.width}, found->second, closes, (instance & 0xf) > 1)) return false;
    return true;
}

void LoadTextureRecord(TextureBinding& slot, TextureKind kind) {
    const std::uint32_t group = slot.group, instance = slot.instance;
    std::vector<std::uint8_t> bytes;
    if (!g_driver) return;
    platform::SimProfileScope whole("model texture: whole");
    bool found;
    {
        platform::SimProfileScope lap("model texture: bytes");
        found = LoadResourceBytes(kFshType, kModelTextureGroup, instance, bytes) || LoadResourceBytes(kFshType, group, instance, bytes);
    }
    if (!found) {
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "s3d: texture %08x (model group %08x) not found\n", instance, group);
        return;
    }
    s3d::FshFile file;
    std::vector<s3d::FshLevel> levels;
    {
        platform::SimProfileScope lap("model texture: decode");
        const bool lane = (group & ~0xfu) == kTurningLaneGroup;
        if (!file.Open(bytes.data(), bytes.size()) || file.FrameCount() == 0 || !(lane ? file.DecodeLevels(0, levels) : ReadFshLevels(file, 0, levels))) return;
        if (lane && !PaintTurningLane(levels, instance, group & 0xf)) return;
    }
    platform::SimProfileScope lap("model texture: upload");
    const std::uint32_t id = CreateFshTexture(*g_driver, levels);
    CountTexture(kind, levels);
    for (const s3d::FshLevel& level : levels) slot.bytes += level.Bytes();
    OCB_LIVE_INC("gltex_cached");   // a keyed cache's texture: the leak kits judge gltex less these
    static const char* only = std::getenv("SC4_GDONLYTEX");   // debug: draw only the meshes of this FSH instance
    if (only && std::strtoul(only, nullptr, 16) == instance) gd::cGLGDriver::SetDebugOnlyTexture(id);
    slot.id = id;
    slot.width = levels[0].width;
    slot.height = levels[0].height;
}
constexpr std::uint32_t kLotTextureGroup = 0x0986135e;
// Whoever keeps the binding counts it in hold.uses; who only looks has it for a while.
TextureBinding* TextureRecord(std::uint32_t group, std::uint32_t instance, TextureKind kind = TextureKind::Other) {
    const bool own = platform::OnMainThread() && !platform::OwnsCityLock();   // the main thread's: an advisor's head, in no picture of the city
    auto& slot = (own ? g_ownRecords : g_textureRecords)[{group, instance}];
    if (!slot) {
        slot = std::make_unique<TextureBinding>();
        slot->group = group;
        slot->instance = instance;
        slot->own = own;
        LoadTextureRecord(*slot, kind);
    }
    slot->hold.used = true;
    return slot.get();
}
// For who keeps the number alone (effects, the region's clouds, previews): it stays good.
const TextureBinding* PinnedTextureRecord(std::uint32_t group, std::uint32_t instance) {
    TextureBinding* binding = TextureRecord(group, instance);
    binding->hold.pinned = true;
    return binding;
}

// A level of a model texture times the tint, on the stored texels, with the kernel Windows 0x00492cc0 picks by format. The block
// kernels work on the 5-bit end colors, so a full tint of 255 still darkens by 1/32, and the one for the 16-byte blocks takes the
// color indices from the alpha half of the block (0x008d0e96 reads +4 and stores at +0xc): the grain of a tinted texture comes from
// its alpha. As the original does, a level is passed as one row of pixels (of blocks).
void TintLevel(std::uint32_t code, const std::uint8_t* from, std::size_t bytes, std::uint8_t* to, std::uint32_t argb) {
    const auto n = static_cast<std::uint32_t>(bytes);
    switch (code) {
        case 0x7d: nRZSimGL::TintTexture_ARGB8888(to, 0, from, 0, n / 4, 1, argb); break;
        case 0x7f: nRZSimGL::TintTexture_RGB888(to, 0, from, 0, n / 3, 1, argb); break;
        case 0x7e: nRZSimGL::TintTexture_ARGB1555(to, 0, from, 0, n / 2, 1, argb); break;
        case 0x6d: nRZSimGL::TintTexture_ARGB4444(to, 0, from, 0, n / 2, 1, argb); break;
        case 0x60: nRZSimGL::TintTexture_DXT1(to, 0, from, 0, n / 8 * 4, 4, argb); break;
        case 0x61: case 0x62: nRZSimGL::TintTexture_DXT2345(to, 0, from, 0, n / 16 * 4, 4, argb); break;
        default: break;
    }
}

// RebuildDynamicTexture's tinted texture (model-maker.md 11.2): the FSH `instance` of the model texture group times the tint.
// One texture per instance, tinted again in place when the light colour changes (the sun's colour moves through the day, so a
// texture per tint would pile up): the binding the models hold stays the same.
const TextureBinding* TintedTextureRecord(std::uint32_t instance, std::uint32_t argb) {
    struct Tinted {
        TextureBinding binding;
        s3d::FshFile file;
        std::uint32_t argb = 0;
        bool tried = false, usable = false;
    };
    static std::map<std::uint32_t, std::unique_ptr<Tinted>> cache;
    auto& entry = cache[instance];
    if (!entry) entry = std::make_unique<Tinted>();
    Tinted& t = *entry;
    if (!t.tried) {
        t.tried = true;
        t.binding.group = kModelTextureGroup;
        t.binding.instance = instance;
        std::vector<std::uint8_t> bytes;
        t.usable = g_driver && LoadResourceBytes(kFshType, kModelTextureGroup, instance, bytes) && t.file.Open(bytes.data(), bytes.size()) &&
                   t.file.FrameCount() != 0;
    }
    if (!t.usable || !g_driver) return &t.binding;
    if (t.binding.id != 0 && t.argb == argb) return &t.binding;
    std::vector<s3d::FshLevel> levels;
    if (!t.file.DecodeLevels(0, levels, 0xffffffffu, false, [argb](std::uint32_t code, const std::uint8_t* from, std::size_t bytes, std::uint8_t* to) {
            TintLevel(code, from, bytes, to, argb);
        })) {
        t.usable = false;
        return &t.binding;
    }
    if (t.binding.id == 0) {
        t.binding.id = CreateFshTexture(*g_driver, levels);
        CountTexture(TextureKind::Model, levels);
        OCB_LIVE_INC("gltex_cached");
    } else {
        LoadFshLevels(*g_driver, t.binding.id, levels);
    }
    t.binding.width = levels[0].width;
    t.binding.height = levels[0].height;
    t.argb = argb;
    return &t.binding;
}

// The lot base textures (group 0x0986135e): every frame of the FSH as a driver texture, with the alpha flag the
// binding factory reports (GetBindingInfo @ 0x1003078d6: the format of the frames has alpha bits).
struct LotTexture {
    std::vector<std::uint32_t> ids;
    sc4::CellTextureBinding binding;
    bool told = false;   // the drawing's table has it (app/NativeSceneTextures.h)
    TextureHold hold;    // uses: the binding's own count
    std::size_t bytes = 0;
};
using LotTextures = std::map<std::uint32_t, std::unique_ptr<LotTexture>>;
LotTextures& g_lotTextures = *new LotTextures;   // as g_textureRecords
const sc4::CellTextureBinding* LotTextureBinding(std::uint32_t instance) {
    auto& slot = g_lotTextures[instance];
    if (!slot) {
        slot = std::make_unique<LotTexture>();
        std::vector<std::uint8_t> bytes;
        s3d::FshFile file;
        if (g_driver && LoadResourceBytes(kFshType, kLotTextureGroup, instance, bytes) && file.Open(bytes.data(), bytes.size())) {
            for (std::uint32_t i = 0; i < file.FrameCount(); ++i) {
                std::vector<s3d::FshLevel> levels;
                s3d::FshFrameInfo info;
                if (!ReadFshLevels(file, i, levels) || !file.GetFrame(i, info)) continue;
                if (s3d::HasAlphaBits(info)) slot->binding.hasAlpha = true;
                const std::uint32_t id = CreateFshTexture(*g_driver, levels);
                CountTexture(TextureKind::Lot, levels);
                for (const s3d::FshLevel& level : levels) slot->bytes += level.Bytes();
                OCB_LIVE_INC("gltex_cached");   // a keyed cache's texture: the leak kits judge gltex less these
                slot->ids.push_back(id);
            }
        }
        slot->binding.frames = slot->ids.empty() ? nullptr : slot->ids.data();
        slot->binding.frameCount = static_cast<std::uint32_t>(slot->ids.size());
    }
    slot->hold.used = true;
    if (!slot->told && platform::SimThreadActive()) {
        slot->told = true;
        g_sceneTextures.Set({kLotTextureGroup, instance}, {slot->ids, slot->binding.hasAlpha});
    }
    return slot->ids.empty() ? nullptr : &slot->binding;
}

// The caches tell the drawing's table. It asks for lot and terrain textures only.
void LoadSceneTexture(const scene::TextureKey& key) {
    if (key.group == kLotTextureGroup) LotTextureBinding(key.instance);
    else if (key.group == kTerrainTextureGroup) LoadTerrainSceneTexture(key.instance);
}

// Every frame of an FSH {0x7ab50e44, group, instance} as a driver texture, in file order (an animated texture binding: the
// water ripples cycle through them). Kept for the process: few, and their users keep the numbers; empty when the resource is missing.
const std::vector<std::uint32_t>& FrameTextureIds(std::uint32_t group, std::uint32_t instance) {
    platform::AssertCityOwner("FrameTextureIds");   // the cache: the lava's and the ripples' ticks, and their drawing with the city
    static std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> cache;
    auto found = cache.find({group, instance});
    if (found != cache.end()) return found->second;
    std::vector<std::uint32_t>& ids = cache[{group, instance}];
    std::vector<std::uint8_t> bytes;
    s3d::FshFile file;
    if (!g_driver || !LoadResourceBytes(kFshType, group, instance, bytes) || !file.Open(bytes.data(), bytes.size())) return ids;
    for (std::uint32_t i = 0; i < file.FrameCount(); ++i) {
        std::vector<s3d::FshLevel> levels;
        if (!ReadFshLevels(file, i, levels)) continue;
        const std::uint32_t id = CreateFshTexture(*g_driver, levels);
        CountTexture(TextureKind::Other, levels);
        OCB_LIVE_INC("gltex_cached");   // a keyed cache's texture: the leak kits judge gltex less these
        ids.push_back(id);
    }
    return ids;
}

// ---- the S3D model resource ------------------------------------------------------------------------------------
// The parsed model converted to what SC4DrawContext::RenderMesh draws: every vertex group as V3F_C4UB_T2F, the index
// groups, one draw list per primitive group and one cS3DMaterial per material (frame 0 of every mesh).
class ResModel final : public cGZPersistResource, public s3d::cIS3DResModel {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIS3DResModel) {
            *out = static_cast<s3d::cIS3DResModel*>(this);
            AddRef();
            return true;
        }
        return cGZPersistResource::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZPersistResource::AddRef(); }
    std::uint32_t Release() override { return cGZPersistResource::Release(); }

    bool CreateModelInstance(std::uint32_t, s3d::cIS3DModelInstance** out) override {
        *out = nullptr;
        if (meshes_.empty()) return false;
        auto* instance = new s3d::cS3DModelInstance();
        Fill(instance);
        instance->AddRef();
        *out = instance;
        return true;
    }
    // The same fill in a cS3DModelInstanceAnimated (GetModelInstance 0x0034df5e: GetMeshAndMaterial into it, then the resource).
    bool CreateAnimatedModelInstance(std::uint32_t, s3d::cIS3DModelInstanceAnimated** out) override {
        *out = nullptr;
        if (meshes_.empty()) return false;
        auto* instance = new s3d::cS3DModelInstanceAnimated();
        Fill(instance);
        instance->AddRef();
        *out = instance;
        return true;
    }
    void Fill(s3d::cS3DModelInstance* instance) {
        for (std::size_t i = 0; i < meshes_.size(); ++i) {
            s3d::MeshRecord mesh{};
            std::memcpy(mesh.data(), &meshes_[i], sizeof(SC4Mesh));
            reinterpret_cast<s3d::cS3DVertexArray*>(const_cast<SC4MeshVertexGroup*>(meshes_[i].vertices))->AddRef();   // the record's count
            instance->Meshes().push_back(mesh);
            s3d::MaterialRecord material{};
            std::memcpy(material.data(), &materials_[i], sizeof(s3d::cS3DMaterial));
            instance->Materials().push_back(material);
        }
        instance->SetModelResource(this);
        instance->SetCountedVertexArrays(true);
        ++g_instances;
    }
    void ComputeBounds(cS3DBoundingBox& out) override { out = bounds_; }
    int FrameCount() const override { return static_cast<int>(frameMeshes_.size()); }
    int FrameRate() const override { return frameRate_; }
    // Loads frame `frame` into an instance of this model (the instance's mesh / material records are frame 0's layout).
    bool SelectFrame(s3d::cIS3DModelInstance* instance, int frame) override {
        auto* concrete = instance ? instance->AsMeshInstance() : nullptr;
        if (!concrete || frame < 0 || frame >= static_cast<int>(frameMeshes_.size())) return false;
        const std::vector<SC4Mesh>& meshes = frameMeshes_[static_cast<std::size_t>(frame)];
        if (concrete->Meshes().size() != meshes.size()) return false;
        for (std::size_t i = 0; i < meshes.size(); ++i) {
            // the vertex array field is counted (cRZAutoRefCount): take the frame's array, drop the one it replaces
            auto*& slot = reinterpret_cast<s3d::ModelProcessorMesh*>(concrete->Meshes()[i].data())->vertexArray;
            s3d::cS3DVertexArray* frameArray = reinterpret_cast<s3d::cS3DVertexArray*>(const_cast<SC4MeshVertexGroup*>(meshes[i].vertices));
            s3d::cS3DVertexArray* keep = slot;
            std::memcpy(concrete->Meshes()[i].data(), &meshes[i], sizeof(SC4Mesh));
            slot = keep;                                       // the counted field changes only through the assignment
            s3d::AssignMeshVertexArray(slot, frameArray);
            std::memcpy(concrete->Materials()[i].data(), &frameMaterials_[static_cast<std::size_t>(frame)][i], sizeof(s3d::cS3DMaterial));
        }
        return true;
    }
    bool GetShadowMeshes(std::vector<s3d::ShadowMeshData>& out) override {
        out.clear();
        for (std::size_t i = 0; i < meshes_.size(); ++i) {
            const SC4MeshVertexGroup* group = meshes_[i].vertices;
            s3d::ShadowMeshData data;
            data.textureLayers = materials_[i].layerCount;
            data.texture = materials_[i].layers[0].texture;
            const auto* bytes = static_cast<const std::uint8_t*>(group->data);
            for (std::uint32_t v = 0; v < group->count; ++v) {
                float f[6];
                std::memcpy(f, bytes + std::size_t(v) * 24, 12);
                std::memcpy(f + 4, bytes + std::size_t(v) * 24 + 16, 8);
                data.points.push_back({f[0], f[1], f[2]});
                data.uvs.push_back({f[4], f[5]});
            }
            out.push_back(std::move(data));
        }
        return !out.empty();
    }

    const s3d::RegPointTable* RegPoints() const override { return regPoints_.empty() ? nullptr : &regPoints_; }

    bool Load(const std::uint8_t* data, std::size_t size) {
        s3d::Model model;
        if (!model.Parse(data, size)) return false;
        regPoints_ = model.regPoints;
        // Each vertex group becomes a counted cS3DVertexArray, as the original's meshes hold them (cRZAutoRefCount at mesh
        // record +0): the renderer reads it as its SC4MeshVertexGroup head (format, count, data), and the model processor
        // (lit / deformed effect models) swaps in its own converted copies. The file's format is kept for its input test.
        for (const s3d::VertexGroup& group : model.vertexGroups) {
            auto* array = new s3d::cS3DVertexArray();
            array->AddRef();
            array->format = gd::vf::V3F_C4UB_T2F;
            array->stride = 24;
            array->count = group.count;
            array->data = ConvertVertices(group);
            for (int k = 0; k < 3; ++k) {
                array->boundsMin[k] = group.min[k];
                array->boundsMax[k] = group.max[k];
            }
            const auto format = static_cast<std::int32_t>(group.format);
            array->sourceFormat = static_cast<std::uint32_t>(format < 0 ? format : nRZSimGL::PackStandardVertexFormat(format));
            const auto* head = reinterpret_cast<const SC4MeshVertexGroup*>(array);
            if (head->count != array->count || head->data != array->data.data()) {   // the shared layout (count +6, data +8)
                std::fprintf(stderr, "model resource: cS3DVertexArray does not match the mesh vertex record layout\n");
                std::abort();
            }
            vertexArrays_.push_back(array);
        }
        indexData_ = model.indexGroups;
        indexPointers_.resize(indexData_.size());
        for (std::size_t i = 0; i < indexData_.size(); ++i) indexPointers_[i] = indexData_[i].data();
        drawRecords_.resize(model.primitiveGroups.size());
        drawLists_.resize(model.primitiveGroups.size());
        for (std::size_t i = 0; i < model.primitiveGroups.size(); ++i) {
            for (const s3d::Primitive& p : model.primitiveGroups[i].primitives)
                drawRecords_[i].push_back(SC4MeshDrawRecord{p.type, p.first, p.count});
            drawLists_[i].begin = drawRecords_[i].data();
            drawLists_[i].end = drawRecords_[i].data() + drawRecords_[i].size();
        }
        const std::uint32_t group = GetGroup();
        bool haveBounds = false;
        // Every frame of the ANIM chunk: frame f of a mesh is its f-th frame reference (meshes with fewer frames keep their
        // last one). Frame 0 is what static models draw and what the bounds cover.
        std::size_t frames = 1;
        for (const s3d::AnimMesh& mesh : model.meshes) frames = std::max(frames, mesh.frames.size());
        frameMeshes_.resize(frames);
        frameMaterials_.resize(frames);
        frameRate_ = model.frameRate;
        for (std::size_t f = 0; f < frames; ++f) {
            for (const s3d::AnimMesh& mesh : model.meshes) {
                if (mesh.frames.empty()) continue;
                const s3d::FrameRef& frame = mesh.frames[std::min(f, mesh.frames.size() - 1)];
                if (frame.vertexGroup >= vertexArrays_.size() || frame.primitiveGroup >= drawLists_.size()) continue;
                SC4Mesh out;
                out.vertices = reinterpret_cast<const SC4MeshVertexGroup*>(vertexArrays_[frame.vertexGroup]);
                out.indexGroup = frame.indexGroup < indexPointers_.size() ? &indexPointers_[frame.indexGroup] : nullptr;
                out.draws = &drawLists_[frame.primitiveGroup];
                frameMeshes_[f].push_back(out);
                frameMaterials_[f].push_back(frame.materialGroup < model.materials.size() ? BuildMaterial(model.materials[frame.materialGroup], group) : s3d::cS3DMaterial{});
                if (f != 0) continue;
                const s3d::VertexGroup& vg = model.vertexGroups[frame.vertexGroup];
                for (int k = 0; k < 3; ++k) {
                    bounds_.min[k] = haveBounds ? std::min(bounds_.min[k], vg.min[k]) : vg.min[k];
                    bounds_.max[k] = haveBounds ? std::max(bounds_.max[k], vg.max[k]) : vg.max[k];
                }
                haveBounds = true;
            }
        }
        meshes_ = frameMeshes_[0];
        materials_ = frameMaterials_[0];
        static const bool texDebug = std::getenv("SC4_TEXDEBUG") != nullptr;
        if (texDebug) {   // the model, its extent and every texture it binds with the texture's size
            std::string line = " vfmt";
            for (const s3d::VertexGroup& g : model.vertexGroups) {
                char part[24];
                std::snprintf(part, sizeof part, " %x/%u", g.format, g.stride);
                line += part;
                if (g.stride == 20 && g.count) {   // position + uv: the uv rectangle the group samples
                    float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
                    for (std::size_t v = 0; v < g.count; ++v) {
                        float uv[2];
                        std::memcpy(uv, g.data.data() + v * 20 + 12, 8);
                        for (int k = 0; k < 2; ++k) { lo[k] = std::min(lo[k], uv[k]); hi[k] = std::max(hi[k], uv[k]); }
                    }
                    char box[64];
                    std::snprintf(box, sizeof box, " uv[%.3f,%.3f..%.3f,%.3f]", lo[0], lo[1], hi[0], hi[1]);
                    line += box;
                }
            }
            for (const s3d::Material& m : model.materials)
                for (const auto& t : m.textures) {
                    const TextureBinding* b = TextureRecord(group, t.instance, TextureKind::Model);
                    char part[48];
                    std::snprintf(part, sizeof part, " %08x:%dx%d", t.instance, b->width, b->height);
                    line += part;
                }
            std::fprintf(stderr, "s3d model %08x/%08x size %.1f x %.1f x %.1f tex%s\n", group, GetInstance(), bounds_.max[0] - bounds_.min[0],
                         bounds_.max[1] - bounds_.min[1], bounds_.max[2] - bounds_.min[2], line.c_str());
        }
        return !meshes_.empty();
    }

    // SC4_TEXDEBUG / the probe: "group/instance tex instance:WxH ..." of frame 0's materials.
    std::string Describe() {
        char head[48];
        std::snprintf(head, sizeof head, "%08x/%08x", GetGroup(), GetInstance());
        std::string line = head;
        for (const s3d::cS3DMaterial& m : materials_)
            for (int i = 0; i < m.layerCount && i < 2; ++i) {
                const auto* binding = reinterpret_cast<const TextureBinding*>(m.layers[i].texture);
                char part[48];
                std::snprintf(part, sizeof part, " %08x:%dx%d", m.layers[i].textureId, binding ? binding->width : -1,
                              binding ? binding->height : -1);
                line += part;
            }
        return line;
    }

private:
    ~ResModel() override {
        for (s3d::cS3DVertexArray* array : vertexArrays_) array->Release();
        for (const std::vector<s3d::cS3DMaterial>& frame : frameMaterials_)
            for (const s3d::cS3DMaterial& material : frame)
                for (const s3d::S3DMaterialLayer& layer : material.layers) HoldModelTexture(layer.texture, -1);   // BuildMaterial's
    }

    // Position first, then (by the stride of the standard formats) a colour and the first uv pair.
    static std::vector<std::uint8_t> ConvertVertices(const s3d::VertexGroup& g) {
        constexpr std::size_t kOut = 24;
        std::vector<std::uint8_t> out(std::size_t(g.count) * kOut);
        int colorAt = -1, uvAt = -1;
        switch (g.stride) {
            case 16: colorAt = 12; break;
            case 20: uvAt = 12; break;
            case 24: colorAt = 12; uvAt = 16; break;
            case 28: uvAt = 12; break;
            case 32: colorAt = 12; uvAt = 16; break;
            default: if (g.stride >= 20) uvAt = 12; break;
        }
        for (std::size_t i = 0; i < g.count; ++i) {
            const std::uint8_t* src = g.data.data() + i * g.stride;
            std::uint8_t* dst = out.data() + i * kOut;
            std::memcpy(dst, src, 12);
            const std::uint32_t white = 0xffffffffu;
            std::memcpy(dst + 12, colorAt >= 0 ? src + colorAt : reinterpret_cast<const std::uint8_t*>(&white), 4);
            if (uvAt >= 0) std::memcpy(dst + 16, src + uvAt, 8);
        }
        return out;
    }

    // What cS3DMaterialManager::CreateMaterial builds from the resource material, with the texture bound.
    static s3d::cS3DMaterial BuildMaterial(const s3d::Material& m, std::uint32_t group) {
        s3d::cS3DMaterial material;
        material.flags = static_cast<std::uint16_t>(m.flags | 0x180);
        material.b6 = m.depthFunc;
        material.b7 = m.alphaFunc;
        material.b8 = static_cast<std::uint8_t>(m.alphaThreshold >> 8);
        material.b9 = m.srcBlend;
        material.b10 = m.dstBlend;
        const std::size_t layers = std::min<std::size_t>(m.textures.size(), 2);
        material.layerCount = static_cast<std::uint8_t>(layers);
        for (std::size_t i = 0; i < layers; ++i) {
            s3d::S3DMaterialLayer& layer = material.layers[i];
            const s3d::TextureRef& ref = m.textures[i];
            layer.textureId = ref.instance;
            const std::uint8_t sampler[4] = {ref.wrapU, ref.wrapV, ref.magFilter, ref.minFilter};
            std::memcpy(layer.sampler, sampler, sizeof sampler);
            layer.texture = reinterpret_cast<std::uint64_t>(TextureRecord(group, ref.instance, TextureKind::Model));
            HoldModelTexture(layer.texture, 1);
        }
        for (std::size_t i = layers; i < 2; ++i) material.layers[i].used = 0xff;
        if (layers == 0) material.flags &= static_cast<std::uint16_t>(~0x20u);
        material.state = 1;
        material.refCount = 1;
        return material;
    }

    std::vector<s3d::cS3DVertexArray*> vertexArrays_;   // one counted reference each
    std::vector<std::vector<std::uint16_t>> indexData_;
    std::vector<const std::uint16_t*> indexPointers_;
    std::vector<std::vector<SC4MeshDrawRecord>> drawRecords_;
    std::vector<SC4MeshDrawList> drawLists_;
    std::vector<SC4Mesh> meshes_;
    std::vector<s3d::cS3DMaterial> materials_;
    std::vector<std::vector<SC4Mesh>> frameMeshes_;              // every animation frame (frame 0 = meshes_)
    std::vector<std::vector<s3d::cS3DMaterial>> frameMaterials_;
    int frameRate_ = 0;
    s3d::RegPointTable regPoints_;                               // the REGP chunk
    cS3DBoundingBox bounds_{{0, 0, 0}, {0, 0, 0}};
};

class ResModelFactory final : public cGZPersistResourceFactory {
public:
    using cGZPersistResourceFactory::CreateInstance;
    bool CreateInstance(std::uint32_t type, std::uint32_t iid, void** out) override {
        *out = nullptr;
        if (type != s3d::kResourceTypeModel) return false;
        auto* model = new ResModel();
        if (model->QueryInterface(iid, out)) return true;
        model->AddRef();
        model->Release();
        return false;
    }
    bool SerialRead(cIGZPersistResource& resource, cIGZPersistDBSerialRecord& record) override {
        void* raw = nullptr;
        if (!resource.QueryInterface(kGZIID_cIS3DResModel, &raw)) return false;
        auto* model = static_cast<ResModel*>(static_cast<s3d::cIS3DResModel*>(raw));
        const std::uint32_t size = record.GetSize() - record.GetPosition();
        std::vector<std::uint8_t> bytes(size);
        platform::SimProfileScope lap("model resource: read + parse (textures inside)");
        const bool ok = size && record.GetFieldVoid(bytes.data(), size) && model->Load(bytes.data(), bytes.size());
        if (!ok && std::getenv("SC4_DEBUG")) std::fprintf(stderr, "s3d: model %08x/%08x failed to load (%u bytes)\n", resource.GetGroup(), resource.GetInstance(), size);
        model->Release();
        ++(ok ? g_modelsLoaded : g_modelsFailed);
        return ok;
    }
    bool SerialWrite(cIGZPersistResource&, cIGZPersistDBSerialRecord&) override { return false; }
};

// ---- hosts ------------------------------------------------------------------------------------------------------
sc4::cSC43DRender* g_render = nullptr;


// The current city: SL::spCity, as the original asks (a pointer kept from an earlier city outlives it).
sc4::cSC4City* CurrentCity() { return dynamic_cast<sc4::cSC4City*>(SL::spCity); }

// One loaded mesh record (SC4Mesh: vertex group, index buffer, draw records) as SC4ViewUtilities::MeshPick walks it: the draw
// records are the primitive groups, the vertex stride follows the vertex group's format.
class MeshPickView final : public IMeshPickHost {
public:
    explicit MeshPickView(const SC4Mesh& mesh) : mesh_(mesh) {}
    bool HasPickableVertices() const override { return mesh_.vertices && mesh_.vertices->count != 0; }
    int PrimitiveGroupCount() const override {
        return mesh_.draws && mesh_.draws->begin ? static_cast<int>(mesh_.draws->end - mesh_.draws->begin) : 0;
    }
    void InitTriangleIterator(s3d::cS3DTriangleIterator& iterator, int group) const override {
        s3d::MeshView view;
        view.vertexFormat = mesh_.vertices->format;
        view.vertexStride = static_cast<std::uint16_t>(s3d::StandardVertexStride(static_cast<std::int32_t>(mesh_.vertices->format)));
        view.vertexData = static_cast<const std::uint8_t*>(mesh_.vertices->data);
        view.indexData = mesh_.indexGroup ? *mesh_.indexGroup : nullptr;
        static_assert(sizeof(s3d::MeshPrimitive) == sizeof(SC4MeshDrawRecord), "a draw record is a primitive group");
        view.primitives = reinterpret_cast<const s3d::MeshPrimitive*>(mesh_.draws->begin);
        iterator.Init(view, group);
    }
private:
    SC4Mesh mesh_;
};
class MeshListView final : public IMeshMaterialHost {
public:
    explicit MeshListView(s3d::cS3DMeshAndMaterial* meshes) {
        const int count = meshes ? meshes->MeshCount() : 0;
        for (int i = 0; i < count; ++i) {
            SC4Mesh mesh;
            std::memcpy(&mesh, meshes->Mesh(static_cast<unsigned>(i)).data(), sizeof mesh);
            views_.emplace_back(mesh);
        }
    }
    int MeshCount() const override { return static_cast<int>(views_.size()); }
    const IMeshPickHost* Mesh(int index) const override { return &views_[static_cast<std::size_t>(index)]; }
private:
    std::vector<MeshPickView> views_;
};

class ModelInstanceHost final : public s3d::IModelInstanceHost {
public:
    bool ModelPick(cSC4PickContext* context, s3d::cIS3DModelInstance* instance, s3d::cS3DMeshAndMaterial* meshes) override {
        if (!context || !instance) return false;
        return SC4ViewUtilities::ModelPick(context, instance, MeshListView(meshes));
    }
    void RenderModelInstance(SC4DrawContext* context, s3d::cIS3DModelInstance* instance, s3d::cS3DMeshAndMaterial* meshes,
                             const s3d::SC4DrawAttributes* attributes, bool flag) override {
        static std::atomic<int> drawn{0};   // both threads draw models: the city's and an advisor's head
        static const bool debug = std::getenv("SC4_DEBUG") != nullptr;   // read once: this runs per model and frame
        if (debug)
            if (const int count = ++drawn; count == 1 || count % 20000 == 0) std::fprintf(stderr, "s3d: model draw #%d\n", count);
        if (context) context->RenderModelInstance(instance, meshes, attributes, flag);
    }
    void TransformBoundingBox(const cS3DTransform& transform, cS3DBoundingBox& box) override {
        SC4ViewUtilities::TransformBoundingBox(transform, box);
    }
};

class PlaceableHost final : public sc4::IPlaceableHost {
public:
    bool AddModelToRenderer(sc4::cIS3DModelInstance* model) override {
        const bool ok = g_render && g_render->InsertModel(reinterpret_cast<s3d::cIS3DModelInstance*>(model));
        if (ok) ++g_inserted;
        return ok;
    }
    void RemoveModelFromRenderer(sc4::cIS3DModelInstance* model) override {
        if (g_render) g_render->RemoveModel(reinterpret_cast<s3d::cIS3DModelInstance*>(model));
    }
    void RemoveOverlay(std::uint32_t id) override { RemoveShadowOverlay(id); }
    void SetOverlayVisible(std::uint32_t id, bool visible) override { SetShadowOverlayEnabled(id, visible); }
};

sc4::cSTETerrain* Terrain() {
    if (!CurrentCity()) return nullptr;
    cIGZUnknown* object = CurrentCity()->GetComponent(sc4::CityComponent::Terrain);
    void* serializable = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &serializable)) return nullptr;
    auto* terrain = static_cast<sc4::cSTETerrain*>(static_cast<cIGZSerializable*>(serializable));
    static_cast<cIGZSerializable*>(serializable)->Release();
    return terrain;
}

// ---- the background model loader's host (sc4/ModelBackgroundLoader.h) ---------------------------------------------
class LoaderHost final : public sc4::IModelBackgroundLoaderHost {
public:
    // Windows 0x0048e900: SL::spVehicleManager vslot 0x34 (the player is driving) -> 3, else the render property 0x15
    // kBuildingLoaderSpeed (0..2, set by the Graphics Rules and the Graphic Options).
    int HardwareLevel() override {
        if (native::NativeCurrentInputControlIsPlayerDrive()) return 3;
        const int level = native::RenderInt(21);
        return level < 0 ? 0 : (level > 3 ? 3 : level);
    }
    sc4::cISCPropertyHolder* TunablesExemplar(int level) override {
        void* raw = nullptr;
        const cGZPersistResourceKey key{0x6534284a, 0x7a4a8458, 0x0b579c20u + static_cast<std::uint32_t>(level)};
        if (!SL::spRM || !SL::spRM->GetResource(key, 0xa52160f5, &raw, 0, nullptr) || !raw) return nullptr;
        return static_cast<sc4::cISCResExemplar*>(raw)->AsISCPropertyHolder();
    }
    bool PhysicalMemoryMegabytes(std::uint32_t& total, std::uint32_t& available) override {
        cRZVersion version;
        return version.GetSystemMemory(total, available);
    }
    std::uint32_t ViewWidth() override {
        std::uint32_t width = 0x400, height = 0x300;
        if (g_render) g_render->GetViewportSize(width, height);
        return width;
    }
    bool HasViewUtilities() override { return g_render && g_render->GetViewUtilities(); }
    int PictureReach() override { return g_render ? g_render->PictureReach() : 0; }
    sc4::PictureOutline Outline() override { return g_render ? g_render->Outline() : sc4::PictureOutline{}; }
    bool ShowsView() override { return g_render && g_render->ShowsCityView() && !(native::CityModelMaker() && native::CityModelMaker()->TurnWaits()); }
    void CitySize(int& x, int& z) override {
        sc4::cSTETerrain* terrain = Terrain();
        x = terrain ? static_cast<int>(terrain->CellCountX()) : 64;
        z = terrain ? static_cast<int>(terrain->CellCountZ()) : 64;
    }
    void SimulatorHiddenPause() override {
        if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject()) simulator->HiddenPause();
    }
    void SimulatorHiddenResume() override {
        if (sc4::cSC4Simulator* simulator = native::CitySimulatorObject()) simulator->HiddenResume();
    }
    // The model resources are read when the main thread makes the occupant's models.
    void PreloadOccupantModels(sc4::cISC4Occupant*, int, int) override {}
    void ReleasePreloadedModels() override {}
    std::uint64_t NowMicroseconds() override { return platform::ClockMicroseconds(); }
    // Built-in mod "simthread": on the simulation thread a slice comes in pieces of 5 ms; the main thread's calls stay whole.
    std::uint64_t PieceMicroseconds() override {
        return platform::CitySimThreadMode() == platform::SimThreadMode::Normal && !platform::OnMainThread() ? 5000 : 0;
    }
    bool InputWaiting() override { return platform::CityLockWanted(); }
    bool CutsSlices() override { return platform::CitySimThreadMode() == platform::SimThreadMode::Normal; }   // asked by both threads
};
LoaderHost& BackgroundLoaderHost() {
    static LoaderHost host;
    return host;
}

// cISC4LightingManager for network pieces (Windows cSC4NetworkOccupant::UpdateLighting 0x0061bb60): the lighting
// manager's GetTerrainLighting (slot 0x30) per corner and GetColor(position, normal) (slot 0x4c) per add-on triangle.
// Before the city's lighting manager exists: the terrain's shade under a corner (TerrainShade below) and a fixed sun.
std::uint8_t TerrainShade(int x, int z);
class NetworkLighting final : public sc4::INetworkOccupantLighting {
public:
    void TerrainLighting(const float p[3], std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        if (sc4::cSC4LightingManager* lighting = LightingManager()) {
            lighting->GetTerrainLighting(cS3DVector3{p[0], p[1], p[2]}, r, g, b);
            return;
        }
        r = g = b = TerrainShade(static_cast<int>(p[0] / 16.0f + 0.5f), static_cast<int>(p[2] / 16.0f + 0.5f));
    }
    void SurfaceLighting(const float* triangle, const float n[3], std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        if (sc4::cSC4LightingManager* lighting = LightingManager()) {
            lighting->GetColor(cS3DVector3{triangle[0], triangle[1], triangle[2]}, cS3DVector3{n[0], n[1], n[2]}, r, g, b);
            return;
        }
        float dot = n[0] * -0.45f + n[1] * 0.78f + n[2] * 0.43f;
        if (dot < 0.35f) dot = 0.35f;
        if (dot > 1.0f) dot = 1.0f;
        r = g = b = static_cast<std::uint8_t>(dot * 255.0f);
    }
    std::uint32_t Turns() override {
        const sc4::cSC4LightingManager* lighting = LightingManager();
        return lighting ? lighting->Turns() : 0;   // 0: the fixed sun above, no view's
    }
};

}  // namespace

// The lighting a network piece takes (cSC4NetworkOccupant::UpdateLighting with the lighting manager).
sc4::INetworkOccupantLighting& NativeNetworkLighting() {
    static NetworkLighting lighting;
    return lighting;
}

namespace {

// GetTexture's binding factory: the network textures live in the S3D texture group.
class NetworkModelHost final : public sc4::INetworkModelHost {
public:
    std::uint32_t NetworkTexture(std::uint32_t instance) override {
        TextureBinding* binding = TextureRecord(kModelTextureGroup, instance, TextureKind::Network);
        binding->hold.zoom = TextureZoom();
        if ((instance & 0xf) == 0) binding->hold.pinned = true;   // the smallest zoom's: its number is the pieces' sort value
        return binding->id;
    }
    std::uint32_t TurningLaneTexture(std::uint32_t instance, unsigned closes) override {
        if ((instance & 0xf) == 0) return 0;   // the farthest zoom: all lines would fall on the two pixels of the ordinary one
        TextureBinding* binding = TextureRecord(kTurningLaneGroup + closes, instance, TextureKind::Network);
        binding->hold.zoom = TextureZoom();
        return binding->id;
    }
    sc4::INetworkOccupantLighting* Lighting() override { return &NativeNetworkLighting(); }
    bool WaterShown() override {
        sc4::cSTETerrain* terrain = native::Terrain();
        return terrain && terrain->GetWaterSurfaceDisplayState();
    }
    float WaterLevel(float x, float z) override {
        sc4::cSTETerrain* terrain = native::Terrain();
        return terrain ? terrain->GetWaterLevel(x, z) : 0.0f;
    }
};

// The terrain's lit grey at a vertex: the same fixed sun NativeTerrainHost::ApplyTerrainLightingRow lights the terrain with.
std::uint8_t TerrainShade(int x, int z) {
    sc4::cSTETerrain* terrain = native::Terrain();
    if (!terrain) return 0xff;
    const int countX = static_cast<int>(terrain->CellCountX()) + 1, countZ = static_cast<int>(terrain->CellCountZ()) + 1;
    if (x < 0 || z < 0 || x >= countX || z >= countZ) return 0xff;
    const float* n = terrain->Vertices()[static_cast<std::size_t>(z) * countX + x].normal;
    const float dot = n[0] * -0.45f + n[1] * 0.78f + n[2] * 0.43f;
    float lit = 0.80f + 0.45f * (dot > 0.0f ? dot : 0.0f);
    if (lit > 1.0f) lit = 1.0f;
    return static_cast<std::uint8_t>(lit * 255.0f);
}

class CellTextureHost final : public sc4::ICellTextureModelHost {
public:
    // SetupVertices i386 0x00083458: unless the lot developer forces empty base textures, a cell of a locked lot (spLotManager
    // GetLot(x, z, false), flag 1) lies flat at the lot's altitude.
    bool LockedLotAltitude(int x, int z, float& altitude) override {
        if (native::NativeForceEmptyLotBaseTextures()) return false;
        sc4::cSC4Lot* lot = native::NativeLotAtCell(x, z, false);
        if (!lot || (lot->GetFlags() & sc4::kLotFlagLocked) == 0) return false;
        altitude = lot->GetAltitude();
        return true;
    }
    void CellCornerAltitudes(int x, int z, float out[4]) override {
        sc4::cSTETerrain* terrain = native::Terrain();
        if (!terrain) { out[0] = out[1] = out[2] = out[3] = 0; return; }
        out[0] = terrain->GetAltitudeAtVertex(x, z);
        out[1] = terrain->GetAltitudeAtVertex(x + 1, z);
        out[2] = terrain->GetAltitudeAtVertex(x, z + 1);
        out[3] = terrain->GetAltitudeAtVertex(x + 1, z + 1);
    }
    void DrawTerrainQuad(SC4DrawContext& context, int x, int z, const float uvs[8], float alpha, bool force) override {
        if (x >= 0 && z >= 0) native::DrawTerrainViewTexturedQuad(context, static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), uvs, alpha, force);
    }
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t instance) override { return LotTextureBinding(instance); }
    bool DrawnTexture(std::uint32_t instance, sc4::CellTextureBinding& out) override {
        scene::TextureKey none;
        const scene::Texture* texture = native::SceneTexture({kLotTextureGroup, instance}, none, {});
        out.late = !texture;
        if (!texture || texture->ids.empty()) return false;
        out = {texture->ids.data(), static_cast<std::uint32_t>(texture->ids.size()), texture->hasAlpha};
        return true;
    }
    bool LightColor(const cS3DVector3& position, const cS3DVector3& normal, std::uint8_t rgb[3]) override {
        sc4::cSC4LightingManager* lighting = LightingManager();
        if (!lighting) return false;
        lighting->GetColor(position, normal, rgb[0], rgb[1], rgb[2]);
        return true;
    }
};

class LotBaseTextureHost final : public sc4::ILotBaseTextureHost {
public:
    struct Binding final : sc4::ILotBaseTextureBinding {
        std::uint32_t frames = 1;
        std::uint32_t FrameCount() const override { return frames; }
        void Release() override { delete this; }
    };
    // CalculateBoundingBox i386 0x00083856: spLotManager vslot 0x14 GetLot(x, z, false).
    sc4::cSC4Lot* LotAtCell(int x, int z) override { return native::NativeLotAtCell(x, z, false); }
    float TerrainAltitudeAtVertex(int x, int z) override { sc4::cSTETerrain* t = native::Terrain(); return t ? t->GetAltitudeAtVertex(x, z) : 0.0f; }
    sc4::ILotBaseTextureBinding* CreateTextureBinding(std::uint32_t instance) override {
        const sc4::CellTextureBinding* binding = LotTextureBinding(instance);
        if (!binding) return nullptr;
        auto* out = new Binding();
        out->frames = binding->frameCount;
        return out;
    }
    int ViewZoom() override { const SC4ViewUtilities* v = g_render ? g_render->GetViewUtilities() : nullptr; return v ? v->Zoom() : 0; }
    void RendererRemoveModel(sc4::cIS3DModelInstance* model) override { if (g_render) g_render->RemoveModel(reinterpret_cast<s3d::cIS3DModelInstance*>(model)); }
    void RendererMoveModel(sc4::cIS3DModelInstance* model) override { if (g_render) g_render->MoveModel(reinterpret_cast<s3d::cIS3DModelInstance*>(model)); }
    void RendererChangeModel(sc4::cIS3DModelInstance* model, int reason) override { if (g_render) g_render->ChangeModel(reinterpret_cast<s3d::cIS3DModelInstance*>(model), reason); }
    // View3D i386 vslot 0x48: the view's filter (without it a lot whose base textures changed unloaded them and never reloaded).
    sc4::ILotBaseTextureViewSet* AcquireViewSet() override { return native::ViewFilterSet<sc4::ILotBaseTextureViewSet>::Acquire(); }
    // UpdateVertexAltitudes of a managed lot texture whose box changed: SL::spOccupantManager [24] MoveOccupant(occupant, false)
    void MoveOccupant(sc4::cISC4Occupant* occupant) override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!occupant || !object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->MoveOccupant(occupant, false);
        manager->Release();
    }
    sc4::ILotCellTextureModel* CreateCellTextureModel(const sc4::LotBaseTextureSpecification& spec) override {
        auto* model = new sc4::cSC4CellTextureModel();
        model->AddRef();
        model->Init(spec);
        return model;
    }
};
// One for the process: in place before the city's components Init (the lot developer's Init refits every lot's base texture), and
// again when the model maker attaches.
LotBaseTextureHost g_lotBaseTextureHost;

std::vector<std::uint8_t> g_savedCellFlags;   // SC4_TERRAINHIDEDEBUG: every cell's flags before the first change
int g_savedCellsX = 0;

bool TerrainHidingTrace() {   // SC4_TERRAINHIDEDEBUG=1: the cells whose hidden-triangle flags change, counted by old -> new
    static const bool on = std::getenv("SC4_TERRAINHIDEDEBUG") != nullptr;
    return on;
}

// The render properties the model maker reads (app/NativeRenderProperties.h).
using native::RenderFloat;
using native::RenderInt;
constexpr std::uint32_t kModelLODOffset = native::kRenderModelLODOffset, kShadowQuality = native::kRenderShadowQuality;
constexpr std::uint32_t kShadowModelThreshold = native::kRenderShadowModelThreshold, kRenderModelThreshold = native::kRenderModelThreshold;

class ModelMakerHost final : public sc4::IModelMakerHost {
public:
    void EnsureBuildingFoundation(sc4::cISC4Occupant* occupant, sc4::cISC4BuildingOccupant* building, float x, float z) override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::LotDeveloper) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        auto* developer = serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4LotDeveloper
                              ? dynamic_cast<sc4::cSC4LotDeveloper*>(serializable) : nullptr;
        serializable->Release();
        if (!developer) return;
        if (!developer->GetFoundationByPosition(2, x, z) && !developer->GetFoundationByPosition(1, x, z) &&
            developer->IsLotObjectFoundationRequired(occupant))
            developer->AddBuildingFoundation(building, static_cast<sc4::cSC4LotConfiguration*>(nullptr));
    }
    cIGZUnknown* Renderer() override { return static_cast<cIGZUnknown*>(static_cast<cISC43DRender*>(g_render)); }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    cIGZMessageServer2* AnimationTickManager() override { return native::AnimationTickServerView(); }
    sc4::cISC4OccupantManager* OccupantManager() override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw)) return nullptr;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->Release();   // the model maker takes its own reference
        return manager;
    }
    sc4::cISC4LotManager* LotManager() override {   // SL::spLotManager: the zone developer's lot-manager view (iid 0x681905bd)
        cIGZUnknown* developer = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::ZoneDeveloper) : nullptr;
        void* raw = nullptr;
        if (!developer || !developer->QueryInterface(0x681905bd, &raw) || !raw) return nullptr;
        auto* lots = static_cast<sc4::cISC4LotManager*>(raw);
        lots->Release();   // the city keeps it; the model maker takes its own reference
        return lots;
    }
    cIGZUnknown* LotDeveloper() override { return CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::LotDeveloper) : nullptr; }
    cIGZUnknown* Terrain() override { return CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::Terrain) : nullptr; }
    // CreateOccupantShadow i386 0x0024696c: the render property kShadowQuality (int 12; the Graphic Options shadow setting, through
    // Graphics Rules.sgr). Dev override SC4_SHADOWQ.
    int ShadowRenderQuality() override { const char* q = std::getenv("SC4_SHADOWQ"); return q ? std::atoi(q) : RenderInt(kShadowQuality); }
    // CreateOccupantShadow i386 0x0024696c: a model casts its shadow when its height times the view's viewport units per world
    // unit (view utilities +0x154) reaches the render property kShadowModelThreshold (float 7).
    float ShadowMinimumHeight() override { return RenderFloat(kShadowModelThreshold); }
    float ShadowViewScale() override { return ViewportUnitsPerWorldUnit(); }
    sc4::IShadowOverlay* ShadowOverlay(int) override { return native::TheShadowOverlay(); }
    sc4::cISC4OccupantFilter* CurrentViewFilter() override {
        // The view's current filter (cSC4View3DWin +0x58, set by the data views: the pipe view's keeps the pipes), or
        // the normal view's cSC4DefaultOccupantFilter: everything but the underground pieces and the few props marked
        // for other views. One reference.
        if (sc4::cSC4View3DWin* view = CityView3DWin()) {
            sc4::cSC4ViewFilterInformation info;
            view->GetCurrentViewFilterInfo(info);
            if (info.filter) return static_cast<sc4::cISC4OccupantFilter*>(info.filter);
        }
        auto* filter = new sc4::cSC4DefaultOccupantFilter();
        filter->AddRef();
        return filter;
    }
    void RefreshViewFilter() override {}
    bool RendererHasModelInstance(s3d::cIS3DModelInstance* instance) override { return g_render && g_render->IsModelInserted(instance); }
    void RendererUpdateModelInstance(s3d::cIS3DModelInstance* instance) override { if (g_render) g_render->MoveModel(instance); }
    void RendererChangeModelInstance(s3d::cIS3DModelInstance* instance, int code) override { if (g_render) g_render->ChangeModel(instance, code); }
    cIGZUnknown* ViewUtilities() override { return nullptr; }
    int ViewZoom() override { const SC4ViewUtilities* v = Utilities(); return v ? v->Zoom() : 0; }
    void BusyCursor(bool begin) override {
        if (!platform::OnMainThread()) return;   // the pictures go on meanwhile
        WinMgr* manager = ActiveWinMgr();
        cIGZCursorManager* cursors = manager ? manager->GetCursorManager() : nullptr;
        if (!cursors) return;
        if (begin) cursors->PushAutoCursor(0xf);
        else cursors->PopAutoCursor();
    }
    int ViewRotation() override { const SC4ViewUtilities* v = Utilities(); return v ? v->Rotation() : 0; }
    float ViewRotationAngle() override { const SC4ViewUtilities* v = Utilities(); return v ? v->RotationAngle() : 0.0f; }
    float ViewportUnitsPerWorldUnit() override {
        const SC4ViewUtilities* v = Utilities();
        const float world = v ? v->ViewportUnitsToWorldUnits(1.0f) : 0.0f;
        return world > 0.0f ? 1.0f / world : 1.0f;
    }
    // The whole city is the load rectangle: every model is built up front.
    // Windows 0x0048f660 reads SL::spViewUtilities: the terrain under the view's centre (i386 +0x3dc / +0x3e4; the 2 * float
    // 0x00b216f8 it adds is never written, so 0) and the visible terrain rectangle (+0x3ec..+0x3f8), both kept by the
    // renderer's UpdateVisibleTerrainMetrics. The loader spirals out from that focus, so what the player looks at loads first.
    bool KeepSimulatorRunningWhileViewMoves() override { return native::BuiltinModOn("viewmovesim"); }
    bool ViewGroundRectangle(float& focusX, float& focusZ, float rect[4]) override {
        const SC4ViewUtilities* view = g_render ? g_render->GetViewUtilities() : nullptr;
        if (!view) return false;
        const float* center = view->ViewportTerrainCenter();
        focusX = center[0];
        focusZ = center[2];
        const float* visible = view->VisibleTerrainRect();
        for (int i = 0; i < 4; ++i) rect[i] = visible[i];
        return true;
    }
    // AddModel i386 0x00248ce4: a model whose largest extent covers fewer viewport units than kRenderModelThreshold (float 9)
    // is not made.
    float ModelSizeThreshold() override { return RenderFloat(kRenderModelThreshold); }
    float TextureTintAlpha() override { return 0.5f; }
    std::uint64_t SwappedTexture(std::uint64_t binding, std::uint32_t delta) override {
        auto* base = reinterpret_cast<TextureBinding*>(binding);
        if (!base || !base->instance) return 0;
        if (!base->lit) {   // the material that shows it has the base too: it is held with it (delta is always the same)
            base->lit = TextureRecord(base->group, base->instance + delta, TextureKind::Model);
            ++base->lit->hold.uses;
        }
        return base->lit->id ? reinterpret_cast<std::uint64_t>(base->lit) : 0;
    }
    std::uint64_t DynamicTexture(std::uint32_t instance, std::uint32_t argb) override {
        const TextureBinding* tinted = TintedTextureRecord(instance, argb);
        return tinted && tinted->id ? reinterpret_cast<std::uint64_t>(tinted) : 0;
    }
    float DynamicTextureScale() override {   // kSplatTextureScale (render float property 1)
        auto* properties = dynamic_cast<sc4::cSC4RenderProperties*>(SL::spRenderProperties);
        return properties ? properties->FloatValue(1) : 50.0f;
    }
    // Init i386 0x00248750 and DoMessage 0x0024ce30: nModelLODOffset = the render property kModelLODOffset (int 22), 0..2.
    int RenderDetailLevel() override { return RenderInt(kModelLODOffset); }
    // DoLightingChanged i386 0x00248b50: SL::spLightingManager vslot 0x28 GetGlobalLight (the sun's colour through the day).
    void LightingColour(float out[4]) override {
        cS3DVector3 light{1.0f, 1.0f, 1.0f};
        if (sc4::cSC4LightingManager* lighting = LightingManager()) lighting->GetGlobalLight(&light);
        out[0] = light.x; out[1] = light.y; out[2] = light.z; out[3] = 1.0f;
    }
    int TerrainSizeX() override { sc4::cSTETerrain* t = native::Terrain(); return t ? static_cast<int>(t->CellCountX()) : 64; }
    int TerrainSizeZ() override { sc4::cSTETerrain* t = native::Terrain(); return t ? static_cast<int>(t->CellCountZ()) : 64; }
    // The terrain's cell flags (which triangles of a cell are hidden under roads, lot textures and foundations): the saved
    // city carries them, and the model maker works them out again where an occupant comes or goes.
    // A/B switch SC4_NOTERRAINHIDING=1: the flags stay as the city file has them (the behavior before the hiding was ported).
    static bool HidingOff() { static const bool off = std::getenv("SC4_NOTERRAINHIDING") != nullptr; return off; }
    std::uint32_t TerrainCellFlags(int x, int z) override {
        sc4::cSTETerrain* t = native::Terrain();
        if (HidingOff()) return 0;
        return t && x >= 0 && z >= 0 ? t->GetTerrainCellFlags(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)) : 0;
    }
    void TerrainCellFlagsIn(const sc4::SC4RectT<int>& cells, std::uint32_t* out) override {   // the terrain asked for once
        sc4::cSTETerrain* t = HidingOff() ? nullptr : native::Terrain();
        for (int x = cells.x0; x <= cells.x1; ++x)
            for (int z = cells.z0; z <= cells.z1; ++z)
                *out++ = t && x >= 0 && z >= 0 ? t->GetTerrainCellFlags(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z)) : 0;
    }
    void TerrainSetCellFlags(int x, int z, std::uint32_t flags) override {
        sc4::cSTETerrain* t = native::Terrain();
        if (!t || x < 0 || z < 0 || HidingOff()) return;
        if (TerrainHidingTrace()) {
            if (g_savedCellFlags.empty()) {   // the flags the city file came with: the original's own answer for every cell
                g_savedCellsX = static_cast<int>(t->CellCountX());
                const int cellsZ = static_cast<int>(t->CellCountZ());
                g_savedCellFlags.resize(static_cast<std::size_t>(g_savedCellsX) * static_cast<std::size_t>(cellsZ));
                for (int cz = 0; cz < cellsZ; ++cz)
                    for (int cx = 0; cx < g_savedCellsX; ++cx)
                        g_savedCellFlags[static_cast<std::size_t>(cz) * g_savedCellsX + cx] = static_cast<std::uint8_t>(t->GetTerrainCellFlags(cx, cz));
            }
            const std::uint32_t old = t->GetTerrainCellFlags(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
            int& count = hidingChanges_[{old, flags}];
            if (++count <= 3) std::fprintf(stderr, "terrain hiding: cell %d,%d flags %x -> %x\n", x, z, old, flags);
            else if ((count & (count - 1)) == 0) std::fprintf(stderr, "terrain hiding: %d cells went %x -> %x so far\n", count, old, flags);
        }
        t->SetTerrainCellFlags(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), flags);
    }
    void TerrainRedisplay(const sc4::SC4RectT<int>& cells) override {
        if (sc4::cSTETerrain* t = native::Terrain()) t->RedisplayTerrain(false, false, sc4::TerrainRect{cells.x0, cells.z0, cells.x1, cells.z1}, 0);
    }
    bool NetworkPieceFlags(sc4::cISC4Occupant* occupant, std::uint32_t mask, std::uint32_t& flags) override { return TerrainHidingNetworkFlags(occupant, mask, flags); }
    bool UndergroundHiddenTriangles(sc4::cISC4Occupant* occupant, bool& even, bool& odd) override { return TerrainHidingUndergroundTriangles(occupant, even, odd); }
    int FoundationUsage(sc4::cISC4Occupant* occupant) override { return TerrainHidingFoundationUsage(occupant); }
    bool AddRetainingWallModels(sc4::cISC4Occupant* occupant, bool create, bool addToRenderer) override {
        return NativeAddRetainingWallModels(occupant, create, addToRenderer);   // app/NativeLotWalls.cpp
    }
    bool LotFlagsAt(int x, int z, std::uint32_t& flags) override { return TerrainHidingLotFlagsAt(x, z, flags); }
    bool BaseTextureCellCovered(sc4::cISC4Occupant* occupant, int x, int z, bool& covered) override {
        covered = false;
        if (typeid(*occupant) != typeid(sc4::cSC4LotBaseTextureOccupant)) return false;   // a final class; asked of every cell of every lot
        return static_cast<sc4::cSC4LotBaseTextureOccupant*>(occupant)->IsCellCovered(x, z, &covered);
    }
    bool TerrainPointHidden(float x, float z) override { sc4::cSTETerrain* t = native::Terrain(); return t && t->IsPointHidden(x, z); }
    void TerrainNormalAt(float x, float z, float out[3]) override {
        sc4::TerrainVector3 normal{0.0f, 1.0f, 0.0f};
        if (sc4::cSTETerrain* t = native::Terrain()) t->GetFaceNormal(x, z, normal);
        out[0] = normal.x; out[1] = normal.y; out[2] = normal.z;
    }
    bool NetworkNormalAt(const float* position, float out[3]) override {
        sc4::cSC4TrafficNetworkMap* map = CurrentCity() ? dynamic_cast<sc4::cSC4TrafficNetworkMap*>(CurrentCity()->GetComponent(sc4::CityComponent::TrafficNetwork)) : nullptr;
        sc4::ITrafficNetworkMapOccupant* found = map ? map->FindNetworkOccupant(position, 0x1f4fu, true) : nullptr;
        auto* piece = found ? dynamic_cast<sc4::cSC4NetworkOccupant*>(found->AsOccupant()) : nullptr;
        if (!piece) return false;
        piece->GetNormal(position[0], position[2], out);   // vslot 0xe4: a pre-built piece answers from its model
        return true;
    }
    void PositionToCityCell(float x, float z, int& cx, int& cz) override { cx = static_cast<int>(x / 16.0f); cz = static_cast<int>(z / 16.0f); }
    // The simulator ini has no "backgroundLoad" line in retail, so the loader is on. SC4_BACKGROUNDLOAD=off answers "off"
    // for it (the model maker then loads a new zoom / rotation's models for the whole city at once, as the port did before
    // it had the loader).
    bool ReadConfigOption(const char* key, std::string& value) override {
        if (std::string(key) != "backgroundLoad") return false;
        const char* setting = std::getenv("SC4_BACKGROUNDLOAD");
        if (!setting || std::string(setting) != "off") return false;
        value = "off";
        return true;
    }
    sc4::IModelBackgroundLoader* CreateBackgroundLoader() override {
        sc4::SetModelBackgroundLoaderHost(&BackgroundLoaderHost());
        return new sc4::cSC4ModelBackgroundLoader();
    }
    sc4::IModelAnimationCoordinator* CreateAnimationCoordinator() override { return NativeCreateAnimationCoordinator(); }
    s3d::cIS3DModelInstanceAnimated* CreateAnimatedModel(const cGZPersistResourceKey& key) override { return NativeCreateAnimatedModel(key); }
    // new cSC4ZoomRotationModelChangeOccupantFilter (the caller takes the reference) and its SetZoomAndRotation.
    sc4::cISC4OccupantFilter* CreateZoomRotationModelChangeOccupantFilter() override { return new sc4::cSC4ZoomRotationModelChangeOccupantFilter(); }
    void SetZoomRotationFilter(sc4::cISC4OccupantFilter* filter, int zoom, int rotation) override {
        static_cast<sc4::cSC4ZoomRotationModelChangeOccupantFilter*>(filter)->SetZoomAndRotation(zoom, rotation);
    }
    std::uint32_t GetModelInstanceID(sc4::cISC4Occupant* occupant, int zoom, int rotation, int state, bool lit, std::uint32_t* outA, std::uint32_t* outB) override {
        std::vector<std::uint32_t> ids;
        sc4::cSC4ModelMakerUtility::GetAllModelInstanceIDs(ids, nullptr, occupant->AsPropertyHolder(), false, zoom, rotation, state, lit, 0, outA, outB);
        return ids.empty() ? 0 : ids[0];
    }
    // cSC4NetworkManager::MapShadowTexture (SL::NetworkManager() vslot 0x70): the city network manager's shadow remap tables.
    std::uint32_t MapShadowTexture(std::uint32_t instance, std::uint8_t& rotation, std::uint32_t flags, std::uint32_t raised) override {
        return CityMapShadowTexture(instance, rotation, flags, raised);
    }
    // the terrain view's land (0) or water (1) overlay manager
    std::uint32_t AddShadowDecal(int overlay, const cGZPersistResourceKey& key, float x, float z, float height, float rotation, bool flip) override {
        sc4::cSTEOverlayManager* manager = DecalOverlayManager(overlay);
        return manager ? manager->AddShadowDecal(key, cS3DVector2{x, z}, height, rotation, flip) : 0xffffffffu;
    }

private:
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> hidingChanges_;   // the trace's counts by (old, new) flags
    static const SC4ViewUtilities* Utilities() { return g_render ? g_render->GetViewUtilities() : nullptr; }
};

}  // namespace

// An FSH texture {0x7ab50e44, group, instance} as a driver texture (frame 0, cached for the process); 0 when it is missing.
std::uint32_t NativeFshTexture(std::uint32_t group, std::uint32_t instance) {
    return PinnedTextureRecord(group, instance)->id;
}

// Every frame of an FSH {0x7ab50e44, group, instance} as a driver texture, in frame order (what a texture binding holds;
// cached for the process); null when the resource is missing or no frame decodes. A sprite sheet's pages are these.
const std::vector<std::uint32_t>* NativeFshFrameTextures(std::uint32_t group, std::uint32_t instance) {
    static std::map<std::pair<std::uint32_t, std::uint32_t>, std::unique_ptr<std::vector<std::uint32_t>>> cache;
    auto& slot = cache[{group, instance}];
    if (!slot) {
        slot = std::make_unique<std::vector<std::uint32_t>>();
        std::vector<std::uint8_t> bytes;
        s3d::FshFile file;
        if (g_driver && LoadResourceBytes(kFshType, group, instance, bytes) && file.Open(bytes.data(), bytes.size())) {
            for (std::uint32_t i = 0; i < file.FrameCount(); ++i) {
                std::vector<s3d::FshLevel> levels;
                if (!ReadFshLevels(file, i, levels)) { slot->clear(); break; }   // a page index must stay its frame index
                const std::uint32_t id = CreateFshTexture(*g_driver, levels);
                CountTexture(TextureKind::Other, levels);
                OCB_LIVE_INC("gltex_cached");   // a keyed cache's texture: the leak kits judge gltex less these
                slot->push_back(id);
            }
        }
    }
    return slot->empty() ? nullptr : slot.get();
}

// Kit command `terrainflags` (with SC4_TERRAINHIDEDEBUG=1): the cells whose hidden-triangle flags differ from the ones the
// city file came with, counted by (saved, now), and the first few of each kind.
void NativeTerrainHidingReport() {
    sc4::cSTETerrain* t = native::Terrain();
    if (!t || g_savedCellFlags.empty()) { std::printf("terrainflags: nothing recorded\n"); return; }
    std::map<std::pair<int, int>, int> kinds;
    int same = 0;
    const int cellsZ = static_cast<int>(g_savedCellFlags.size()) / g_savedCellsX;
    for (int cz = 0; cz < cellsZ; ++cz) {
        for (int cx = 0; cx < g_savedCellsX; ++cx) {
            const int saved = g_savedCellFlags[static_cast<std::size_t>(cz) * g_savedCellsX + cx];
            const int now = t->GetTerrainCellFlags(cx, cz);
            if (saved == now) { ++same; continue; }
            if (++kinds[{saved, now}] <= 3) {
                std::printf("terrainflags: cell %d,%d saved %x now %x\n", cx, cz, saved, now);
                TerrainHidingDescribeCell(cx, cz);
            }
        }
    }
    TerrainHidingDescribeDefaultFilter();
    std::printf("terrainflags: %d cells as saved", same);
    for (const auto& [kind, count] : kinds) std::printf(", %d went %x -> %x", count, kind.first, kind.second);
    std::printf("\n");
}

void InstallModelResources(gd::cIGZGDriver* driver) {
    g_driver = driver;
    static bool registered = false;
    if (registered || !SL::spRM) return;
    registered = true;
    static ResModelFactory factory;
    factory.AddRef();
    SL::spRM->RegisterObjectFactory(kGZCLSID_cS3DResModelFactory, s3d::kResourceTypeModel, &factory);
}

namespace {
sc4::cSC4ModelMaker* g_maker = nullptr;
}  // namespace

sc4::cSC4ModelMaker* CityModelMaker() { return g_maker; }

// The background model loader for the kits: its state in one line, and whether the view's models are in (no loader, no
// load, or the load has reached the edge of the view).
static sc4::cSC4ModelBackgroundLoader* CityModelLoader() {
    return g_maker ? dynamic_cast<sc4::cSC4ModelBackgroundLoader*>(g_maker->BackgroundLoader()) : nullptr;
}
bool NativeModelLoaderViewCovered() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return !loader || loader->ViewCovered();
}
bool NativeModelLoaderPictureCovered() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return !loader || loader->PictureCovered();
}
void NativeModelLoaderCoverView() {
    // SC4_SAVECOVER=off, a kit's control: no cover, and the loader is held until the kit's next "modelloader" command, so the
    // save's own frame shows the view before its models however fast the load threads run on a busy machine
    static const bool off = [] { const char* v = std::getenv("SC4_SAVECOVER"); return v && std::string(v) == "off"; }();
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    if (!loader) return;
    if (off) loader->SuspendLoading();
    else loader->CoverViewNow();
}
void NativeModelLoaderResume() {
    if (sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader()) loader->ResumeLoading();
}
bool NativeModelLoaderPiecesWaiting() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return loader && loader->PiecesWaiting();
}
double NativeModelLoaderMsUntilPass() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return loader ? loader->MsUntilPass() : -1.0;
}
void NativeModelLoaderPiece() {
    if (sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader()) loader->ProcessBackgroundThreadToMainThreadCommunications();
}
void NativeModelLoaderFinishCell() {
    if (sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader()) loader->FinishCell();
}
void NativeModelLoaderFinishView() {
    if (sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader(); loader && loader->HalfMade()) loader->ProcessBackgroundThreadToMainThreadCommunications();
}
bool NativeModelLoaderHoldsPicture() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return loader && loader->HoldsPicture();
}
std::pair<double, std::uint32_t> NativeModelLoaderTakePieceStats() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    if (!loader) return {};
    const auto stats = loader->TakePieceStats();
    return {stats.longestMicros / 1000.0, stats.cells};
}
bool NativeModelLoaderIdle() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    return (!loader || loader->Idle()) && !(g_maker && g_maker->FilterWalkWaiting());
}
void FinishModelWalks() {
    if (g_maker && g_maker->FinishFilterWalk() && CityRenderer()) CityRenderer()->ForceFullRedraw();   // as when the walk was one
}
void NativeModelLoaderReport() {
    sc4::cSC4ModelBackgroundLoader* loader = CityModelLoader();
    if (!loader) {
        std::printf("modelloader: none (the model maker loads a whole zoom or rotation at once)\n");
        return;
    }
    std::printf("modelloader: level %d, tasks %zu, waiting cells %zu, progress %.2f, simulator paused %d, idle %d; max waiting %u, pause until %.2f, radius",
                loader->HardwareLevel(), loader->Tasks().size(), loader->PendingCellCount(), static_cast<double>(loader->Progress()),
                loader->SimulatorPaused() ? 1 : 0, loader->Idle() ? 1 : 0, loader->MaxPendingCells(), static_cast<double>(loader->PauseUntilProgress()));
    for (std::uint32_t radius : loader->RadiusPerZoom()) std::printf(" %u", radius);
    std::printf("\n");
}

void InstallLotBaseTextureHost() { sc4::SetLotBaseTextureHost(&g_lotBaseTextureHost); }

namespace {
void DetachGroundScene() {   // before the managers it copies from
    ReportGroundScene();
    if (g_groundScene) sc4::cSTETerrainView3D::SetFeed(nullptr);
    if (g_groundScene && g_render) g_render->SetSceneLight(nullptr);
    delete std::exchange(g_groundScene, nullptr);
}
}  // namespace

void DetachModelMaker() {   // after DetachEffects stopped the decal effects
    DetachGroundScene();
    DetachDecalOverlays();
    DetachShadowOverlay();
}

void ForgetModelMakerRender(const sc4::cSC43DRender* render) {
    if (g_render != render) return;
    s3d::lookListener = nullptr;
    g_render = nullptr;
}

void InstallModelMakerHosts(sc4::cSC43DRender& render) {
    g_render = &render;
    s3d::lookListener = nullptr;   // a tutorial city after another: the thread is hidden, the listener would be the last city's
    static MoverModels moverModels;
    if (platform::SimThreadActive()) {
        MoverModels::followed = &FollowedAutomaton;
        CalloutView::viewPlace = [] { return g_render ? g_render->ViewPlace() : CalloutView::Place{}; };
        render.EnableMovers(moverModels);
    }
    if (BuiltinModOn("modernbase")) render.EnableBase(moverModels);
    if (render.Statics()) s3d::lookListener = [](s3d::cIS3DModelInstance* model) { if (g_render) g_render->SceneModelChanged(model); };
    static ModelInstanceHost instanceHost;
    static PlaceableHost placeableHost;
    static ModelMakerHost makerHost;
    static sc4::cSC4ModelMakerUtility utility;
    static CellTextureHost cellTextureHost;
    static NetworkModelHost networkModelHost;
    sc4::SetNetworkModelHost(&networkModelHost);
    sc4::SetNetworkModelFactory([](sc4::cISC4Occupant* occupant, int zoom, int rotation, s3d::cIS3DModelInstance** out, int capacity) -> int {
        if (capacity <= 0) return 0;
        // A power pole is its own model instance (cSC4PowerPoleOccupant::GetModelInstances): it draws its model, its
        // foundation and its wires.
        if (auto* pole = dynamic_cast<sc4::cSC4PowerPoleOccupant*>(occupant)) {
            s3d::cIS3DModelInstance* instances[1] = {nullptr};
            int count = 0;
            pole->GetModelInstances(instances, count);
            out[0] = count > 0 ? instances[0] : nullptr;
            return out[0] ? 1 : 0;
        }
        if (auto* underground = dynamic_cast<sc4::cSC4UndergroundOccupant*>(occupant)) {   // pipes and subway pieces
            auto* model = new sc4::cSC4UndergroundPieceModel(*underground);
            model->AddRef();
            out[0] = model;
            return 1;
        }
        // A pre-built model piece (tunnel portals, bridges): its own tile model (the host's GetOccupantModelInstances), its
        // pre-built model and its support model (cSC4NetworkOccupantWithPreBuiltModel::GetModelInstances, vslot 0x108).
        const int prebuilt = NativePreBuiltModelInstances(occupant, zoom, rotation, out, capacity);
        if (prebuilt >= 0) return prebuilt;
        auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        if (!network) return 0;
        auto* model = new sc4::cSC4NetworkOccupantModel(*network);
        model->AddRef();
        out[0] = model;
        return 1;
    });
    // The pipe and subway connections are their own model instance (cSC4UndergroundConnectionOccupant::GetModelInstances).
    sc4::SetUndergroundConnectionModelFactory([](sc4::cISC4Occupant* occupant, int zoom, int rotation, s3d::cIS3DModelInstance** out, int capacity) -> int {
        auto* connection = dynamic_cast<sc4::cSC4UndergroundConnectionOccupant*>(occupant);
        if (!connection) return 0;
        int count = 0;
        connection->GetModelInstances(zoom, rotation, out, capacity, count);
        return count;
    });
    sc4::SetNetworkViewDependence([](sc4::cISC4Occupant* occupant) {
        auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        return network && network->HasViewDependentModel();
    });
    sc4::SetCellTextureModelHost(&cellTextureHost);
    sc4::SetLotBaseTextureHost(&g_lotBaseTextureHost);
    s3d::SetModelInstanceHost(&instanceHost);
    sc4::SetPlaceableHost(&placeableHost);
    sc4::SetPlaceableObjectFactory([] {
        auto* object = new sc4::cSC43DPlaceableObject();
        object->AddRef();
        return static_cast<sc4::cISC43DPlaceableObject*>(object);
    });
    sc4::SetModelMakerUtility(&utility);
    sc4::SetModelMakerHost(&makerHost);
}

cIGZUnknown* CreateModelMaker() {
    auto* maker = new sc4::cSC4ModelMaker();
    maker->AddRef();
    g_maker = maker;
    return static_cast<cIGZMessageTarget2*>(maker);
}

void InitModelMaker(cIGZUnknown* modelMaker) {
    if (modelMaker && modelMaker == static_cast<cIGZMessageTarget2*>(g_maker)) g_maker->Init();
}

void ShutdownModelMaker(cIGZUnknown* modelMaker) {
    if (!modelMaker || modelMaker != static_cast<cIGZMessageTarget2*>(g_maker)) return;
    g_maker->Shutdown();
    g_maker = nullptr;   // the view releases it
}

void AttachModelMakerOverlays(sc4::cSC43DRender& render, sc4::cSC4City& city) {
    if (sc4::cSTETerrain* terrain = Terrain()) {
        DetachGroundScene();
        AttachShadowOverlay(render, *terrain);
        AttachDecalOverlays(render, &city, *terrain);
        if (platform::SimThreadActive()) {
            g_groundScene = new sc4::cGroundScene(*terrain, {ShadowOverlayManager(), DecalOverlayManager(0), DecalOverlayManager(1), DecalOverlayManager(2), DecalOverlayManager(3)});
            sc4::cSTETerrainView3D::SetFeed(&g_groundScene->feed);
        }
    }
}

static void ExtractGround(sc4::cSC43DRender& render, const scene::ViewRows& rows) {   // the first part of a picture
    platform::PictureBegins();
    g_groundScene->Extract(NextShadowView(rows), NextDecalView(rows), LightingManager(), TerrainViewCityState(render));
}
void ExtractGroundScene(sc4::cSC43DRender& render) {
    if (Terrain() != &g_groundScene->Terrain()) return g_groundScene->Outdated();   // the city goes, its view still stands
    ExtractGround(render, NextTerrainViewRows(render, render.GetDrawContext()));
}
void PublishStepPicture() {
    sc4::cSC43DRender* render = CityRenderer();
    if (!platform::CityStepsNow() || !render || !g_groundScene || Terrain() != &g_groundScene->Terrain()) return;
    platform::PerfParts<sc4::PublishPart> parts;   // SC4_PERFLOG
    if (!render->StepContext()) return;
    ExtractGround(*render, {});   // the rows are the drawing's: FollowDrawnView
    parts.Lap(sc4::PublishPart::Ground);
    render->PublishPicture();
    if (!platform::PerfLogOn()) return;
    const double total = platform::PerfNowMs() - parts.began, *const ms = parts.ms;
    platform::PerfNote("publish parts: lists %.1f, pages %.1f, draws %.1f, ground %.1f, cars %.1f, free %.1f, queue %.1f, anew %.1f, rest %.1f ms, "
                       "quadrants %zu, things %zu, moving: looked at %zu, copied %zu",
                       ms[0], ms[1], ms[2], ms[3], ms[4], ms[5], ms[6], ms[7], parts.Rest(total), parts.count[0], parts.count[1], parts.count[2], parts.count[3]);
}
void AwaitStepPicture() {
    sc4::cSC43DRender* render = CityRenderer();
    if (!render || !g_groundScene || GroundSceneCheck() || Terrain() != &g_groundScene->Terrain() || !render->AwaitStep(g_groundScene->drawing)) return;
    FollowStepGround();
    AskEffectsRecord();
}

static sc4::SceneMemory g_sceneMemory;
void CountSceneMemory() {
    sc4::cSC43DRender* render = CityRenderer();
    if (platform::PerfLogOn() && render && render->Movers()) g_sceneMemory.CountCity(*render->Movers(), *render->Statics(), g_groundScene, EffectsRecordBytes());
}
void NoteSceneMemory() {
    if (sc4::cSC43DRender* render = CityRenderer(); render && render->Movers()) g_sceneMemory.Note(*render->Movers(), *render->Statics(), g_groundScene);
    else g_sceneMemory.NoteAllocator();
}

void ReportModelMaker() {
    std::printf("city view: model maker %s: %d models loaded, %d failed, %d instances, %d inserted\n", g_maker ? "up" : "MISSING", g_modelsLoaded.load(), g_modelsFailed.load(), g_instances.load(), g_inserted);
}

}  // namespace native

namespace native {
namespace {
TextureRelease<TextureRecords, LotTextures> g_textureRelease(g_textureRecords, g_lotTextures, g_sceneTextures, kLotTextureGroup);
cStaticScene* CityStatics() { return CityRenderer() && CityRenderer()->Movers() ? CityRenderer()->Statics() : nullptr; }
}  // namespace
void LoadWantedTextures() {
    platform::AssertCityOwner("LoadWantedTextures");
    for (const scene::TextureKey& key : g_sceneTextures.TakeWanted()) {
        g_textureRelease.Missed(key);
        LoadSceneTexture(key);
    }
}
void HoldModelTexture(std::uint64_t binding, int by) {
    auto* texture = reinterpret_cast<TextureBinding*>(binding);
    if (!texture) return;
    if (by > 0 && !texture->own) platform::AssertCityOwner("HoldModelTexture");
    texture->hold.uses += by;
}
std::uint64_t ModelTextureKey(std::uint64_t binding) {
    const auto* texture = reinterpret_cast<const TextureBinding*>(binding);
    return texture ? std::uint64_t{texture->group} << 32 | texture->instance : 0;
}
void AskTextureRelease() { g_textureRelease.Ask(); }   // message 0xba44eb51, on the city's owner
void ReleaseUnusedTextures() {
    if (g_driver) g_textureRelease.Here(CityStatics(), TextureZoom(), *g_driver);
}
void ReleaseTexturesInStep() {
    if (g_driver) g_textureRelease.InStep(CityStatics(), TextureZoom(), *g_driver);
}
void ReleaseDrawnTextures() { ReleaseDrawn(g_sceneTextures, CityStatics(), TextureZoom()); }   // the zoom is the drawing's own here
const scene::Texture* SceneTexture(const scene::TextureKey& wanted, scene::TextureKey& drawn, const scene::Handle& asker) {
    return g_sceneTextures.Ask(wanted, drawn, asker, [](const scene::TextureKey& key) {
        if (!platform::OwnsCityLock()) return false;
        const bool preparing = std::exchange(platform::tPreparingPicture, false);   // a picture prepared with the lock held
        LoadSceneTexture(key);
        platform::tPreparingPicture = preparing;
        return true;
    });
}
unsigned int FshTextureId(unsigned int group, unsigned int instance) { return PinnedTextureRecord(group, instance)->id; }
const std::vector<std::uint32_t>& FshFrameTextureIds(std::uint32_t group, std::uint32_t instance) { return FrameTextureIds(group, instance); }
bool FshPixelsRgba(std::uint32_t group, std::uint32_t instance, std::vector<std::uint8_t>& rgba, int& width, int& height) {
    std::vector<std::uint8_t> bytes;
    s3d::FshFile file;
    return LoadResourceBytes(kFshType, group, instance, bytes) && file.Open(bytes.data(), bytes.size()) && file.DecodeRgba8(0, rgba, width, height);
}
bool FshTextureSize(unsigned int group, unsigned int instance, int& width, int& height) {
    const FshTextureRef texture(group, instance);
    width = texture.Width();
    height = texture.Height();
    return texture.Id() != 0;
}
// Pictures that name the number still are asked before the texture goes, as for the models' (app/TextureRelease.h).
FshTextureRef::FshTextureRef(std::uint32_t group, std::uint32_t instance) : binding_(TextureRecord(group, instance)) {
    HoldModelTexture(reinterpret_cast<std::uint64_t>(binding_), 1);
}
FshTextureRef::~FshTextureRef() { HoldModelTexture(reinterpret_cast<std::uint64_t>(binding_), -1); }
unsigned int FshTextureRef::Id() const { return binding_->id; }
int FshTextureRef::Width() const { return binding_->width; }
int FshTextureRef::Height() const { return binding_->height; }
namespace {
TextureCounts g_textureCounts;
}  // namespace
void CountTexture(TextureKind kind, const std::vector<s3d::FshLevel>& levels) {
    if (!platform::PerfLogOn()) return;
    // Not the maker's own renderer: it is gone once the city is closed. A window's image, made on the main thread without the city, has no zoom.
    sc4::cSC43DRender* render = platform::OnMainThread() && !platform::OwnsCityLock() ? nullptr : CityRenderer();
    sc4::cSC4CameraControl* camera = render ? render->GetCameraControl() : nullptr;
    g_textureCounts.Add(static_cast<int>(kind), camera ? std::clamp(camera->Zoom(), 0, 6) : 7, levels);
}
void NoteTextureMemory() {
    static double last = -1000.0;
    if (!platform::PerfLogOn() || platform::PerfNowMs() - last < 1000.0) return;
    TextureCounts::Rows counts;
    if (!g_textureCounts.Take(counts)) return;
    last = platform::PerfNowMs();
    static const char* const kNames[5] = {"model", "lot", "network", "terrain", "other"};
    std::string line;
    for (int kind = 0; kind < 5; ++kind)
        for (int zoom = 0; zoom < 8; ++zoom) {
            const TextureCount& c = counts[kind][zoom];
            if (c.count == 0) continue;
            char part[96];
            std::snprintf(part, sizeof part, " %s/%s %ld %.2f %.2f", kNames[kind], zoom == 7 ? "-" : std::to_string(zoom).c_str(), c.count,
                          double(c.bytes) / 1048576.0, double(c.bytes32) / 1048576.0);
            line += part;
        }
    platform::PerfNote("textures (kind/zoom count MB MB-at-32-bits):%s", line.c_str());
}
// One level only: its callers (glyph pages, decal masks) build their pixels themselves; no FSH mip chain exists to upload.
unsigned int CreateBgraTexture(int width, int height, const void* pixels) {
    if (!g_driver || width <= 0 || height <= 0) return 0;
    const std::uint32_t id = g_driver->CreateTexture(4, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 1, 1);
    g_driver->LoadTextureLevel(id, 0, 0, 0, static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height), 3, 1, static_cast<std::uint32_t>(width), pixels);
    return id;
}
void DeleteDriverTexture(unsigned int id) {
    if (g_driver && id != 0) g_driver->DeleteTextures(1, &id);
}

// Debug (scenario `audit`): the renderer's grid models whose resource was made for another zoom than the camera's, and
// whether their owner's placeable still holds them (a model left in the renderer after its owner dropped it draws on).
void AuditRendererModels() {
    if (!g_render || !g_render->QuadGrid()) return;
    sc4::cSC4CameraControl* camera = g_render->GetCameraControl();
    const int zoom = camera ? camera->Zoom() : -1;
    SC4QuadGrid& grid = *g_render->QuadGrid();
    std::set<SC4GridElement*> seen;
    for (int x = 0; x < grid.Dimension(); ++x)
        for (int z = 0; z < grid.Dimension(); ++z)
            for (SC4GridElement* e : grid.Quadrant(x, z).elements) seen.insert(e);
    int total = 0, wrong = 0, orphaned = 0, printed = 0;
    for (SC4GridElement* e : seen) {
        auto* element = static_cast<::SC43DGridElement*>(e);
        if (!element->model) continue;
        auto* res = dynamic_cast<ResModel*>(element->model->GetResModel());
        if (!res || res->GetGroup() != 0xbadb57f1) continue;   // building-style models
        ++total;
        const int modelZoom = static_cast<int>((res->GetInstance() >> 8) & 0xf);
        if (modelZoom == zoom) continue;
        ++wrong;
        bool held = false;
        void* raw = nullptr;
        cIGZUnknown* owner = element->model->GetOwner();
        if (owner && owner->QueryInterface(0x26bb767e, &raw) && raw) {
            auto* occupant = static_cast<sc4::cISC4Occupant*>(raw);
            if (sc4::cISC43DPlaceableObject* placeable = occupant->GetPlaceableObject()) {
                std::uint32_t count = static_cast<std::uint32_t>(placeable->GetModelCount());
                std::vector<sc4::cIS3DModelInstance*> held_(count);
                if (count) placeable->GetModels(held_.data(), count);
                for (auto* m : held_) held = held || reinterpret_cast<s3d::cIS3DModelInstance*>(m) == element->model;
            }
            occupant->Release();
        }
        if (!held) ++orphaned;
        if (printed++ < 10)
            std::printf("audit: model %08x (zoom %d) flags %04x owner %p held %d\n", res->GetInstance(), modelZoom, element->flags,
                        static_cast<void*>(owner), int(held));
    }
    std::printf("audit: camera zoom %d: %d building models in the renderer, %d made for another zoom, %d not held by their owner\n",
                zoom, total, wrong, orphaned);
}

std::string DescribeOccupantModels(sc4::cISC4Occupant* occupant) {
    sc4::cISC43DPlaceableObject* placeable = occupant ? occupant->GetPlaceableObject() : nullptr;
    if (!placeable) return "no placeable";
    std::uint32_t count = static_cast<std::uint32_t>(placeable->GetModelCount());
    std::vector<sc4::cIS3DModelInstance*> held(count);
    if (count) placeable->GetModels(held.data(), count);
    std::vector<s3d::cIS3DModelInstance*> models;
    for (sc4::cIS3DModelInstance* m : held) models.push_back(reinterpret_cast<s3d::cIS3DModelInstance*>(m));   // as AddModelToRenderer
    char head[64];
    std::snprintf(head, sizeof head, "zooms %x models %u:", placeable->GetZoomLevelsCreatedFor(), count);
    std::string out = head;
    for (s3d::cIS3DModelInstance* model : models) {
        auto* res = model ? dynamic_cast<ResModel*>(model->GetResModel()) : nullptr;
        out += res ? " [" + res->Describe() + "]" : " [?]";
    }
    return out;
}

bool ShowPreviewOccupant(sc4::cISC4Occupant* occupant, bool show) {
    if (!g_maker || !occupant) return false;
    const std::uint32_t type = occupant->GetType();
    if (show) {
        g_maker->DoOccupantCreated(occupant, true, type);
        g_maker->DoOccupantShown(occupant, true, type);
    } else {
        g_maker->DoOccupantShown(occupant, false, type);
        g_maker->DoOccupantDestroyed(occupant, true, type);
    }
    return true;
}

}  // namespace native

namespace native {
int NativeShadowRenderQuality() {
    sc4::IModelMakerHost* host = sc4::ModelMakerHost();
    return host ? host->ShadowRenderQuality() : 0;
}
std::uint32_t NativeMapShadowTexture(std::uint32_t instance, std::uint8_t& rotation, std::uint32_t flags, std::uint32_t raised) {
    sc4::IModelMakerHost* host = sc4::ModelMakerHost();
    return host ? host->MapShadowTexture(instance, rotation, flags, raised) : 0;
}
std::uint32_t NativeModelInstanceID(sc4::cISC4Occupant* occupant, int zoom, int rotation, int state, bool flag, std::uint32_t* a, std::uint32_t* b) {
    sc4::IModelMakerHost* host = sc4::ModelMakerHost();
    return host && occupant ? host->GetModelInstanceID(occupant, zoom, rotation, state, flag, a, b) : 0;
}
}  // namespace native
