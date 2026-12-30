#include "app/NativeNetworkTool.h"
#include "app/NativeNetworkManager.h"

#include <cmath>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <cstring>
#include <utility>
#include <vector>

#include "app/NativeAudio.h"
#include "app/NativeCityView.h"
#include "app/NativeMods.h"
#include "app/NativeZoneTool.h"
#include "sc4/SurfaceWater.h"
#include "sc4/AutoHelpers.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/NetworkTool.h"
#include "sc4/PipeTool.h"
#include "sc4/SubwayOccupant.h"
#include "sc4/SubwayTool.h"
#include "sc4/TrafficSimulator.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/NetworkToolUI.h"
#include "sc4/NetworkPreview.h"
#include "app/NativeModelMaker.h"
#include "sc4/NetworkWorldCache.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/TileRules.h"
#include "sc4/Exemplar.h"
#include "sc4/FloraOccupant.h"
#include "sc4/Demolition.h"
#include "sc4/PowerLineTool.h"
#include "app/NativeDemolition.h"
#include "app/NativeDecalOverlay.h"
#include "sc4/OverlayManager.h"
#include "gz/cGZPersistResourceManager.h"
#include "app/NativeUi.h"
#include "gz/WinBtn.h"
#include "sc4/SC4UI.h"
#include "gz/cGZPersistResourceKey.h"
#include <string>
#include "sc4/Render3D.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/WinMapView.h"
#include "sc4/ViewInputControlNetworkTool.h"
#include "sc4/ViewUtilities.h"
#include "sc4/cSC4City.h"
#include "gz/RZServices.h"
#include "sc4/NeighborsSimulator.h"
#include "sc4/cSTETerrain.h"
#include "sc4/cSTETerrainView3D.h"
#include "sc4/LocalGridHelper.h"
#include "sc4/SC4UI.h"
#include "sc4/OccupantManager.h"
#include "sc4/PowerLineTool.h"
#include "sc4/NetworkBridgeOccupant.h"
#include "sc4/NetworkManager.h"
#include "sc4/ResourceAsFile.h"
#include "rz/cRZIniFile.h"
#include "sc4/VertexHtConstraintSatisfier.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/Lot.h"

namespace native {
extern sc4::cSTETerrainView3D* g_terrainView;   // app/NativeTerrainView.cpp
int NativeViewZoom();   // NativeAutomataManagerHost.cpp
int NativeZoneTypeAt(int x, int z);   // NativeDisasters.cpp: the zone manager's GetZoneType
namespace {

// The current city: SL::spCity, as the original asks (a pointer kept from an earlier city outlives it).
sc4::cSC4City* CurrentCity() { return dynamic_cast<sc4::cSC4City*>(SL::spCity); }
sc4::cSC4View3DWin* g_view = nullptr;
// The terrain view's display-grid switch (Windows slot 0x50, 0x00752ae0), as the zone tool reads it.
bool DisplayGridShown() { return g_terrainView && g_terrainView->GetDisplayGridFlag(); }

sc4::cSTETerrain* Terrain() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<sc4::cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();
    return terrain;
}
sc4::cISC4OccupantManager* Occupants() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::OccupantManager) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return nullptr;
    auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
    manager->Release();
    return manager;
}
sc4::cSC4BudgetSimulator* Budget() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::BudgetSimulator) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    auto* out = serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4BudgetSimulator ? static_cast<sc4::cSC4BudgetSimulator*>(serializable) : nullptr;
    serializable->Release();
    return out;
}
SC4ViewUtilities* ViewUtilities() {
    sc4::cSC43DRender* render = CityRenderer();
    return render ? render->GetViewUtilities() : nullptr;
}

// sNetworkTypeInfo (i386 0x00c1fcc0, 13 records of 0x114 bytes) as cSC4NetworkTool::ReloadNetworkTypeInfo fills it
// (i386 0x0012320a): the ids, cursors and pen widths it writes directly, then LoadBridgeTypes (the type's section of the
// network ini), LoadSupports (the support structure exemplars of group 0x8974f80f, for the types that have them) and
// LoadPlacementParams. LoadEvaluator is the tile rules' (TileRules.cpp).
struct TypeRecord {
    std::uint32_t vic, exemplar, toolView, cursor, directionalCursor;
    int penX, penZ;
};
constexpr TypeRecord kTypeRecords[13] = {
    {0xa766c101, 0x2821ed93, 0x00, 0xe17bb266, 0x49e13260, 1, 1},   // 0 road
    {0xc8433ecb, 0xe8347989, 0x00, 0x217bb308, 0x00000000, 1, 1},   // 1 rail
    {0x08433f47, 0xa8434037, 0x00, 0x8bf30a8b, 0x00000000, 2, 2},   // 2 elevated highway
    {0x092a047d, 0xa92a02ea, 0x00, 0x2a920bf9, 0x00000000, 1, 1},   // 3 street
    {0x09511847, 0xa951171c, 0xf0, 0x82c2ff49, 0x00000000, 1, 1},   // 4 pipe
    {0xa88e1592, 0x088e1962, 0x00, 0xa16f1463, 0x69e13770, 1, 2},   // 5 power line
    {0x0b730a26, 0xcb730fac, 0x00, 0x6b730b83, 0x00000000, 2, 2},   // 6 avenue
    {0x8a15ee13, 0x8a15f3f2, 0xf1, 0xc17bb329, 0x00000000, 1, 1},   // 7 subway
    {0x0b79e2e1, 0x2b79dffb, 0x00, 0xab79e761, 0x00000000, 1, 1},   // 8 light rail
    {0xabe08433, 0xebe084c2, 0x00, 0xebe091b6, 0x00000000, 1, 1},   // 9 monorail
    {0x2be08438, 0xcbe084cb, 0x00, 0xabe091a8, 0x00000000, 1, 1},   // 10 one-way road
    {0x4be08afb, 0x6be08658, 0x00, 0x4be091b2, 0x00000000, 1, 1},   // 11 dirt road
    {0x6be0843b, 0xebe084d1, 0x00, 0x6be091b4, 0x00000000, 2, 2},   // 12 ground highway
};

// sNetworkTypeInfo +0: 1 = simple edge subtypes, 2 = complex (ReloadNetworkTypeInfo).
constexpr int kTypeKinds[13] = {1, 2, 0, 1, 1, 0, 0, 1, 2, 2, 1, 1, 0};

class TypeInfo final : public sc4::INetworkTypeInfo {
public:
    explicit TypeInfo(std::uint32_t type) : type_(type) {
        // LoadPlacementParams(kNetworkPlacementExemplarIDs[type]) (the power line has none).
        const std::uint32_t id = sc4::kNetworkPlacementExemplarIDs[type];
        void* raw = nullptr;
        if (id && SL::spRM && SL::spRM->GetResource(cGZPersistResourceKey{0x6534284a, sc4::kNetworkPlacementExemplarGroup, id}, 0xa52160f5, &raw, 0, nullptr) && raw) {
            auto* exemplar = static_cast<sc4::cISCResExemplar*>(raw);
            sc4::LoadNetworkPlacementParams(exemplar->AsISCPropertyHolder(), params_);
            exemplar->Release();
        }
        // LoadBridgeTypes(ini, kBridgeSections[type], 0x1000 + type, the pen width) from the network ini {0, 0x8a5971c5, 0x8a5993b9}
        // ReloadRules opens; the power line has no section.
        static constexpr const char* kBridgeSections[13] = {
            "RoadBridgeExemplars", "RailBridgeExemplars", "HighwayBridgeExemplars", "StreetBridgeExemplars",
            "PipeBridgeExemplars", nullptr, "AvenueBridgeExemplars", "SubwayBridgeExemplars", "LightRailBridgeExemplars",
            "MonorailBridgeExemplars", "OneWayRoadBridgeExemplars", "DirtRoadBridgeExemplars", "GroundHighwayBridgeExemplars"};
        if (kBridgeSections[type]) {
            cIGZFile* file = nullptr;
            if (sc4::SC4GetResourceAsFile(cGZPersistResourceKey{sc4::kNetworkManagerIniType, sc4::kNetworkManagerIniGroup, sc4::kNetworkManagerIniInstance}, &file, false) && file) {
                cRZIniFile ini(file);
                sc4::LoadNetworkBridgeTypes(ini, kBridgeSections[type], bridges_, 0x1000 + type, kTypeRecords[type].penX);
                file->Release();
            }
        }
        // LoadSupports(0x8974f80f): road, one-way road, dirt road, rail, light rail, monorail and street.
        if (type == 0 || type == 10 || type == 11 || type == 1 || type == 8 || type == 9 || type == 3)
            sc4::LoadNetworkSupportStructures(0x8974f80f, supports_);
        if (!bridges_.empty()) std::printf("network type %u: %zu bridge types, %zu support structures\n", type, bridges_.size(), supports_.size());
        if (std::getenv("SC4_BRIDGE_TYPES")) {
            for (const sc4::cSC4NetworkBridgeTypeInfo& b : bridges_)
                std::printf("network type %u bridge %08x \"%s\": span %u..%u, width %u, ramp %u, pylons %u every %u, %s%s, depth %.1f..%.1f, clearance water %.1f land %.1f%s\n", type, b.id,
                            b.name.c_str(), b.minSpan, b.maxSpan, b.width, b.rampLength, b.pylonLength, b.pylonSpacing, b.isWater ? "water" : "",
                            b.isLand ? " land" : "", b.minWaterDepth, b.maxWaterDepth, b.waterClearance, b.landClearance,
                            b.suspensionTopTexture && b.suspensionHangerTexture ? ", suspension" : (b.hasCables ? ", cables" : ""));
        }
            for (const sc4::cSC4NetworkBridgeTypeInfo& b : bridges_) {
                if (!std::getenv("SC4_BRIDGE_TYPES")) break;
                std::string text;
                for (float s : b.rampSupportHeights) text += " " + std::to_string(s);
                text += " |";
                for (float s : b.pylonSupportHeights) text += " " + std::to_string(s);
                std::printf("network type %u bridge %08x supports ramp/pylon:%s, specializations %zu\n", type, b.id, text.c_str(), b.specializations.size());
            }
        sc4::LoadNetworkSlopeLimits(params_, slopeLimits_);   // the tail of LoadPlacementParams, run with or without the exemplar
    }
    std::uint32_t ViewInputControlId() const override { return kTypeRecords[type_].vic; }
    std::uint32_t ToolViewId() const override { return kTypeRecords[type_].toolView; }
    std::uint32_t CursorId() const override { return kTypeRecords[type_].cursor; }
    std::uint32_t DirectionalCursorBase() const override { return kTypeRecords[type_].directionalCursor; }
    std::uint32_t DefaultExemplarId() const override { return kTypeRecords[type_].exemplar; }
    int PenWidthX() const override { return kTypeRecords[type_].penX; }
    int PenWidthZ() const override { return kTypeRecords[type_].penZ; }
    const std::vector<sc4::cSC4NetworkBridgeTypeInfo>& BridgeTypes() const override { return bridges_; }
    const sc4::cSC4NetworkPlacementParams& PlacementParams() const override { return params_; }
    const sc4::cSC4NetworkSupportStructInfo* FindSupportStructure(std::uint32_t id) const override {
        auto it = supports_.find(id);
        return it == supports_.end() ? nullptr : &it->second;
    }
    std::uint32_t PlacementExemplarId() const override { return sc4::kNetworkPlacementExemplarIDs[type_]; }
    const sc4::cSC4NetworkSlopeLimits& SlopeLimits() const override { return slopeLimits_; }

private:
    std::uint32_t type_;
    std::vector<sc4::cSC4NetworkBridgeTypeInfo> bridges_;
    std::map<std::uint32_t, sc4::cSC4NetworkSupportStructInfo> supports_;
    sc4::cSC4NetworkPlacementParams params_{};
    sc4::cSC4NetworkSlopeLimits slopeLimits_{};
};

// cSC4NetworkPreview's terrain and textures.
class PreviewHost final : public sc4::INetworkPreviewHost {
public:
    float VertexAltitude(int x, int z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitudeAtVertex(x, z) : 0.0f; }
    float WaterDepth(int x, int z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetWaterDepthAtVertex(x, z) : 0.0f; }
    bool WaterShown() override { sc4::cSTETerrain* t = Terrain(); return t && t->GetWaterSurfaceDisplayState(); }
    bool TriangulationFlipped(int x, int z) override {
        sc4::cSTETerrain* t = Terrain();
        return t && t->IsTriangulationFlipped(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z));
    }
    int Texture(const cGZPersistResourceKey& key) override { return static_cast<int>(FshTextureId(key.group, key.instance)); }
};
PreviewHost g_previewHost;

// cSC4DemolishByNetworksOccupantFilter (i386 0x0022ec0a): every occupant that does not answer interface 0xa9764c8c.
struct DemolishByNetworksFilter final : sc4::IDemolishFilter {
    bool IsOccupantIncluded(sc4::IDemolishable* occupant) override {
        sc4::cISC4Occupant* o = native::DemolitionOccupant(occupant);
        void* raw = nullptr;
        if (!o || !o->QueryInterface(0xa9764c8c, &raw) || !raw) return true;
        static_cast<cIGZUnknown*>(raw)->Release();
        return false;
    }
    bool IsOccupantTypeIncluded(std::uint32_t) override { return true; }
} g_byNetworks;

// Every network occupant on cell (x, z) whose network flags meet `typeMask` (what the tool's cSC4NetworkORFilter takes,
// i386 0x002eee88), borrowed for the call.
template <typename Fn>
void ForCellNetworkOccupants(std::uint32_t x, std::uint32_t z, std::uint32_t typeMask, Fn&& fn) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!occupants) return;
    const int cell[2] = {static_cast<int>(x), static_cast<int>(z)};
    sc4::OccupantList list;
    if (!occupants->GetOccupantsByStandardCityCells(list, cell, cell, 0xc772bf98u, 0xffffffffu)) return;
    for (sc4::cISC4Occupant* occupant : list) {
        auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        if (network && (network->GetNetworkFlag() & typeMask) != 0) fn(network);
    }
    occupants->ReleaseOccupantList(list);
}

// The tool's two cSC4VertexHtConstraintSatisfier members (+0x228 / +0x328), reached through the tool's satisfier seam.
class ConstraintSatisfier final : public sc4::INetworkConstraintSatisfier {
public:
    void AddVertexToSolve(int vertexId, float height) override { solver_.AddVertexToSolve(vertexId, height); }
    bool GetHeight(int vertexId, float& out) override { return solver_.GetHeight(vertexId, out); }
    void InsertRangeConstraint(int vertexId, float low, float high) override { solver_.InsertRangeConstraint(vertexId, low, high); }
    void InsertPreferredRangeConstraint(int vertexId, float low, float high) override { solver_.InsertPreferredRangeConstraint(vertexId, low, high); }
    void InsertPreferredValueConstraint(int vertexId, float value) override { solver_.InsertPreferredValueConstraint(vertexId, value); }
    void InsertFixedVertex(int vertexId, float height) override { solver_.InsertFixedVertex(vertexId, height); }
    void InsertEqualityConstraint(std::uint32_t a, std::uint32_t b) override {
        solver_.InsertEqualityConstraint(static_cast<std::int32_t>(a), static_cast<std::int32_t>(b));
    }
    bool Init(float low, float high) override { return solver_.Init(low, high); }
    bool Shutdown() override { return solver_.Shutdown(); }
    bool Solve() override { return solver_.Solve(); }
    bool IsInToSolveSet(int vertexId) override { return solver_.IsInToSolveSet(vertexId); }
    void InsertSlopeConstraint(int a, int b, float maxSlope) override { solver_.InsertSlopeConstraint(a, b, maxSlope); }
    void InsertSmoothnessConstraint(int a, int b, int c, float limit) override { solver_.InsertSmoothnessConstraint(a, b, c, limit); }
    void RewindSolvedVertexList() override { solver_.RewindSolvedVertexList(); }
    bool GetNextSolvedVertexAndItsHeight(int& vertexId, float& height) override {
        std::int32_t id = 0;
        const bool more = solver_.GetNextSolvedVertexAndItsHeight(id, height);
        vertexId = id;
        return more;
    }

private:
    sc4::cSC4VertexHtConstraintSatisfier solver_;
};

// The satisfier's terrain (SL::spTerrain GetVertex): the grid coordinates of a vertex id for its debug dump.
class VertexHtConstraintHost final : public sc4::IVertexHtConstraintHost {
public:
    void GetVertex(std::int32_t index, std::int32_t& x, std::int32_t& z) override {
        x = 0;
        z = 0;
        if (sc4::cSTETerrain* t = Terrain()) t->GetVertex(index, x, z);
    }
};

// The zone developer is the city's lot manager (cISC4LotManager).
sc4::cSC4ZoneDeveloper* LotManager() {
    cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::ZoneDeveloper) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
    auto* serializable = static_cast<cIGZSerializable*>(raw);
    sc4::cSC4ZoneDeveloper* out = serializable->GetGZCLSID() == sc4::cSC4ZoneDeveloper::kZoneDeveloperClassId
                                      ? dynamic_cast<sc4::cSC4ZoneDeveloper*>(serializable) : nullptr;
    serializable->Release();
    return out;
}

class ToolHost final : public sc4::INetworkToolHost {
public:
    void RegisterShutdownCallback(bool (*)(void*), void*) override {}
    cIGZFile* OpenResourceFile(const cGZPersistResourceKey& key) override {
        cIGZFile* file = nullptr;
        return sc4::SC4GetResourceAsFile(key, &file, false) ? file : nullptr;
    }
    // SL::spTerrain, borrowed (the tool counts its own reference); the solver reads the terrain through this host.
    cIGZUnknown* AcquireTerrain() override { return CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::Terrain) : nullptr; }
    float TerrainCellSize() override { return 16.0f; }
    float TerrainVertexHeight(std::int32_t vertex) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitude(vertex) : 0.0f; }
    // QueryUserForPotentialIntersections: a new tool of the type (GetNetworkTool(type, true)), the budget, the terrain, the
    // preview effect (the effects manager through the local grid helper, placed as the intersection tool places it), the
    // generic confirmation dialog and the confirmation sound.
    sc4::cSC4NetworkTool* AcquireNetworkTool(std::uint32_t type) override {
        auto* tool = new sc4::cSC4NetworkTool(type);
        tool->AddRef();
        return tool;
    }
    std::int64_t TotalFunds() override { sc4::cSC4BudgetSimulator* b = Budget(); return b ? b->GetTotalFunds() : 0; }
    void WithdrawFunds(std::int64_t amount) override { if (sc4::cSC4BudgetSimulator* b = Budget()) b->WithdrawFunds(amount); }
    float TerrainAltitude(float x, float z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    cIGZUnknown* StartEffect(const std::string& name, const float (&position)[3], std::uint8_t rotation, bool flip) override {
        sc4::ILocalGridHost* grid = sc4::LocalGridHost();
        sc4::ILocalGridEffect* effect = grid && grid->Effects() ? grid->Effects()->Create(name.c_str()) : nullptr;
        if (!effect) return nullptr;
        cS3DTransform transform;
        transform.translation[0] = position[0];
        transform.translation[1] = position[1];
        transform.translation[2] = position[2];
        transform.flags |= 1;
        transform.changeCounter = static_cast<std::uint8_t>(transform.changeCounter + 1);
        // cS3DMatrix3::MakeIdentity + RotateY(rotation * -pi/2); a flipped piece negates the first row
        const float angle = static_cast<float>(rotation) * -1.5707964f, c = std::cos(angle), s = std::sin(angle);
        float m[3][3] = {{c, 0, s}, {0, 1, 0}, {-s, 0, c}};
        if (flip) for (float& v : m[0]) v = -v;
        std::memcpy(transform.rotation, m, sizeof m);
        transform.flags |= 4;
        transform.changeCounter = static_cast<std::uint8_t>(transform.changeCounter + 1);
        effect->SetEffectTransform(transform);
        effect->Start(0);
        return effect;
    }
    void StopEffect(cIGZUnknown* effect) override {
        auto* grid = static_cast<sc4::ILocalGridEffect*>(effect);
        grid->Stop(0);
        grid->Release();
    }
    bool ConfirmationDialog(const cIGZString& text) override { return nSC4UI::GenericConfirmationDialog(cRZString(""), text, nullptr, nullptr); }
    void PlayUISound(std::uint32_t sound) override { PlayGameSound(sound); }
    bool TerrainAllowsNetwork(std::uint32_t x, std::uint32_t z) override { sc4::cSTETerrain* t = Terrain(); return t && t->CellHasWater(x, z); }
    bool TunnelsAnywhere() override { return native::BuiltinModOn("roadtunnels"); }
    int ZoneTypeAt(std::uint32_t x, std::uint32_t z) override { return NativeZoneTypeAt(static_cast<int>(x), static_cast<int>(z)); }
    // The bridge solve: terrain vslot 0x48 / 0x44 and occupant manager vslot 0xa4 with the tool's cSC4NetworkORFilter.
    float CellMaxSurfaceLevel(std::uint32_t x, std::uint32_t z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetMaxSurfaceLevel(x, z) : 0.0f; }
    void CellCornerAltitudes(std::uint32_t x, std::uint32_t z, float out[4]) override {
        sc4::cSTETerrain* t = Terrain();
        if (t) t->GetCellCornerAltitudes(x, z, out);
        else out[0] = out[1] = out[2] = out[3] = 0.0f;
    }
    // InsertBridgePiece splits a support column at the water surface (terrain vslot 0x7c).
    float WaterLevelAt(float x, float z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetWaterLevel(x, z) : 0.0f; }
    bool NetworkOccupantInRect(int x0, int z0, int x1, int z1, std::uint32_t typeMask) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return false;
        const int a[2] = {x0, z0}, b[2] = {x1, z1};
        sc4::OccupantList list;
        if (!occupants->GetOccupantsByStandardCityCells(list, a, b, 0xc772bf98u, 0xffffffffu)) return false;
        bool found = false;
        for (sc4::cISC4Occupant* occupant : list) {
            auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
            if (network && (network->GetNetworkFlag() & typeMask) != 0) found = true;
        }
        occupants->ReleaseOccupantList(list);
        return found;
    }
    bool OccupantInRect(int x0, int z0, int x1, int z1) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return false;
        const int a[2] = {x0, z0}, b[2] = {x1, z1};
        sc4::OccupantList list;
        if (!occupants->GetOccupantsByStandardCityCells(list, a, b, static_cast<sc4::cISC4OccupantFilter*>(nullptr), 0xffffffffu)) return false;
        const bool found = !list.empty();
        occupants->ReleaseOccupantList(list);
        return found;
    }
    int CityWidth() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountX()) : 0; }
    int CityHeight() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountZ()) : 0; }
    // SL::spOccupantManager (the tool counts it). The pipe and subway tools insert their preview and placed pieces into it;
    // without it a pipe drag built its preview pieces but nothing drew them until the release.
    cIGZUnknown* AcquireOccupantManager() override { return Occupants(); }
    // SL::spRenderer vslot 0x100 / 0x108 (layer 5, priority 1000).
    void AddRenderLayer(sc4::INetworkPreview* layer, std::uint32_t list, std::int32_t priority) override {
        if (auto* view = dynamic_cast<sc4::cSC4NetworkPreview*>(layer); view && CityRenderer())
            CityRenderer()->AddViewObject(view, static_cast<int>(list), static_cast<std::uint32_t>(priority));
    }
    void RemoveRenderLayer(sc4::INetworkPreview* layer) override {
        if (auto* view = dynamic_cast<sc4::cSC4NetworkPreview*>(layer); view && CityRenderer()) CityRenderer()->RemoveViewObject(view);
    }
    // the draw context's zoom (SL::spRenderer vslot 0x28 -> +0x14); camera message 0xa6b79602 replaces it with void2's zoom
    std::uint32_t RendererZoom() override { return static_cast<std::uint32_t>(NativeViewZoom()); }
    void RegisterMessage(cIGZMessageTarget2* target, std::uint32_t type) override { if (SL::spMS2) SL::spMS2->AddNotification(target, type); }
    void UnregisterMessage(cIGZMessageTarget2* target, std::uint32_t type) override { if (SL::spMS2) SL::spMS2->RemoveNotification(target, type); }
    sc4::INetworkPreview* CreatePreview() override { return new sc4::cSC4NetworkPreview(); }
    sc4::INetworkWorldCache* CreateWorldCache() override { return new sc4::cSC4NetworkWorldCache(); }
    sc4::INetworkConstraintSatisfier* CreateConstraintSatisfier() override { return new ConstraintSatisfier(); }
    void DestroyToolObjects(sc4::INetworkWorldCache* cache, sc4::INetworkConstraintSatisfier* a, sc4::INetworkConstraintSatisfier* b) override {
        delete cache;
        delete a;
        delete b;
    }
    // The height solve's terrain and lot calls.
    std::int32_t TerrainVertexIndex(std::int32_t x, std::int32_t z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetVertIndex(x, z) : -1; }
    float TerrainMaxAllowedHeight() override { return sc4::cSTETerrain::MaxAllowedHeight(); }
    void SetTerrainVertexHeight(std::int32_t vertex, float height) override { if (sc4::cSTETerrain* t = Terrain()) t->SetAltitude(vertex, height); }
    void BeginLongTerrainOperation() override { if (sc4::cSTETerrain* t = Terrain()) t->BeginLongTerrainOperation(); }
    void RedisplayTerrain(std::int32_t minX, std::int32_t minZ, std::int32_t maxX, std::int32_t maxZ, std::uint32_t flags) override {
        if (sc4::cSTETerrain* t = Terrain()) t->RedisplayTerrain(true, true, sc4::TerrainRect{minX, minZ, maxX, maxZ}, flags);
    }
    void EndLongTerrainOperation() override { if (sc4::cSTETerrain* t = Terrain()) t->EndLongTerrainOperation(); }
    void LotVertexAltitudeAdjustmentRange(std::int32_t x, std::int32_t z, float& minAltitude, float& maxAltitude) override {
        if (sc4::cSC4ZoneDeveloper* lots = LotManager()) {
            lots->GetLotVertexAltitudeAdjustmentRange(x, z, minAltitude, maxAltitude);
            return;
        }
        sc4::INetworkToolHost::LotVertexAltitudeAdjustmentRange(x, z, minAltitude, maxAltitude);
    }
    bool LotBoundingRectAt(std::uint32_t x, std::uint32_t z, std::int32_t (&rect)[4]) override {
        sc4::cSC4ZoneDeveloper* lots = LotManager();
        sc4::cSC4Lot* lot = lots ? lots->GetLot(static_cast<int>(x), static_cast<int>(z), false) : nullptr;
        if (!lot) return false;
        lot->GetBoundingRect(rect);
        return true;
    }
    const sc4::INetworkTypeInfo* NetworkTypeInfo(std::uint32_t type) override {
        // Never destroyed: the input controls shut down from the window manager's destructor at exit, after function statics.
        static auto* infos = [] {
            auto* v = new std::vector<TypeInfo>();
            for (std::uint32_t t = 0; t < 13; ++t) v->emplace_back(t);
            return v;
        }();
        return type < infos->size() ? &(*infos)[type] : nullptr;
    }
    // SL::spRM GetResource({type, group, instance}, iid): the power line tool's pole exemplars. One reference, or null.
    cIGZUnknown* GetTuningProperty(std::uint32_t type, std::uint32_t group, std::uint32_t instance, std::uint32_t iid) override {
        void* raw = nullptr;
        if (!SL::spRM || !SL::spRM->GetResource(cGZPersistResourceKey{type, group, instance}, iid, &raw, 0, nullptr) || !raw) return nullptr;
        return static_cast<cIGZUnknown*>(raw);
    }
    // SC4LoadString: the failure reasons (group 0x2a592fd1) come from the localized string tables.
    bool LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) override { return native::LoadLocalizedString(group, instance, out); }
    // GetNetworkOccupant (i386 0x00126b82): the first occupant of the cell the tool's cSC4NetworkORFilter takes (a network
    // occupant with one of the tool's network flags), one reference.
    // Windows cSC4NetworkTool::CheckForReservedTiles(x, z, type) (0x006392f0): of every occupant in the cell (occupant manager
    // vslot 0xa0, any type), a landfill (0x6a11bd2b) reserves it, and so does an immovable network piece (vslot 0x44) that lacks
    // flag 0x200000 (vslot 0x20) or is not of the tool's type (vslot 0x58 IsOfType); buildings (0x278128a0) never do.
    bool CellReserved(std::uint32_t x, std::uint32_t z, std::uint32_t type) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return false;
        const int cell[2] = {static_cast<int>(x), static_cast<int>(z)};
        sc4::OccupantList list;
        if (!occupants->GetOccupantsByStandardCityCells(list, cell, cell, 0u, 0xffffffffu)) return false;
        bool reserved = false;
        for (sc4::cISC4Occupant* occupant : list) {
            const std::uint32_t kind = occupant->GetType();
            if (kind == 0x6a11bd2bu) reserved = true;
            else if (kind == 0xc772bf98u) {
                auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
                if (network && network->IsImmovable() && (!network->HasNetworkFlag(0x200000u) || !network->IsOfType(type))) reserved = true;
            }
        }
        occupants->ReleaseOccupantList(list);
        return reserved;
    }
    sc4::cSC4NetworkOccupant* PlacedNetworkOccupantAt(std::uint32_t x, std::uint32_t z, std::uint32_t typeMask) override {
        sc4::cSC4NetworkOccupant* found = nullptr;
        ForCellNetworkOccupants(x, z, typeMask, [&found](sc4::cSC4NetworkOccupant* network) {
            if (found || !network->IsPlaced()) return;
            network->AddRef();
            found = network;
        });
        return found;
    }
    sc4::cSC4NetworkOccupant* NetworkOccupantAt(std::uint32_t x, std::uint32_t z, std::uint32_t typeMask) override {
        sc4::cSC4NetworkOccupant* found = nullptr;
        ForCellNetworkOccupants(x, z, typeMask, [&found](sc4::cSC4NetworkOccupant* network) {
            if (found) return;
            network->AddRef();
            found = network;
        });
        return found;
    }
    // DestroyOccupantsAndResolve's outside calls (network-tools.md §10).
    void SendOccupantDemolished(sc4::cSC4NetworkOccupant* occupant) override {
        if (!SL::spMS2 || !occupant) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(sc4::kMessageOccupantDemolished);
        message->SetVoid1(static_cast<sc4::cISC4Occupant*>(occupant));
        message->SetIGZUnknown(static_cast<sc4::cISC4Occupant*>(occupant));
        SL::spMS2->MessageSend(message);
        message->Release();
    }
    bool RemoveNetworkOccupant(sc4::cSC4NetworkOccupant* occupant) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        return occupants && occupant && occupants->RemoveOccupant(occupant, false, 0);
    }
    void RemovePreviewOccupant(sc4::cSC4NetworkOccupant* occupant) override {
        if (sc4::cISC4OccupantManager* occupants = Occupants(); occupants && occupant) occupants->RemoveOccupant(occupant, true, 0);
    }
    void GetIntersectionPieces(sc4::cSC4NetworkOccupant* occupant, std::vector<sc4::cSC4NetworkOccupant*>& out) override {
        NetworkIntersectionPieces(occupant, out);
    }
    // Windows 0x00633534: SL::spSurfaceWater vslot 0x28 AltitudeAtWhichFloodingWillOccur at the corner (the highest water
    // surface of the vertex and its water-covered neighbors, never below the sea level).
    float WaterSurfaceAtVertex(std::int32_t x, std::int32_t z) override {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::SurfaceWater) : nullptr;
        auto* water = object ? dynamic_cast<sc4::cSTESurfaceWater*>(object) : nullptr;
        return water ? water->AltitudeAtWhichFloodingWillOccur(x, z) : -3.4e38f;
    }
    int NetworkTypeKind(std::uint32_t type) override { return type < 13 ? kTypeKinds[type] : 0; }
    static sc4::cSC4TrafficSimulator* Traffic() {
        cIGZUnknown* object = CurrentCity() ? CurrentCity()->GetComponent(sc4::CityComponent::TrafficSimulator) : nullptr;
        return object ? dynamic_cast<sc4::cSC4TrafficSimulator*>(object) : nullptr;
    }
    bool OnRoundabout(std::uint32_t x, std::uint32_t z) override {
        auto* traffic = Traffic();
        return traffic && traffic->Roundabout(static_cast<int>(x), static_cast<int>(z));
    }
    void TrafficCircleToggled(std::uint32_t x, std::uint32_t z, bool circle) override {
        if (auto* traffic = Traffic()) traffic->SetTrafficCircle(static_cast<int>(x), static_cast<int>(z), circle);
    }
    int InsertNetworkOccupant(sc4::cSC4NetworkOccupant* occupant, std::uint32_t data) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        return occupants && occupants->InsertOccupant(static_cast<sc4::cISC4Occupant*>(occupant), data) ? 1 : 0;
    }
    // ClearNetworkOccsFromCell (Windows 006272f0): every occupant of the cell, in list order: one the tool's network filter
    // takes leaves the manager (RemoveOccupant(occupant, true, 0)); otherwise, for a surface network (not types 4, 5, 7),
    // a power pole (type 0x2890d4de, flag 1 set) whose own cell is this one is demolished
    // (DemolishOccupant(true, pole, privilege 1, 0x2001, null, false, null)).
    void ClearCellForNetwork(std::uint32_t x, std::uint32_t z, std::uint32_t typeMask, std::uint32_t networkType) override {
        sc4::cISC4OccupantManager* occupants = Occupants();
        if (!occupants) return;
        const int cell[2] = {static_cast<int>(x), static_cast<int>(z)};
        sc4::OccupantList list;
        if (!occupants->GetOccupantsByStandardCityCells(list, cell, cell, 0u, 0xffffffffu)) return;
        for (sc4::cISC4Occupant* occupant : list) {
            auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
            if (network && (network->GetNetworkFlag() & typeMask) != 0) {
                occupants->RemoveOccupant(occupant, true, 0);
                continue;
            }
            if (networkType == 4 || networkType == 5 || networkType == 7) continue;
            if (occupant->GetType() != 0x2890d4deu || !occupant->IsFlagSet(1)) continue;
            void* raw = nullptr;
            if (!occupant->QueryInterface(0xa8c86142u, &raw) || !raw) continue;
            auto* pole = dynamic_cast<sc4::IPowerPoleOccupant*>(static_cast<sc4::cISC4PowerPoleOccupant*>(raw));
            std::uint32_t px = 0, pz = 0;
            if (pole) pole->GetCell(px, pz);
            if (pole && px == x && pz == z) native::DemolishOccupant(true, occupant, 0x2001, nullptr);
            static_cast<sc4::cISC4PowerPoleOccupant*>(raw)->Release();
        }
        occupants->ReleaseOccupantList(list);
    }
    bool HasPrebuiltModelExemplar(std::uint32_t type, std::uint32_t piece) override {
        std::vector<std::uint8_t> bytes;
        return type < 13 && LoadResourceBytes(0x6534284a, kTypeRecords[type].exemplar, piece, bytes);
    }
    // DestroyHilightedOccupants (i386 0x00122e3c) and the pricing (network-tools.md 8.0.1): ComputeDemolitionRegionForPlacementCells
    // (i386 0x0061F7C0) turns the candidate cells into the region of the LOTS under them: every candidate's lot (lot-manager GetLot,
    // its inclusive rect) adds its zoned cells that hold no network occupant of the tool's layer; a marked zone of 10..15 refuses
    // the placement before any demolition. Then spDemolition DemolishRegion(commit, region, privilege 1, 0x2001, false,
    // cSC4DemolishByNetworksOccupantFilter, cost). Candidates without a lot only widen the region's bounds.
    bool DemolishForNetwork(bool commit, const std::vector<sc4::SC4PointU>& cells, std::uint32_t layerMask, std::int64_t& cost) override {
        return Demolish(commit, cells, layerMask, cost, nullptr);
    }
    bool DemolishForNetworkOccupants(const std::vector<sc4::SC4PointU>& cells, std::uint32_t layerMask, std::int64_t& cost,
                                     std::vector<sc4::cISC4Occupant*>& demolished) override {
        demolished.clear();
        return Demolish(false, cells, layerMask, cost, &demolished);
    }
    bool Demolish(bool commit, const std::vector<sc4::SC4PointU>& cells, std::uint32_t layerMask, std::int64_t& cost,
                  std::vector<sc4::cISC4Occupant*>* demolished) {
        if (cells.empty()) return true;   // no outputs written
        sc4::cSC4ZoneDeveloper* lots = LotManager();
        int minX = INT32_MAX, minZ = INT32_MAX, maxX = 0, maxZ = 0;   // the union, exclusive maxima
        auto grow = [&](int x0, int z0, int x1, int z1) {
            minX = std::min(minX, x0); minZ = std::min(minZ, z0);
            maxX = std::max(maxX, x1); maxZ = std::max(maxZ, z1);
        };
        std::vector<std::array<int, 4>> rects;   // converted rects (exclusive maxima), not deduplicated
        for (const sc4::SC4PointU& c : cells) {
            const int x = static_cast<int>(c.x), z = static_cast<int>(c.z);
            grow(x, z, x + 1, z + 1);
            sc4::cSC4Lot* lot = lots ? lots->GetLot(x, z, false) : nullptr;
            if (!lot) continue;
            std::int32_t r[4] = {0, 0, 0, 0};
            lot->GetBoundingRect(r);
            grow(r[0], r[1], r[2] + 1, r[3] + 1);
            rects.push_back({r[0], r[1], r[2] + 1, r[3] + 1});
        }
        sc4::DemolitionRegion region;
        if (minX > maxX) return true;
        // the region keeps the union's exclusive maxima as its inclusive maxima (one extra unmarked row and column)
        region.bounds = sc4::DemolitionCellRect{minX, minZ, maxX, maxZ};
        region.mask.assign(static_cast<std::size_t>(maxX - minX + 1), std::vector<bool>(static_cast<std::size_t>(maxZ - minZ + 1), false));
        std::uint32_t zoneMask = 0;
        for (const auto& r : rects) {
            for (int x = r[0]; x < r[2]; ++x) {
                for (int z = r[1]; z < r[3]; ++z) {
                    const int zone = NativeZoneTypeAt(x, z);
                    if (zone == 0) continue;
                    bool occupied = false;
                    ForCellNetworkOccupants(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), layerMask,
                                            [&occupied](sc4::cSC4NetworkOccupant*) { occupied = true; });
                    if (occupied) continue;
                    region.mask[static_cast<std::size_t>(x - minX)][static_cast<std::size_t>(z - minZ)] = true;
                    zoneMask |= 1u << (static_cast<unsigned>(zone) & 31u);
                }
            }
        }
        if (zoneMask & 0xfc00u) return false;   // zones 10..15 may not be cleared; cost untouched
        cost = 0;
        return native::DemolishRegion(commit, region, 1, 0x2001, false, &cost, nullptr, 0, 0, &g_byNetworks, demolished);
    }
    std::uint32_t PreviewTexture(std::uint32_t texture, std::uint8_t& rotation) override {
        sc4::cSC4NetworkManager* manager = CityNetworkManager();
        return manager ? manager->MapPreviewTexture(texture, rotation) : texture;
    }
    int CurrentViewLevel() override { return g_view ? static_cast<int>(g_view->GetCurrentViewLevel()) : 1; }
    // SL::spNeighborsSim: the neighbour-city connections a drag to the city edge makes
    bool HasNeighborsSimulator() override { return native::CityNeighborsSimulator() != nullptr; }
    const void* NeighborCityAcross(int x, int z) override {
        sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator();
        return neighbors ? static_cast<const void*>(neighbors->FindCityOnOtherSideOfConnection(x, z)) : nullptr;
    }
    bool NeighborConnectionAt(std::uint32_t type, int x, int z) override {
        sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator();
        return neighbors && neighbors->FindConnection(type, x, z) != nullptr;
    }
    void CreateNeighborConnection(std::uint32_t type, int x, int z, bool flag) override {
        if (sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator()) neighbors->CreateConnection(type, x, z, flag);
    }
    void DeleteNeighborConnection(std::uint32_t type, int x, int z) override {
        if (sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator()) neighbors->DeleteConnection(type, x, z);
    }
    // the language manager's GetLanguageUtility(0) -> GetLanguageRoadDrivingSide (non-zero = right-hand traffic)
    // A tunnel portal's other end (QI 0x8a4bd52b, GetOtherEndOccupant), one reference.
    sc4::cSC4NetworkOccupant* TunnelOtherEnd(sc4::cSC4NetworkOccupant* portal) override;
    // InsertTunnelPiece's terrain cut: cSTETerrain SetAltitude(index, height), then the redisplay of the touched vertices
    // bracketed by the texture-update accumulation.
    void StartTerrainTextureUpdates() override { if (sc4::cSTETerrain* t = Terrain()) t->StartAccumulatingTextureUpdates(); }
    void RedisplayTerrain(std::int32_t x0, std::int32_t z0, std::int32_t x1, std::int32_t z1) override {
        if (sc4::cSTETerrain* t = Terrain()) t->RedisplayTerrain(true, true, sc4::TerrainRect{x0, z0, x1, z1}, 6);
    }
    void StopTerrainTextureUpdates() override { if (sc4::cSTETerrain* t = Terrain()) t->StopAccumulatingTextureUpdates(); }
    bool RoadDrivingSideRight() override {
        cIGZLanguageManager* languages = RZ::LM();
        cIGZLanguageUtility* utility = languages ? languages->GetLanguageUtility(0) : nullptr;
        return utility == nullptr || static_cast<std::uint8_t>(utility->GetLanguageRoadDrivingSide()) != 0;
    }

};

class UIHost final : public sc4::INetworkToolUIHost {
public:
    void PlaySound(std::uint32_t id) override { PlayGameSound(id); }
    void StartTick(cIGZMessageTarget2* target) override { StartStepTick(target, 0xff); }   // its preview: the city's work
    void StopTick(cIGZMessageTarget2* target) override { StopStepTick(target); }
    // SL::ViewManager() vslot 0x10 / 0x14: the map view's PushView / PopView (the pipe tool's view 0xf0 is the pipe view).
    void EnterToolView(std::uint32_t view) override { SetToolDataView(view, true); }
    void LeaveToolView(std::uint32_t view) override { SetToolDataView(view, false); }
    // Windows cSC4NetworkToolUI::AbortPlacement 0x00645570: SL::TerrainView() slot 0x28 SetAutomaticCellCursorUpdateStatus (the
    // previous state back) and slot 0x24 ClearCurrentSelections; SL::spCity slots 0x1a8 / 0x1ac UIIncreaseLockCount /
    // UIDecreaseLockCount around a drag.
    bool SetCellCursorAutoUpdate(bool on) override { return g_terrainView && g_terrainView->SetAutomaticCellCursorUpdateStatus(on); }
    void ClearTerrainHighlight() override { if (g_terrainView) g_terrainView->ClearCurrentSelections(); }
    void BeginNetworkDrag() override { if (sc4::cSC4City* city = CurrentCity()) city->UIIncreaseLockCount(); }
    void EndNetworkDrag() override { if (sc4::cSC4City* city = CurrentCity()) city->UIDecreaseLockCount(); }
    std::int64_t Funds() override { sc4::cSC4BudgetSimulator* b = Budget(); return b ? b->GetTotalFunds() : 0; }
    bool SpendFunds(std::uint32_t cost) override { sc4::cSC4BudgetSimulator* b = Budget(); return b && b->WithdrawFunds(static_cast<std::int64_t>(cost)); }
    float CellSize() override { return 16.0f; }
    int CellCountX() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountX()) : 0; }
    int CellCountZ() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountZ()) : 0; }
    float SeaLevel() override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetSeaLevel() : 0.0f; }
    int ZoomLevel() override { int zoom = 0, rotation = 0; if (SC4ViewUtilities* v = ViewUtilities()) v->GetZoomAndRotation(zoom, rotation); return zoom; }
    bool IntersectViewportWithPlane(int x, int y, float altitude, float out[3]) override {
        SC4ViewUtilities* v = ViewUtilities();
        float origin[3], direction[3];
        if (!v || !v->ViewportPositionToRay(x, y, origin, direction) || direction[1] == 0.0f) return false;
        const float t = (altitude - origin[1]) / direction[1];
        out[0] = origin[0] + direction[0] * t;
        out[1] = altitude;
        out[2] = origin[2] + direction[2] * t;
        return true;
    }
    // cSC4NetworkToolUI::DoPlacement: SL::spNeighborsSim vslot 0x14 RequestCreateConnection(type, x, z, flag) asks the player
    bool ConfirmNeighborConnection(const sc4::NeighborConnectionInfo& info) override {
        sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator();
        return neighbors && neighbors->RequestCreateConnection(info.unknown8, static_cast<int>(info.x), static_cast<int>(info.z), info.unknownC != 0);
    }
    void FlushInputMessageQueue() override { sc4::GetGamePauseServices().flushInput(); }
    // The bridge chooser: SC4CreateWindowFromScript on the UI script group, its alignment, the bridge pictures (cSLBuffer)
    // and the screen colour format (ARGB8888).
    cIGZWin* CreateWindowFromScript(std::uint32_t instance, cIGZWin* parent, std::uint32_t id) override {
        return native::CreateWindowFromScript(cGZPersistResourceKey{0, 0x96a006b0, instance}, parent, id);
    }
    void AlignWindow(std::uint32_t windowId) override { nSC4UI::AlignWindowToWindow(windowId, 0xaaaa, 0, nullptr); }
    void SetButtonBitmap(cIGZWin* button, std::uint32_t group, std::uint32_t instance) override {
        gz::cIGZWinBtn* btn = nullptr;
        if (!button || !button->QueryInterface(gz::kGZIID_cIGZWinBtn, reinterpret_cast<void**>(&btn)) || !btn) return;
        if (cIGZBuffer* image = LoadBitmapResource(group, instance)) {
            btn->SetStyle(btn->GetStyle(), image, nullptr);
            image->Release();
        }
        btn->Release();
    }
    std::uint32_t NativeColor(cIGZWin*, std::uint8_t r, std::uint8_t g, std::uint8_t b) override {
        return 0xff000000u | (std::uint32_t(r) << 16) | (std::uint32_t(g) << 8) | b;
    }
};

class TerrainViewAdapter final : public sc4::INetworkInputToolTerrainView {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool GridShown() override { return DisplayGridShown(); }
};

class InputHost final : public sc4::INetworkInputToolHost {
public:
    sc4::cISC4View3DWin* View() override { return g_view; }
    // GetNetworkTool(type, true), a new tool each time: cSC4NetworkTool for the surface types, the pipe tool for type 4,
    // the power line tool (cSC4PowerLineTool, its own pole solver) for type 5, the subway tool for type 7.
    sc4::cISC4NetworkTool* CreateNetworkTool(std::uint32_t type) override {
        sc4::cSC4NetworkTool* tool = type == sc4::kPipeNetworkType ? static_cast<sc4::cSC4NetworkTool*>(new sc4::cSC4PipeTool())
                                   : type == sc4::kSubwayNetworkType ? static_cast<sc4::cSC4NetworkTool*>(new sc4::cSC4SubwayTool())
                                   : type == sc4::kNetworkPowerLine ? static_cast<sc4::cSC4NetworkTool*>(new sc4::cSC4PowerLineTool())
                                                                    : new sc4::cSC4NetworkTool(type);
        tool->AddRef();
        return tool;
    }
    cIGZMessageServer2* MessageServer() override { return SL::spMS2; }
    float CellSize() override { return 16.0f; }
    sc4::INetworkInputToolTerrainView* TerrainView() override { return &terrainView_; }
    int ViewRotation() override { int zoom = 0, rotation = 0; if (SC4ViewUtilities* v = ViewUtilities()) v->GetZoomAndRotation(zoom, rotation); return rotation; }

private:
    TerrainViewAdapter terrainView_;
};

ToolHost g_toolHost;
UIHost g_uiHost;
InputHost g_inputHost;

}  // namespace

// Where the tool runs: on the simulation thread (mod "simthread") the data view changes there, and its windows are told (cSC4WinMapView).
void SetToolDataView(std::uint32_t view, bool on) {
    sc4::cISC4ViewManager* manager = g_view ? g_view->DataViews() : nullptr;   // the map view
    if (!manager) return;
    if (on) manager->PushView(view);
    else manager->PopView(view);
}

void InstallNetworkTool(sc4::cSC4View3DWin& view, cISC4City* city) {
    g_view = &view;
    sc4::SetNetworkToolHost(&g_toolHost);
    // The tile rules (RUL files) the solver matches drags against, once.
    static bool rulesLoaded = false;
    if (!rulesLoaded) {
        rulesLoaded = true;
        sc4::SetTileRuleResourceLoader([](const cGZPersistResourceKey& key, std::string& out) {
            std::vector<std::uint8_t> bytes;
            if (!LoadResourceBytes(key.type, key.group, key.instance, bytes)) return false;
            out.assign(bytes.begin(), bytes.end());
            return true;
        });
        std::printf("network tool: %d tile rule files loaded\n", sc4::LoadNetworkTileEvaluators());
        sc4::cSC4NetworkTool::ReloadRules();   // the multitype rules need the loader too
    }
    sc4::SetNetworkToolUIHost(&g_uiHost);
    sc4::SetNetworkInputToolHost(&g_inputHost);
    sc4::SetNetworkPreviewHost(&g_previewHost);
}

void InstallVertexHtConstraintHost() {
    static VertexHtConstraintHost host;
    sc4::SetVertexHtConstraintHost(&host);
}

sc4::cSC4ViewInputControl* CreateNetworkTool(int type) {
    if (type < 0 || type >= 13) return nullptr;
    auto* tool = new sc4::cSC4ViewInputControlNetworkTool(static_cast<std::uint32_t>(type));
    tool->AddRef();
    return tool;
}

}  // namespace native

namespace native {
sc4::cSC4NetworkTool* NativeManagerNetworkTool(std::uint32_t type);   // NativeNetworkManager.cpp

// Kit verb `netpreview TYPE X1 Z1 X2 Z2 [tunnel]` / `netpreview clear`: the drag before the release (PlaceAllSegments without
// placing): the cell previews and the highlight of what the network would demolish stay up for a screenshot until
// `netpreview clear`. Prints the valid steps, the cost and the highlighted occupants.
void NativeNetworkPreview(const std::string& args) {
    static sc4::cSC4NetworkTool* held = nullptr;
    auto drop = [] {
        if (!held) return;
        held->ClearOccupantHighlights();
        held->ClearCellPreviews();
        held->Shutdown();
        held->Release();
        held = nullptr;
    };
    if (args.rfind("clear", 0) == 0) {
        drop();
        std::printf("netpreview: cleared\n");
        return;
    }
    std::uint32_t type = 0;
    int x1 = 0, z1 = 0, x2 = 0, z2 = 0;
    char word[8] = "";
    if (std::sscanf(args.c_str(), "%u %d %d %d %d %7s", &type, &x1, &z1, &x2, &z2, word) < 5 || type >= 13 || type == 4 ||
        type == sc4::kNetworkPowerLine || type == sc4::kNetworkSubway) {
        std::printf("netpreview: usage netpreview TYPE X1 Z1 X2 Z2 [tunnel] (a road-like type) | clear\n");
        return;
    }
    drop();
    held = new sc4::cSC4NetworkTool(type);
    held->AddRef();
    held->Init();
    if (std::strcmp(word, "tunnel") == 0 && !held->ChooseTunnel(true)) {
        std::printf("netpreview: refused, no tunnel for this tool\n");
        return drop();
    }
    held->Reset();
    held->SetAnchorPoints({sc4::SC4PointU{static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(z1)},
                           sc4::SC4PointU{static_cast<std::uint32_t>(x2), static_cast<std::uint32_t>(z2)}});
    held->PlaceAllSegments(false, true, false, type);
    std::printf("netpreview: type %u %d,%d..%d,%d failure %d highlighted %zu\n", type, x1, z1, x2, z2, held->GetFailureState() ? 1 : 0,
                held->HighlightedOccupants().size());
    if (held->TunnelDrag()) {
        sc4::tTunnelQuote quote;
        cRZString reason;
        held->GetFailureReasonString(reason);
        if (held->TunnelQuote(quote)) std::printf("netpreview: tunnel cost %d\n", quote.cost);
        else std::printf("netpreview: no tunnel, \"%s\"\n", reason.ToChar());
    }
    for (sc4::cISC4Occupant* occupant : held->HighlightedOccupants()) {
        float p[3] = {0, 0, 0};
        occupant->GetPosition(p);
        std::printf("netpreview:   %08x at %.0f,%.0f highlight %u\n", occupant->GetType(), p[0], p[2], occupant->GetHighlight());
    }
}

// Kit verb `netline TYPE X1 Z1 X2 Z2 [lane|tunnel]` (lane: the tool's next road variant, as Tab gives it; tunnel: Tab's
// tunnel, unpaid): a tool of TYPE made as the drag's view input control makes its own (InputHost
// CreateNetworkTool + Init; the network manager's shared tool re-solves the demolished pieces of a placement, so it may not
// be the one placing) lays a line as the drag's release does (cSC4NetworkToolUI::DoPlacement): a dry run with neighbour
// connections on, the possible connection, then the placement with the connection. The player's confirmation dialog is
// skipped (kits have no input); the neighbour connections of the city are counted before and after.
void NativeLayNetworkLine(std::uint32_t type, int x1, int z1, int x2, int z2, const std::string& word) {
    if (type >= 13) {
        std::printf("netline: no network type %u\n", type);
        return;
    }
    // The pipe, power line and subway tools stay the network manager's own (their drags have no other tool here).
    const bool own = type != 4 && type != sc4::kNetworkPowerLine && type != sc4::kNetworkSubway;
    sc4::cSC4NetworkTool* tool = own ? new sc4::cSC4NetworkTool(type) : NativeManagerNetworkTool(type);
    if (!tool) {
        std::printf("netline: the network manager has no tool of type %u\n", type);
        return;
    }
    if (own) {
        tool->AddRef();
        tool->Init();
    }
    if (word == "lane" && !(own && tool->NextRoadVariant())) std::printf("netline: refused, no road variant for this tool\n");
    if (word == "tunnel" && !(own && tool->ChooseTunnel(true))) {   // nothing is laid: a road in its place would not be asked for
        std::printf("netline: refused, no tunnel for this tool\n");
        if (own) {
            tool->Shutdown();
            tool->Release();
        }
        return;
    }
    sc4::cSC4NeighborsSimulator* neighbors = CityNeighborsSimulator();
    auto count = [&] {
        sc4::ConnectionList list;
        if (neighbors) neighbors->GetAllConnections(list);
        return static_cast<int>(list.size());
    };
    const int before = count();
    const std::vector<sc4::SC4PointU> anchors = {sc4::SC4PointU{static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(z1)},
                                                 sc4::SC4PointU{static_cast<std::uint32_t>(x2), static_cast<std::uint32_t>(z2)}};
    tool->Reset();
    tool->SetAnchorPoints(anchors);
    tool->PlaceAllSegments(false, true, true, type);
    sc4::NeighborConnectionInfo info;
    const bool possible = tool->GetPossibleNeighborConnection(info) && !tool->GetFailureState();
    sc4::tTunnelQuote quote;
    const bool quoted = tool->TunnelQuote(quote);
    tool->Reset();
    tool->SetAnchorPoints(anchors);
    tool->PlaceAllSegments(true, true, possible, type);
    const bool failed = tool->GetFailureState();
    if (failed) {
        cRZString reason;
        tool->GetFailureReasonString(reason);
        std::printf("netline: failure reason \"%s\"\n", reason.ToChar());
    }
    if (quoted) std::printf("netline: tunnel %u,%u -> %u,%u cost %d, pair %s\n", quote.start & 0xffff, quote.start >> 16, quote.end & 0xffff,
                            quote.end >> 16, quote.cost, tool->TunnelStands(quote) ? "stands" : "MISSING");
    for (const sc4::tBridge& bridge : tool->Bridges()) {
        cRZString name;
        tool->GetBridgeName(name, bridge.bridgeType);
        std::printf("netline: bridge %d \"%s\" steps %d..%d, deck %.2f (reference %.2f), %zu pieces\n", bridge.bridgeType, name.ToChar(),
                    bridge.startStep, bridge.endStep, bridge.elevation, bridge.referenceAltitude, bridge.pieces.size());
    }
    tool->ClearCellPreviews();
    // DoPlacement asks about the crossings the placement left (the dialogs take their default answer in a kit).
    tool->QueryUserForPotentialIntersections();
    for (const sc4::tIntersection& intersection : tool->Intersections())
        std::printf("netline: intersection rule %08x at %d,%d steps %d (%d..%d)\n", intersection.ruleId, intersection.x, intersection.z,
                    intersection.step, intersection.stepA, intersection.stepB);
    tool->Reset();
    sc4::cSC4PowerLineTool::DezonePendingPoleCells();   // the network tool input control's mouse up after the release (SC4SIM.dll)
    std::printf("netline %u %d,%d -> %d,%d: neighbor connection %s", type, x1, z1, x2, z2, possible ? "possible" : "none");
    if (possible) std::printf(" (type %u at %d,%d side %u)", info.unknown8, static_cast<int>(info.x), static_cast<int>(info.z), info.unknownC);
    std::printf(", failure %d, city connections %d -> %d\n", failed ? 1 : 0, before, count());
    if (neighbors && possible) {
        sc4::cISC4NeighborConnection* made = neighbors->FindConnection(info.unknown8, static_cast<int>(info.x), static_cast<int>(info.z));
        std::printf("netline: connection at %d,%d %s\n", static_cast<int>(info.x), static_cast<int>(info.z), made ? "made" : "MISSING");
    }
    if (own) {
        tool->Shutdown();
        tool->Release();
    }
}
// Kit verb `bridges`: a water map of the rectangle (the whole city when no rectangle is given; one character per block of
// cells so a row stays within 64 characters: '~' = a cell with water in the block) and every bridge piece in the city.
void NativeBridgeReport(int x0, int z0, int x1, int z1) {
    sc4::cSTETerrain* terrain = Terrain();
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!terrain || !occupants) {
        std::printf("bridges: no city\n");
        return;
    }
    const int w = static_cast<int>(terrain->CellCountX()), h = static_cast<int>(terrain->CellCountZ());
    if (x0 < 0 || z0 < 0 || x1 < 0 || z1 < 0) {
        x0 = 0;
        z0 = 0;
        x1 = w - 1;
        z1 = h - 1;
    }
    x1 = std::min(x1, w - 1);
    z1 = std::min(z1, h - 1);
    const int block = std::max(1, (std::max(x1 - x0, z1 - z0) + 64) / 64);
    std::printf("bridges: water map x %d..%d z %d..%d, %d cell(s) per character (rows = z, columns = x)\n", x0, x1, z0, z1, block);
    for (int z = z0; z <= z1; z += block) {
        std::string row;
        for (int x = x0; x <= x1; x += block) {
            bool water = false;
            for (int dz = 0; dz < block && !water; ++dz)
                for (int dx = 0; dx < block && !water; ++dx)
                    if (x + dx <= x1 && z + dz <= z1)
                        water = terrain->CellHasWater(static_cast<std::uint32_t>(x + dx), static_cast<std::uint32_t>(z + dz));
            row += water ? '~' : '.';
        }
        std::printf("bridges: z %3d %s\n", z, row.c_str());
    }
    const int a[2] = {0, 0}, b[2] = {w - 1, h - 1};
    sc4::OccupantList list;
    int count = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, a, b, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* piece = dynamic_cast<sc4::cSC4NetworkBridgeOccupant*>(occupant);
            if (!piece) continue;
            ++count;
            std::uint32_t cx = 0, cz = 0;
            piece->GetOccupiedCell(cx, cz);
            float position[3] = {0, 0, 0};
            piece->GetPosition(position);
            // The added parts (support columns, suspension wires, cables) by texture.
            std::map<std::uint32_t, int> parts;
            for (const sc4::SC4AddOnPart& part : piece->AddOnParts()) ++parts[part.id];
            std::string partText;
            for (const auto& [texture, n] : parts) {
                char item[32];
                std::snprintf(item, sizeof item, " %08x x%d", texture, n);
                partText += item;
            }
            std::printf("bridges: piece at %u,%u model %08x rotation %u flags %08x position y %.2f model offset y %.2f water %.2f %s\n", cx, cz,
                        piece->PieceId(), piece->GetRotation(), piece->GetNetworkFlag(), position[1], piece->ModelOffset().y,
                        terrain->GetMaxSurfaceLevel(cx, cz), piece->IsUsable() ? "usable" : "not usable");
            if (!partText.empty()) std::printf("bridges:   parts%s\n", partText.c_str());
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("bridges: %d bridge piece(s)\n", count);
}
}  // namespace native

namespace native {
// Kit instrument: every vertex of the rectangle rises by `rise`, then the terrain redisplays the cells with `reason` (the
// 0x278e6003 message's data4, as a terrain tool's stroke posts it).
void NativeTerrainEdit(int x0, int z0, int x1, int z1, float rise, std::uint32_t reason) {
    sc4::cSTETerrain* t = Terrain();
    if (!t) {
        std::printf("terrainedit: no terrain\n");
        return;
    }
    const std::int32_t stride = static_cast<std::int32_t>(t->VertexCountX());
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) t->SetAltitude(z * stride + x, t->GetAltitudeAtVertex(x, z) + rise);
    t->RedisplayTerrain(true, true, sc4::TerrainRect{x0, z0, x1, z1}, static_cast<std::int32_t>(reason));
    std::printf("terrainedit %d,%d..%d,%d rise %.2f reason %u\n", x0, z0, x1, z1, rise, reason);
}

void NativeTerrainHeightsReport(int x0, int z0, int x1, int z1) {
    sc4::cSTETerrain* t = Terrain();
    if (!t) {
        std::printf("terrainheights: no terrain\n");
        return;
    }
    std::printf("terrainheights %d,%d..%d,%d\n", x0, z0, x1, z1);
    for (int z = z0; z <= z1; ++z) {
        std::printf("  z=%3d:", z);
        for (int x = x0; x <= x1; ++x) std::printf(" %7.2f", t->GetAltitudeAtVertex(x, z));
        std::printf("\n");
    }
    // The network pieces on the cells of the rectangle: their four corner heights (vertex order (x,z) (x,z+1) (x+1,z+1) (x+1,z)).
    for (int z = z0; z < z1; ++z) {
        for (int x = x0; x < x1; ++x) {
            ForCellNetworkOccupants(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), 0x1fffu, [x, z](sc4::cSC4NetworkOccupant* network) {
                float h[4] = {};
                network->GetVertexHeights(h);
                std::printf("  piece %d,%d %08x corners %.2f %.2f %.2f %.2f\n", x, z, network->PieceId(), h[0], h[1], h[2], h[3]);
            });
        }
    }
}
}  // namespace native

#include "sc4/NetworkTunnelOccupant.h"
#include "sc4/PathInfo.h"

namespace native {

// Kit verb `tunnelparams TYPE`: the tunnel rules of a network type as its placement exemplar gives them (the trigger and
// end slopes, the portal exemplars, their rotations and clearances).
void NativeTunnelParams(std::uint32_t type) {
    const sc4::INetworkTypeInfo* info = g_toolHost.NetworkTypeInfo(type);
    if (!info) {
        std::printf("tunnelparams: no type %u\n", type);
        return;
    }
    const sc4::cSC4NetworkPlacementParams& p = info->PlacementParams();
    float endSlope = 0.0f;
    std::memcpy(&endSlope, &p.unknown1c, sizeof endSlope);
    std::printf("tunnelparams %u: trigger slope %.2f deg (rise per cell %.3f), end slope %.2f deg, %zu portal exemplars:", type,
                p.maxSlope * 57.29578f, std::tan(p.maxSlope) * 16.0f, endSlope * 57.29578f, p.list60.size());
    for (std::size_t i = 0; i < p.list60.size(); ++i)
        std::printf(" %08x(rot %u, clearance %.2f)", p.list60[i], i < p.list78.size() ? p.list78[i] : 0u, i < p.list90.size() ? p.list90[i] : 0.0f);
    std::printf("\n");
}

// Kit verb `heights X1 Z1 X2 Z2`: the terrain corner heights of the cells along a straight row or column.
void NativeTerrainLine(int x1, int z1, int x2, int z2) {
    sc4::cSTETerrain* terrain = Terrain();
    if (!terrain) return;
    const int dx = x2 > x1 ? 1 : (x2 < x1 ? -1 : 0), dz = z2 > z1 ? 1 : (z2 < z1 ? -1 : 0);
    std::printf("heights %d,%d -> %d,%d:", x1, z1, x2, z2);
    for (int x = x1, z = z1;; x += dx, z += dz) {
        float c[4];
        terrain->GetCellCornerAltitudes(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), c);
        std::printf(" %d,%d=%.1f", x, z, (c[0] + c[1] + c[2] + c[3]) * 0.25f);
        if ((x == x2 && z == z2) || (dx == 0 && dz == 0)) break;
    }
    std::printf("\n");
}

// Kit verb `cellscreen X Z`: the viewport point of a cell's center at its mean terrain height under the current camera
// (read only), to drive the same cells in another build by mouse.
void NativeCellScreen(int x, int z) {
    sc4::cSTETerrain* terrain = Terrain();
    sc4::cSC43DRender* render = CityRenderer();
    SC4ViewUtilities* view = render ? render->GetViewUtilities() : nullptr;
    if (!terrain || !view) {
        std::printf("cellscreen: no city view\n");
        return;
    }
    float c[4];
    terrain->GetCellCornerAltitudes(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), c);
    float point[3] = {x * 16.0f + 8.0f, (c[0] + c[1] + c[2] + c[3]) * 0.25f, z * 16.0f + 8.0f};
    view->ProjectPointToViewportCoordinates2D(point);
    std::printf("cellscreen %d,%d: %.1f,%.1f\n", x, z, point[0], point[1]);
}

// Kit verb `tunnels`: every tunnel portal occupant of the city: its cell, network flags, portal model, the portal at the
// other end, and its paths (how many end at the other portal's first path points, as MakeTunnelPaths links them).
void NativeTunnelReport() {
    sc4::cISC4OccupantManager* occupants = Occupants();
    sc4::cSTETerrain* terrain = Terrain();
    if (!occupants || !terrain) {
        std::printf("tunnels: no city\n");
        return;
    }
    const int cell0[2] = {0, 0};
    const int cell1[2] = {static_cast<int>(terrain->CellCountX()) - 1, static_cast<int>(terrain->CellCountZ()) - 1};
    sc4::OccupantList list;
    int count = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* tunnel = dynamic_cast<sc4::cSC4NetworkTunnelOccupant*>(occupant);
            if (!tunnel) continue;
            ++count;
            std::uint32_t x = 0, z = 0;
            tunnel->GetOccupiedCell(x, z);
            std::uint32_t ox = 0, oz = 0;
            sc4::cSC4NetworkOccupant* other = tunnel->GetOtherEndOccupant();
            if (other) other->GetOccupiedCell(ox, oz);
            s3d::cIS3DModelInstance* model = tunnel->PreBuiltModel();
            int paths = 0, linked = 0;
            sc4::cISC4PathInfo* own = tunnel->GetPathInfo();
            sc4::cISC4PathInfo* far = other ? other->GetPathInfo() : nullptr;
            if (own && own->GetPathMap()) {
                for (const auto& [key, path] : *own->GetPathMap()) {
                    ++paths;
                    if (!far || path.points.empty()) continue;
                    const sc4::tPath* match = far->GetPath(key, nullptr);
                    if (!match || match->points.empty()) continue;
                    const cS3DVector3& a = path.points.back();
                    const cS3DVector3& b = match->points.front();
                    if (a.x == b.x && a.y == b.y && a.z == b.z) ++linked;
                }
            }
            float corners[4];
            terrain->GetCellCornerAltitudes(x, z, corners);
            std::printf("tunnel portal %d,%d flags %08x rot %u model %s, other end %s %u,%u, paths %d (%d lead into the other portal), terrain %.1f %.1f %.1f %.1f\n",
                        x, z, tunnel->GetNetworkFlag(), tunnel->GetRotation(), model ? "yes" : "none",
                        other ? "at" : "NONE", ox, oz, paths, linked, corners[0], corners[1], corners[2], corners[3]);
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("tunnels: %d portals\n", count);
}

}  // namespace native

namespace native {
namespace {
sc4::cSC4NetworkOccupant* ToolHost::TunnelOtherEnd(sc4::cSC4NetworkOccupant* portal) {
    auto* tunnel = portal ? dynamic_cast<sc4::cSC4NetworkTunnelOccupant*>(portal) : nullptr;
    sc4::cSC4NetworkOccupant* other = tunnel ? tunnel->GetOtherEndOccupant() : nullptr;
    if (other) other->AddRef();
    return other;
}
}  // namespace
}  // namespace native

namespace native {
// Kit verb `oneway X0 Z0 X1 Z1` (read-only): every network piece on the cells of the rectangle with its piece id,
// rotation/flip, its edge configuration for the one-way road type (10) and its one-way directions (the 0x4835c6aa
// property: two bits per edge, edge 0 = -x, 1 = -z, 2 = +x, 3 = +z), then a map of the rectangle ('.' no piece,
// 'o' a piece without directions, else the hex digit of the edges that carry a direction).
void NativeOneWayReport(int x0, int z0, int x1, int z1) {
    if (x1 < x0) std::swap(x0, x1);
    if (z1 < z0) std::swap(z0, z1);
    std::printf("oneway: cells x %d..%d z %d..%d\n", x0, x1, z0, z1);
    std::vector<std::string> rows;
    for (int z = z0; z <= z1; ++z) {
        std::string row;
        for (int x = x0; x <= x1; ++x) {
            char mark = '.';
            ForCellNetworkOccupants(static_cast<std::uint32_t>(x), static_cast<std::uint32_t>(z), 0x1fffu, [&](sc4::cSC4NetworkOccupant* network) {
                const std::uint8_t directions = network->GetOneWayDirections();
                std::printf("oneway: piece %d,%d %08x rotation/flip %02x types %04x edges10 %08x directions %02x [%u %u %u %u]\n", x, z,
                            network->PieceId(), network->GetRotationAndFlip(), network->GetNetworkFlag() & 0x1fffu,
                            network->GetEdgeTypesFlag(10), directions, directions & 3u, (directions >> 2) & 3u, (directions >> 4) & 3u,
                            (directions >> 6) & 3u);
                int set = 0;
                for (int e = 0; e < 4; ++e)
                    if ((directions >> (e * 2)) & 3u) set |= 1 << e;
                mark = set ? "0123456789abcdef"[set] : 'o';
            });
            row += mark;
        }
        rows.push_back(row);
    }
    for (std::size_t i = 0; i < rows.size(); ++i) std::printf("oneway: z %3d %s\n", z0 + static_cast<int>(i), rows[i].c_str());
}
}  // namespace native

// =====================================================================================================// the pre-built intersection tool ("puzzle pieces")
// ============================================================================================================

#include "app/NativeWinMgr.h"
#include "sc4/NetworkOccupantWithPreBuiltModel.h"
#include "sc4/ViewInputControlNetworkIntxTool.h"

namespace native {
namespace {

class IntxHost final : public sc4::INetworkIntxToolHost {
public:
    sc4::cISC4View3DWin* View() override { return g_view; }
    float CellSize() override { return 16.0f; }
    sc4::INetworkInputToolTerrainView* TerrainView() override { return &terrainView_; }
    int TerrainCellsX() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountX()) : 0; }
    int TerrainCellsZ() override { sc4::cSTETerrain* t = Terrain(); return t ? static_cast<int>(t->CellCountZ()) : 0; }
    float TerrainAltitude(float x, float z) override { sc4::cSTETerrain* t = Terrain(); return t ? t->GetAltitude(x, z) : 0.0f; }
    std::uint32_t CityCellsX() override { return static_cast<std::uint32_t>(TerrainCellsX()); }
    std::uint32_t CityCellsZ() override { return static_cast<std::uint32_t>(TerrainCellsZ()); }
    sc4::cSC4NetworkTool* HighwayTool() override { return NativeManagerNetworkTool(sc4::kNetworkHighway); }
    std::int64_t Funds() override { sc4::cSC4BudgetSimulator* b = Budget(); return b ? b->GetTotalFunds() : 0; }
    void SpendFunds(std::int64_t amount) override { if (sc4::cSC4BudgetSimulator* b = Budget()) b->WithdrawFunds(amount); }
    void PlaySound(std::uint32_t id) override { PlayGameSound(id); }
    bool LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) override { return LoadLocalizedString(group, instance, out); }
    bool CursorPosition(int& x, int& y) override {
        WinMgr* manager = ActiveWinMgr();
        cIGZWin* window = g_view ? g_view->AsIGZWin() : nullptr;
        if (!manager || !window) return false;
        manager->GetCursorPos(window, x, y);
        return true;
    }
    void FlushInputMessageQueue() override { sc4::GetGamePauseServices().flushInput(); }

private:
    class TerrainView final : public sc4::INetworkInputToolTerrainView {
    public:
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 2; }
        std::uint32_t Release() override { return 1; }
        bool GridShown() override { return DisplayGridShown(); }
    } terrainView_;
};

IntxHost g_intxHost;

// The network occupants of the cells, one line each.
void PrintCellPieces(const char* verb, int x0, int z0, int x1, int z1) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!occupants) return;
    const int cell0[2] = {x0, z0}, cell1[2] = {x1, z1};
    sc4::OccupantList list;
    if (!occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) return;
    for (sc4::cISC4Occupant* occupant : list) {
        auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        if (!network) continue;
        std::uint32_t x = 0, z = 0;
        network->GetOccupiedCell(x, z);
        auto* prebuilt = dynamic_cast<sc4::cSC4NetworkOccupantWithPreBuiltModel*>(network);
        int ox = -1, oz = -1;
        const bool origin = network->GetComplexPieceOrigin(ox, oz);
        std::printf("%s: piece %u,%u %s id %08x rot %02x flags %08x origin %s%d,%d model %s path %08x\n", verb, x, z,
                    prebuilt ? "prebuilt" : "plain", network->PieceId(), network->GetRotationAndFlip(), network->GetNetworkFlag(),
                    origin ? "" : "(none) ", ox, oz, prebuilt && prebuilt->PreBuiltModel() ? "yes" : "none", network->GetPathIDOverride());
    }
    occupants->ReleaseOccupantList(list);
}

}  // namespace

sc4::cSC4ViewInputControl* CreateNetworkIntxTool(std::uint32_t ruleId) {
    sc4::SetNetworkIntxToolHost(&g_intxHost);
    auto* tool = new sc4::cSC4ViewInputControlNetworkIntxTool(ruleId);
    tool->AddRef();
    return tool;
}

// Kit verb `puzzles [ID]` (read-only): the intersection rules (or one), their rings and what they take.
void NativePuzzleReport(std::uint32_t only) {
    const auto& rules = sc4::cSC4NetworkTool::IntersectionRules();
    std::vector<std::uint32_t> ids;
    for (const auto& entry : rules) ids.push_back(entry.first);
    std::sort(ids.begin(), ids.end());
    int autoPlace = 0;
    for (std::uint32_t id : ids) {
        const sc4::nSC4Networks::cIntRule& rule = rules.at(id);
        if (rule.autoPlace) ++autoPlace;
        if (only != 0 && id != only) continue;
        std::printf("puzzle rule %04x: rotation %04x<>%04x type %04x<>%04x origin type %d mask %04x cells %zu new %zu checks %zu pieces %zu "
                    "tile base %08x path base %08x handle %d,%d bounds %d..%d x %d..%d cost %d place %08x convert %08x auto %d effect \"%s\"\n",
                    id, rule.rotationPrev, rule.rotationNext, rule.typePrev, rule.typeNext, rule.GetTypeAtOrigin(), rule.typeMask,
                    rule.occupiedCells.size(), rule.newCells.size(), rule.checkCells.size(), rule.pieces.size(), rule.autoTileBase,
                    rule.autoPathBase, rule.handleX, rule.handleZ, rule.minX, rule.maxX, rule.minZ, rule.maxZ, rule.cost, rule.placeQueryId,
                    rule.convertQueryId, rule.autoPlace ? 1 : 0, rule.previewEffect.c_str());
    }
    std::printf("puzzles: %zu rules, %d auto-placed\n", rules.size(), autoPlace);
}

// Kit verb `puzzle ID X Z ROT`: the intersection tool of catalog item 0x6a47<ID> (as the view's catalog makes it) steps its
// rotation ring ROT times (End), takes cell X,Z as the cursor's cell (the move's own search and dry run) and is clicked (its
// own placement and payment). No input reaches the window. The cells of the placed rule are listed afterwards.
void NativePlacePuzzle(std::uint32_t id, int x, int z, int rotation) {
    sc4::cSC4BudgetSimulator* budget = Budget();
    const std::int64_t before = budget ? budget->GetTotalFunds() : 0;
    if (!g_view) {
        std::printf("puzzle: no city view\n");
        return;
    }
    // The catalog item 0x6a47<ID> as a click on it in the highway catalog invokes it: the view stacks the tool it gets from
    // its host's CreateNetworkIntxTool as the current input control.
    g_view->InvokeCatalogItemCommand(0x4a2b2467u, 0x6a470000u | (id & 0xffffu), true);
    auto* tool = dynamic_cast<sc4::cSC4ViewInputControlNetworkIntxTool*>(g_view->GetCurrentViewInputControl());
    if (!tool) {
        std::printf("puzzle: the catalog item did not make the intersection tool current\n");
        return;
    }
    tool->AddRef();
    for (int i = 0; i < rotation; ++i) tool->StepRotationRing(true);
    const std::uint32_t asked = tool->RuleId();
    const bool fits = tool->UpdatePlacement(x, z);
    std::printf("puzzle %04x (rotation %d -> rule %04x) at %d,%d: %s, rule %04x anchor %d,%d cost %lld, text \"%s\", preview \"%s\"\n", id,
                rotation, asked, x, z, fits ? "fits" : "does not fit", tool->RuleId(), tool->AnchorX(), tool->AnchorZ(),
                static_cast<long long>(tool->Cost()), tool->CursorText().c_str(), tool->PreviewEffectName().c_str());
    const std::uint32_t placedId = tool->RuleId();
    const int ax = tool->AnchorX(), az = tool->AnchorZ();
    tool->PlaceOrRefuse();
    const sc4::nSC4Networks::cIntRule* rule = sc4::cSC4NetworkTool::GetIntersectionRule(placedId);
    if (fits && rule) {
        std::printf("puzzle: placed rule %04x at %d,%d, funds %lld -> %lld\n", placedId, ax, az, static_cast<long long>(before),
                    static_cast<long long>(budget ? budget->GetTotalFunds() : 0));
        PrintCellPieces("puzzle", ax + rule->minX - 1, az + rule->minZ - 1, ax + rule->maxX + 1, az + rule->maxZ + 1);
    }
    tool->EndInput();                                                          // as Escape ends it
    tool->Release();
}

// Kit verb `intxpieces` (read-only): every network piece of the city marked as part of a pre-built intersection (0x100000).
// The line ends of the city: every network piece with exactly one neighbor piece of its own type, with its edge flags for that type
// (how a dragged line's last cell is encoded). Up to `limit` lines (read-only).
// Every network piece on a cell rectangle: cell, flags, piece, rotation and the edges of each of its types (read-only).
void NativeNetworkCellReport(int x0, int z0, int x1, int z1) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!occupants) {
        std::printf("netcells: no city\n");
        return;
    }
    const int a[2] = {x0, z0}, b[2] = {x1, z1};
    sc4::OccupantList list;
    int count = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, a, b, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
            if (!network) continue;
            ++count;
            std::uint32_t x = 0, z = 0;
            network->GetOccupiedCell(x, z);
            std::printf("netcell %u,%u flags %08x piece %08x rot %02x", x, z, network->GetNetworkFlag(), network->PieceId(), network->GetRotationAndFlip());
            for (std::uint32_t type = 0; type < 13; ++type)
                if (network->IsOfType(type)) std::printf(" t%u=%08x", type, network->GetEdgeTypesFlag(static_cast<std::uint8_t>(type)));
            std::uint32_t ea = 0, eb = 0;
            if (network->GetConnectionNodeEdgeTypes(ea, eb)) std::printf(" node %08x/%08x", ea, eb);
            if (const int mark = network->RoadVariantMark()) std::printf(" variant %02x", mark);
            float lo[3] = {}, hi[3] = {};
            occupant->GetBoundingBox(lo, hi);
            std::printf(" box %.0f,%.0f,%.0f..%.0f,%.0f,%.0f", lo[0], lo[1], lo[2], hi[0], hi[1], hi[2]);
            std::printf("\n");
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("netcells: %d pieces\n", count);
}

void NativeNetworkEndReport(int limit) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    sc4::cSTETerrain* terrain = Terrain();
    if (!occupants || !terrain) {
        std::printf("netends: no city\n");
        return;
    }
    const int cell0[2] = {0, 0};
    const int cell1[2] = {static_cast<int>(terrain->CellCountX()) - 1, static_cast<int>(terrain->CellCountZ()) - 1};
    sc4::OccupantList list;
    if (!occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) return;
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<sc4::cSC4NetworkOccupant*>> byCell;
    for (sc4::cISC4Occupant* occupant : list)
        if (auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant)) {
            std::uint32_t x = 0, z = 0;
            network->GetOccupiedCell(x, z);
            byCell[{x, z}].push_back(network);
        }
    static constexpr int kStep[4][2] = {{-1, 0}, {0, -1}, {1, 0}, {0, 1}};
    int shown = 0;
    for (const auto& [cell, pieces] : byCell) {
        for (sc4::cSC4NetworkOccupant* network : pieces) {
            for (std::uint32_t type = 0; type < 13; ++type) {
                if (!network->IsOfType(type)) continue;
                int neighbors = 0;
                for (const auto& step : kStep) {
                    auto it = byCell.find({cell.first + step[0], cell.second + step[1]});
                    if (it == byCell.end()) continue;
                    for (sc4::cSC4NetworkOccupant* other : it->second) if (other->IsOfType(type)) { ++neighbors; break; }
                }
                if (neighbors != 1 || shown >= limit) continue;
                ++shown;
                std::printf("netend %u,%u type %u piece %08x rot %02x flags %08x edges %08x\n", cell.first, cell.second, type, network->PieceId(),
                            network->GetRotationAndFlip(), network->GetNetworkFlag(), network->GetEdgeTypesFlag(static_cast<std::uint8_t>(type)));
            }
        }
    }
    occupants->ReleaseOccupantList(list);
    std::printf("netends: %d shown\n", shown);
}

void NativeIntersectionPieceReport() {
    sc4::cISC4OccupantManager* occupants = Occupants();
    sc4::cSTETerrain* terrain = Terrain();
    if (!occupants || !terrain) {
        std::printf("intxpieces: no city\n");
        return;
    }
    const int cell0[2] = {0, 0};
    const int cell1[2] = {static_cast<int>(terrain->CellCountX()) - 1, static_cast<int>(terrain->CellCountZ()) - 1};
    sc4::OccupantList list;
    int count = 0, prebuilt = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* network = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
            if (!network || !network->HasNetworkFlag(0x100000)) continue;
            ++count;
            auto* model = dynamic_cast<sc4::cSC4NetworkOccupantWithPreBuiltModel*>(network);
            if (model) ++prebuilt;
            std::uint32_t x = 0, z = 0;
            network->GetOccupiedCell(x, z);
            int ox = -1, oz = -1;
            network->GetComplexPieceOrigin(ox, oz);
            std::printf("intxpiece %u,%u %s id %08x rot %02x flags %08x origin %d,%d model %s\n", x, z, model ? "prebuilt" : "plain",
                        network->PieceId(), network->GetRotationAndFlip(), network->GetNetworkFlag(), ox, oz,
                        model && model->PreBuiltModel() ? "yes" : "none");
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("intxpieces: %d intersection pieces (%d pre-built)\n", count, prebuilt);
}

// Kit verb `bridgechoose TYPE X1 Z1 X2 Z2 [ROW]`: the network tool UI's drag from cell 1 to cell 2 as the mouse would make it
// (BeginDrag / DragTo are what OnMouseDownL / OnMouseMove do once the cell under the mouse is picked), then its mouse-up, which
// opens the bridge chooser when the drag crosses water. Prints the chooser's rows, then the chosen row's button and the Place
// button send the chooser window their command messages (what their activation sends), and the bridge is built.
// Without a ROW the chooser stays open (for a picture) until the next `bridgechoose`.
sc4::cSC4NetworkTool* g_chooserTool = nullptr;
sc4::cSC4NetworkToolUI* g_chooserUi = nullptr;

void NativeBridgeChooser(std::uint32_t type, int x1, int z1, int x2, int z2, int row) {
    if (g_chooserUi) {
        g_chooserUi->Shutdown();
        g_chooserUi->Release();
        g_chooserTool->Shutdown();
        g_chooserTool->Release();
        g_chooserUi = nullptr;
        g_chooserTool = nullptr;
    }
    if (!g_view || type >= 13) {
        std::printf("bridgechoose: no city view or no network type %u\n", type);
        return;
    }
    auto* tool = new sc4::cSC4NetworkTool(type);
    tool->AddRef();
    tool->Init();
    sc4::cISC4NetworkToolUI* raw = nullptr;
    if (!tool->GetUITool(&raw) || !raw) {
        std::printf("bridgechoose: no UI tool\n");
        tool->Shutdown();
        tool->Release();
        return;
    }
    auto* ui = static_cast<sc4::cSC4NetworkToolUI*>(raw);
    ui->AttachToView(g_view);
    ui->BeginDrag(sc4::SC4PointU{static_cast<std::uint32_t>(x1), static_cast<std::uint32_t>(z1)});
    ui->DragTo(sc4::SC4PointU{static_cast<std::uint32_t>(x2), static_cast<std::uint32_t>(z2)});
    ui->OnMouseUpL(0, 0, 0);
    cIGZWin* chooser = ui->BridgeChooser();
    std::printf("bridgechoose %u %d,%d -> %d,%d: chooser %s, %zu row(s)\n", type, x1, z1, x2, z2, chooser ? "open" : "not open",
                ui->BridgeEntries().size());
    if (!chooser && tool->GetFailureState()) {
        cRZString reason;
        tool->GetFailureReasonString(reason);
        std::printf("bridgechoose: failure reason \"%s\"\n", reason.ToChar());
    }
    if (chooser) {
        for (std::size_t i = 0; i < ui->BridgeEntries().size(); ++i) {
            const sc4::cSC4NetworkToolUI::BridgeEntry& entry = ui->BridgeEntries()[i];
            cRZString name;
            tool->GetBridgeName(name, entry.bridge);
            cIGZWin* button = chooser->GetChildWindowFromIDRecursive(0xa1000u + static_cast<std::uint32_t>(i));
            // the row holding the button (id 0xa0000) and its cost text
            cIGZWin* rowWin = button ? button->GetParentWin() : nullptr;
            while (rowWin && rowWin->GetID() != 0xa0000u) rowWin = rowWin->GetParentWin();
            cIGZWin* cost = rowWin ? rowWin->GetChildWindowFromIDRecursive(0xa0003) : nullptr;
            const cRZRect area = button ? button->GetAreaAbsolute() : cRZRect{};
            std::printf("bridgechoose: row %zu bridge %d \"%s\" reference altitude %.2f, button %s at %d,%d..%d,%d, cost \"%s\"\n", i,
                        entry.bridge, name.ToChar(), entry.altitude, button ? "present" : "MISSING", area.left, area.top, area.right,
                        area.bottom, cost ? cRZString(cost->GetCaption()).ToChar() : "?");
        }
        if (row >= 0) {
            cGZMessage choose;
            choose.type = kGZMsgCommand;
            choose.param1 = 0x287259f6;
            choose.param2 = 0xa1000u + static_cast<std::uint32_t>(row);
            chooser->DoMessage(choose);
            cRZString name;
            tool->GetBridgeName(name, ui->PreferredBridge());
            std::printf("bridgechoose: chose row %d -> preferred bridge %d \"%s\"\n", row, ui->PreferredBridge(), name.ToChar());
            cGZMessage place;
            place.type = kGZMsgCommand;
            place.param1 = 0x287259f6;
            place.param2 = 0x2000;
            chooser->DoMessage(place);
            std::printf("bridgechoose: placed, chooser %s\n", ui->BridgeChooser() ? "still open" : "closed");
        }
    }
    if (row < 0 && chooser) {
        g_chooserUi = ui;
        g_chooserTool = tool;
        return;
    }
    ui->Shutdown();
    ui->Release();
    tool->Shutdown();
    tool->Release();
}
void NativePreBuiltPieceReport(int x0, int z0, int x1, int z1) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!occupants) {
        std::printf("prebuiltpieces: no city\n");
        return;
    }
    int zoom = 0, rotation = 0;
    if (SC4ViewUtilities* v = ViewUtilities()) v->GetZoomAndRotation(zoom, rotation);
    const int cell0[2] = {x0, z0}, cell1[2] = {x1, z1};
    sc4::OccupantList list;
    int count = 0, supported = 0, shadowed = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* piece = dynamic_cast<sc4::cSC4NetworkOccupantWithPreBuiltModel*>(occupant);
            if (!piece) continue;
            ++count;
            if (piece->SupportModelId() != 0) ++supported;
            // UpdateShadow's mapping: the shadow override or the piece, plus the zoom
            std::uint32_t id = piece->PieceId();
            std::uint8_t turn = piece->GetRotationAndFlip();
            if (piece->ShadowPieceId() != 0) {
                id = piece->ShadowPieceId();
                turn = piece->ShadowRotation();
            }
            const std::uint32_t shadow = NativeMapShadowTexture(id + static_cast<std::uint32_t>(zoom), turn, piece->GetNetworkFlag() & 0x1fffu,
                                                                piece->GetEdgeStore().GetRaisedEdgeTypeConfig());
            if (shadow != 0) ++shadowed;
            std::uint32_t x = 0, z = 0;
            piece->GetOccupiedCell(x, z);
            const cS3DVector3& offset = piece->SupportOffset();
            std::printf("prebuiltpiece %u,%u id %08x rot %02x flags %08x model %s support %08x rotation %.3f offset %.2f %.2f %.2f shadow %08x/%02x decal land %d water %d\n", x, z,
                        piece->PieceId(), piece->GetRotationAndFlip(), piece->GetNetworkFlag(), piece->PreBuiltModel() ? "yes" : "none",
                        piece->SupportModelId(), piece->SupportRotation(), offset.x, offset.y, offset.z, shadow, turn, piece->ShadowLand(), piece->ShadowWater());
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("prebuiltpieces: %d pre-built pieces, %d with a support model, %d with a shadow texture (zoom %d)\n", count, supported, shadowed, zoom);
    // the shadow overlays of the terrain view's static land and water managers (the pieces' shadow decals)
    for (int index = 0; index < 2; ++index) {
        sc4::cSTEOverlayManager* manager = DecalOverlayManager(index);
        int live = 0;
        if (manager)
            for (std::uint32_t i = 0; i < manager->Overlays().size(); ++i) {
                const sc4::cOverlay& overlay = manager->Overlays()[i];
                live += overlay.freeLink == -1 && (overlay.flags & sc4::kOverlayFlagShadow) ? 1 : 0;
            }
        std::printf("prebuiltpieces: %s overlay manager %s, %d shadow overlays\n", index ? "water" : "land", manager ? "present" : "missing", live);
    }
}

}  // namespace native

namespace native {

// supports X0 Z0 X1 Z1: every network piece of the rectangle that carries support structures (network flag 0x40000000), with
// its added parts by texture (0xbb0200 side lips, 0xbb0000 retaining walls, 0x8080000 / 0x912220e pylon sides and top).
void NativeSupportStructureReport(int x0, int z0, int x1, int z1) {
    sc4::cISC4OccupantManager* occupants = Occupants();
    if (!occupants) {
        std::printf("supports: no city\n");
        return;
    }
    const int cell0[2] = {x0, z0}, cell1[2] = {x1, z1};
    sc4::OccupantList list;
    int pieces = 0, supported = 0, lips = 0, walls = 0, pylons = 0;
    if (occupants->GetOccupantsByStandardCityCells(list, cell0, cell1, 0xc772bf98u, 0xffffffffu)) {
        for (sc4::cISC4Occupant* occupant : list) {
            auto* piece = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
            if (!piece) continue;
            ++pieces;
            if (!(piece->GetNetworkFlag() & 0x40000000u)) continue;
            ++supported;
            int lip = 0, wall = 0, side = 0, top = 0;
            float low = 1e30f, high = -1e30f;
            for (const sc4::SC4AddOnPart& part : piece->AddOnParts()) {
                if (part.id == 0xbb0200u) ++lip;
                else if (part.id == 0xbb0000u) ++wall;
                else if (part.id == 0x8080000u) ++side;
                else if (part.id == 0x912220eu) ++top;
                else continue;
                for (const auto& c : part.corner) {
                    low = std::min(low, c.y);
                    high = std::max(high, c.y);
                }
            }
            lips += lip / 4;
            walls += wall / 4;
            if (side) ++pylons;
            std::uint32_t x = 0, z = 0;
            piece->GetOccupiedCell(x, z);
            std::printf("support %u,%u id %08x rot %02x flags %08x lip triangles %d wall triangles %d pylon sides %d top %d, y %.2f..%.2f\n", x, z,
                        piece->PieceId(), piece->GetRotationAndFlip(), piece->GetNetworkFlag(), lip, wall, side, top, low, high);
        }
        occupants->ReleaseOccupantList(list);
    }
    std::printf("supports: %d network pieces, %d with support structures: %d side lips, %d retaining walls, %d pylons\n", pieces, supported,
                lips, walls, pylons);
}

}  // namespace native
