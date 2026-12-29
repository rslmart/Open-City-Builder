// cSC4ModelMaker — tests for the recovered part (src/sc4/ModelMaker.h).
// The seams are faked: the view/renderer/lighting/terrain/city host, the model-maker utility
// (cSC4ModelMakerUtility), the resource manager + the S3D resource, and the two helper objects. The occupant, the
// placeable object, the model instance and the two managers are scripted fakes so the tests can watch every call.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "app/NativeLotFill.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZVersion.h"
#include "sc4/Lot.h"
#include "sc4/ModelBackgroundLoader.h"
#include "sc4/ComplexViewOccupantFilter.h"
#include "sc4/ModelMaker.h"
#include "sc4/NetworkBridgeOccupant.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkTunnelOccupant.h"
#include "sc4/PropOccupant.h"
#include "sc4/PipeOccupant.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/SCProperty.h"
#include "s3d/MaterialManager.h"
#include "s3d/MeshAndMaterial.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/Occupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/ZoneDeveloper.h"

// The two service-locator pointers the model maker reads (SL::spRM / SL::spMS2). Defining them here keeps the test
// free of the whole service locator; the fake message server is installed by main.
namespace SL {
cIGZPersistResourceManager* spRM = nullptr;
cIGZMessageServer2* spMS2 = nullptr;
}  // namespace SL
namespace sc4 { class cSC4City; }
namespace native {   // app/NativeTerrainHiding.cpp
bool TerrainHidingNetworkFlags(sc4::cISC4Occupant* occupant, std::uint32_t mask, std::uint32_t& flags);
bool TerrainHidingUndergroundTriangles(sc4::cISC4Occupant* occupant, bool& even, bool& odd);
sc4::cSC4City* HostCity();
sc4::cSC4City* HostCity() { return nullptr; }
}  // namespace native

namespace {

int g_failures = 0;
void Check(bool condition, const char* what, int line) {
    if (condition) return;
    std::printf("FAIL line %d: %s\n", line, what);
    ++g_failures;
}
#define CHECK(condition) Check((condition), #condition, __LINE__)

using sc4::cISC4Occupant;
using sc4::cISC43DPlaceableObject;
using sc4::cISC4OccupantFilter;
using sc4::cISC4OccupantManager;
using sc4::cISC4LotManager;
using sc4::cSC4Lot;
using sc4::OccupantList;
using sc4::OccupantCallback;
using sc4::SC4CellRect;

// ================================================================================================================
// fakes
// ================================================================================================================

// A model instance that records everything the model maker does to it.
struct FakeModel final : s3d::cIS3DModelInstance {
    cIGZUnknown* owner = nullptr;
    void* custom = nullptr;
    cS3DBoundingBox bounds;
    cS3DTransform transform;
    int properties = 2;
    s3d::SC4DrawAttributes attributes;
    std::uint32_t sortValue = 0;
    int refCount = 1;
    s3d::cS3DMeshAndMaterial* meshes = nullptr;   // answered for iid 0x26a68448 when set
    cIGZUnknown* ground = nullptr;                // answered for the cell texture model's iid when set (borrowed)
    ~FakeModel() { if (meshes) meshes->Release(); }

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == s3d::kGZIID_cIS3DMeshAndMaterial && meshes) {
            meshes->AddRef();
            *out = meshes;
            return true;
        }
        if (iid == sc4::kGZIID_cISC4CellTextureModel && ground) {
            *out = ground;
            return true;
        }
        if (iid != 1 && iid != s3d::kGZIID_cIS3DModelInstance) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    cIGZUnknown* GetOwner() override { return owner; }
    void SetOwner(cIGZUnknown* value) override { owner = value; }
    void* GetCustomData() override { return custom; }
    void SetCustomData(void* value) override { custom = value; }
    void GetBounds(cS3DBoundingBox& out) override { out = bounds; }
    void GetWorldBounds(cS3DBoundingBox& out) override { out = bounds; }
    void GetTransform(cS3DTransform& out) override { out = transform; }
    void SetTransform(const cS3DTransform& value) override { transform = value; }
    bool Pick(cSC4PickContext*) override { return false; }
    int Draw(SC4DrawContext*, bool) override { return 1; }
    int GetProperties() override { return properties; }
    void SetProperties(int value) override { properties = value; }
    s3d::SC4DrawAttributes GetDrawAttributes() const override { return attributes; }
    void SetDrawAttributes(const s3d::SC4DrawAttributes& value) override { attributes = value; }
    void GetSortValue(std::uint32_t& out) const override { out = sortValue; }
    s3d::cIS3DResModel* GetResModel() const override { return nullptr; }
};

// The occupant's placeable object: an ordered model list plus the visibility / zoom / rotation words.
struct FakePlaceable final : cISC43DPlaceableObject {
    std::vector<s3d::cIS3DModelInstance*> models;
    bool visible = false;
    bool overlaysVisible = false;
    std::uint32_t zooms = 0;
    std::uint32_t rotations = 0;
    int refCount = 1;
    int removeAllCalls = 0;

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != sc4::kGZIID_cISC43DPlaceableObject) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            for (s3d::cIS3DModelInstance* model : models) model->Release();
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    int GetModelCount() override { return static_cast<int>(models.size()); }
    std::uint32_t GetModels(sc4::cIS3DModelInstance** out, std::uint32_t& count) override {
        const std::uint32_t n = count < models.size() ? count : static_cast<std::uint32_t>(models.size());
        for (std::uint32_t i = 0; i < n; ++i) out[i] = reinterpret_cast<sc4::cIS3DModelInstance*>(models[i]);
        count = n;
        return n;
    }
    bool AddModel(sc4::cIS3DModelInstance* model) override {
        auto* instance = reinterpret_cast<s3d::cIS3DModelInstance*>(model);
        instance->AddRef();
        models.push_back(instance);
        return true;
    }
    bool RemoveModel(sc4::cIS3DModelInstance* model) override {
        auto* instance = reinterpret_cast<s3d::cIS3DModelInstance*>(model);
        for (std::size_t i = 0; i < models.size(); ++i) {
            if (models[i] != instance) continue;
            models[i]->Release();
            models.erase(models.begin() + static_cast<std::ptrdiff_t>(i));
            return true;
        }
        return false;
    }
    bool AddOverlay(std::uint32_t) override { return true; }
    void SetVisibility(bool value) override { visible = value; }
    void SetOverlaysVisible(bool value) override { overlaysVisible = value; }
    bool IsVisible() const override { return visible; }
    void RemoveAll() override {
        ++removeAllCalls;
        for (s3d::cIS3DModelInstance* model : models) model->Release();
        models.clear();
        zooms = rotations = 0;
    }
    std::uint32_t GetZoomLevelsCreatedFor() const override { return zooms; }
    void SetZoomLevelsCreatedFor(std::uint32_t value) override { zooms = value; }
    std::uint32_t GetRotationsCreatedFor() const override { return rotations; }
    void SetRotationsCreatedFor(std::uint32_t value) override { rotations = value; }
};

// The occupant. Scriptable position / cells / flags / placeable / highlight.
struct FakeOccupant final : cISC4Occupant {
    std::uint32_t type = 0;
    float position[3] = {0, 0, 0};
    SC4CellRect cells{0, 0, 0, 0};
    std::uint32_t flags = 0;
    int highlight = 0;
    std::uint32_t state = 0;
    FakePlaceable* placeable = nullptr;   // borrowed
    bool createdPlaceable = false;
    int refCount = 1;

    sc4::cISC4BuildingOccupant* asBuilding = nullptr;   // answered for 0x87dda3a9 when set (borrowed)
    bool visualEffect = false;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (visualEffect && iid == sc4::kGZIID_cISC4PropOccupantVisualEffect) return *out = this, ++refCount;
        if (iid == sc4::kGZIID_cISC4BuildingOccupant && asBuilding) {
            *out = asBuilding;
            asBuilding->AddRef();
            return true;
        }
        if (iid != 1 && iid != sc4::kGZIID_cISC4Occupant) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool IsInitialized() const override { return true; }
    sc4::cSCPropertyHolder properties;   // handed out only when hasProperties is set
    bool hasProperties = false;
    sc4::cISCPropertyHolder* AsPropertyHolder() override { return hasProperties ? &properties : nullptr; }
    std::uint32_t GetType() const override { return type; }
    void GetPosition(float* xyz) override { std::memcpy(xyz, position, sizeof position); }
    void SetPosition(const float* xyz) override { std::memcpy(position, xyz, sizeof position); }
    void GetBoundingBox(float* minXyz, float* maxXyz) override {
        for (int i = 0; i < 3; ++i) {
            minXyz[i] = position[i] - 1.0f;
            maxXyz[i] = position[i] + 1.0f;
        }
    }
    void GetBoundingCityCells(SC4CellRect& out) override { out = cells; }
    void SetRemovalFlags(int) override {}
    void UnsetRemovalFlags(int) override {}
    bool CanRemove(int) override { return true; }
    void PostOccupantMessage(std::uint32_t, std::uint32_t) override {}
    std::uint32_t GetHighlight() const override { return static_cast<std::uint32_t>(highlight); }
    void SetHighlight(int value, bool) override { highlight = value; }
    void SetVisibility(bool, bool) override {}
    cISC43DPlaceableObject* GetPlaceableObject() const override { return placeable; }
    cISC43DPlaceableObject* GetOrCreatePlaceableObject() override {
        createdPlaceable = true;
        return placeable;
    }
    void SetPlaceableObject(cISC43DPlaceableObject* object) override {
        placeable = static_cast<FakePlaceable*>(object);
    }
    bool IsOccupantGroup(std::uint32_t) const override { return false; }
    void AddOccupantGroup(std::uint32_t) override {}
    bool GetOccupantGroups(std::set<std::uint32_t>&) const override { return false; }
    std::uint16_t managed[4] = {};   // the manager's cells; none
    bool GetOccupantManagerBBox(std::uint16_t* out) const override { return std::memcpy(out, managed, sizeof managed), managed[0] != 0; }
    void SetOccupantManagerBBox(const std::uint16_t*) override {}
    bool GetLotTag(std::uint32_t&) const override { return false; }
    void SetLotTag(std::uint32_t) override {}
    void SetFlag(std::uint32_t flag) override { flags |= flag; }
    void SetAllFlags(std::uint32_t value) override { flags = value; }
    void ClearFlag(std::uint32_t flag) override { flags &= ~flag; }
    bool IsFlagSet(std::uint32_t flag) override { return (flags & flag) != 0; }
    std::uint32_t GetFlags() override { return flags; }
};

// A cISC4OccupantFilter with a scripted answer.
struct FakeFilter final : cISC4OccupantFilter {
    bool included = true;
    std::uint32_t onlyType = 0;
    bool typeLimited = false;
    std::set<cISC4Occupant*> leftOut;
    int refCount = 1;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != sc4::kGZIID_cISC4OccupantFilter) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    bool IsOccupantIncluded(cISC4Occupant* occupant) override { return included && leftOut.count(occupant) == 0; }
    bool IsOccupantTypeIncluded(std::uint32_t type) override { return !typeLimited || type == onlyType; }
    bool IsPropertyHolderIncluded(sc4::cISCPropertyHolder*) override { return true; }
};

// The S3D model resource: creates FakeModel instances.
struct FakeResModel final : s3d::cIS3DResModel {
    cS3DBoundingBox bounds;
    int refCount = 1;
    int created = 0;
    std::vector<s3d::ShadowMeshData> shadowMeshes;
    bool GetShadowMeshes(std::vector<s3d::ShadowMeshData>& out) override {
        out = shadowMeshes;
        return !out.empty();
    }
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    void ComputeBounds(cS3DBoundingBox& out) override { out = bounds; }
    bool CreateModelInstance(std::uint32_t, s3d::cIS3DModelInstance** out) override {
        ++created;
        auto* model = new FakeModel();
        model->bounds = bounds;
        *out = model;
        return true;
    }
};

struct FakeResourceManager final : cIGZPersistResourceManager {
    FakeResModel* resource = nullptr;   // borrowed
    cGZPersistResourceKey lastKey;
    int lookups = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool GetResource(const cGZPersistResourceKey& key, std::uint32_t, void** out, std::uint32_t,
                     cIGZUnknown*) override {
        ++lookups;
        lastKey = key;
        if (!resource) return false;
        resource->AddRef();
        *out = static_cast<s3d::cIS3DResModel*>(resource);
        return true;
    }
    bool GetPrivateResource(const cGZPersistResourceKey&, std::uint32_t, void**, std::uint32_t, cIGZUnknown*) override { return false; }
    bool GetNewResource(const cGZPersistResourceKey&, std::uint32_t, void**, std::uint32_t, cIGZUnknown*) override { return false; }
    bool GetNewResource(std::uint32_t, std::uint32_t, void**, std::uint32_t, cIGZUnknown*) override { return false; }
    void RegisterResource(const cGZPersistResourceKey&, cIGZPersistResource&) override {}
    bool RegisterResource(cIGZPersistResource*) override { return false; }
    bool UnregisterResource(const cGZPersistResourceKey&) override { return false; }
    bool HasRegisteredResource(const cGZPersistResourceKey&) override { return false; }
    bool Save(const cGZPersistResourceKey&, cIGZPersistDBSegment&) override { return false; }
    bool Save(cIGZPersistResourceKeyList&, cIGZPersistDBSegment&) override { return false; }
    bool SaveResource(cIGZPersistResource*, const cGZPersistResourceKey&, cIGZPersistDBSegment&) override { return false; }
    bool TestForKey(cGZPersistResourceKey&) override { return false; }
    std::uint32_t GetResourceList(cIGZPersistResourceKeyList**, cIGZPersistResourceKeyFilter*) override { return 0; }
    std::uint32_t GetResourceListForType(cIGZPersistResourceKeyList**, std::uint32_t) override { return 0; }
    std::uint32_t GetAvailableResourceList(cIGZPersistResourceKeyList**, cIGZPersistResourceKeyFilter*) override { return 0; }
    std::uint32_t GetAvailableResourceListForType(cIGZPersistResourceKeyList**, std::uint32_t) override { return 0; }
    bool RegisterObjectFactory(std::uint32_t, std::uint32_t, cIGZPersistResourceFactory*) override { return false; }
    bool UnregisterObjectFactory(std::uint32_t) override { return false; }
    void FindObjectFactory(cIGZPersistResource&, cIGZPersistResourceFactory**) override {}
    void FindObjectFactory(const cGZPersistResourceKey&, cIGZPersistResourceFactory**) override {}
    bool FindObjectFactory(std::uint32_t, cIGZPersistResourceFactory**) override { return false; }
    std::uint32_t GetFactoryCount() override { return 0; }
    cIGZPersistResourceFactory* GetFactoryByIndex(std::uint32_t) override { return nullptr; }
    bool RegisterDBSegment(cIGZPersistDBSegment&) override { return false; }
    bool RegisterDBSegmentFront(cIGZPersistDBSegment&) override { return false; }
    bool RegisterDBSegmentBack(cIGZPersistDBSegment&) override { return false; }
    bool UnregisterDBSegment(cIGZPersistDBSegment&) override { return false; }
    bool TestDBSegment(cIGZPersistDBSegment&) override { return false; }
    bool FindDBSegment(const cGZPersistResourceKey&, cIGZPersistDBSegment**) override { return false; }
    bool FindDBSegment(std::uint32_t, cIGZPersistDBSegment**) override { return false; }
    std::uint32_t GetSegmentCount() override { return 0; }
    cIGZPersistDBSegment* GetSegmentByIndex(std::uint32_t) override { return nullptr; }
    std::uint32_t EnumerateDBSegments(cIGZPersistDBSegment**, std::uint32_t& count) override {
        count = 0;
        return 0;
    }
    void EnumerateDBSegments(bool (*)(cIGZPersistDBSegment*, void*), void*) override {}
    bool OpenDBRecord(const cGZPersistResourceKey&, cIGZPersistDBRecord**, bool) override { return false; }
    bool CloseDBRecord(const cGZPersistResourceKey&, cIGZPersistDBRecord**) override { return false; }
    bool AddCacheStrategy(cIGZPersistCacheStrategy*) override { return false; }
    bool RemoveCacheStrategy(cIGZPersistCacheStrategy*) override { return false; }
    bool IsGarbageCollectionActive() override { return false; }
    void SetGarbageCollectionActive(bool) override {}
    int collections = 0;
    bool ForceGarbageCollection() override { ++collections; return true; }
};

// The occupant manager: every query returns the scripted occupant list.
// A building occupant for DoBuildingCompletionChanged (its occupant and completion only).
struct FakeBuildingOccupant final : sc4::cISC4BuildingOccupant {
    cISC4Occupant* occupant = nullptr;
    float completion = 1.0f;
    sc4::BuildingProfile profile;
    cRZString name;
    std::uint32_t refs = 1;
    bool QueryInterface(std::uint32_t id, void** out) override {
        if (id != sc4::kGZIID_cISC4BuildingOccupant) return false;
        AddRef();
        *out = static_cast<sc4::cISC4BuildingOccupant*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return refs > 1 ? --refs : refs; }
    cISC4Occupant* AsOccupant() override { return occupant; }
    std::uint32_t GetBuildingType() const override { return 0; }
    void SetBuildingType(std::uint32_t) override {}
    std::int32_t GetBuildingAge() const override { return 0; }
    void SetBuildingAge(std::int32_t) override {}
    void SetBoundingBox(const float*, const float*) override {}
    const float& GetCompletionPercent() override { return completion; }
    void SetCompletionPercent(float value) override { completion = value; }
    const sc4::BuildingProfile& GetBuildingProfile() const override { return profile; }
    const cRZString& GetBuildingName() const override { return name; }
    const cRZString& GetExemplarName() const override { return name; }
    std::int32_t GetOrientation() const override { return 0; }
    bool SetOrientation(std::int32_t) override { return true; }
    bool IsLit() const override { return false; }
    void SetLit(bool) override {}
    void SetName(const cRZString&) override {}
    bool GetName(cRZString&) override { return false; }
};

struct FakeOccupantManager final : cISC4OccupantManager {
    bool applyFilter = false;   // the cell queries hand out only what the filter includes (off: everything, the filter is only recorded)
    std::vector<cISC4Occupant*> occupants;
    cISC4OccupantFilter* lastFilter = nullptr;
    int queries = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool SetCitySize(float, float) override { return true; }
    void GetOccupantManagerCellSizes(float& x, float& z) const override { x = z = 64.0f; }
    void GetWorldCellCount(int& x, int& z) const override { x = z = 192; }
    int managerCells = 192;     // a side; the query for one of them hands out what lies on it
    void GetOccupantManagerCellCount(int& x, int& z) const override { x = z = managerCells; }
    void GetOccupantManagerCellBounds(int& x0, int& z0, int& x1, int& z1) const override {
        x0 = z0 = 0;
        x1 = z1 = 191;
    }
    void WorldCellToOccupantManagerCell(int x, int z, int& ox, int& oz) const override {
        ox = x;
        oz = z;
    }
    void OccupantManagerCellToWorldCell(int x, int z, int& ox, int& oz) const override {
        ox = x;
        oz = z;
    }
    void WorldCellToStandardCityCell(int, int, int& ox, int& oz) const override {
        ox = 0;
        oz = 0;
    }
    void StandardCityCellToWorldCell(int, int, int& ox, int& oz) const override {
        ox = 0;
        oz = 0;
    }
    void WorldCellToPosition(int, int, float&, float&) const override {}
    void PositionToWorldCell(float, float, int& x, int& z) const override { x = z = 0; }
    void OccupantManagerCellToPosition(int, int, float&, float&) const override {}
    void PositionToOccupantManagerCell(float, float, int& x, int& z) const override { x = z = 0; }
    void StandardCityCellToPosition(int, int, float&, float&) const override {}
    void PositionToStandardCityCell(float, float, int& x, int& z) const override { x = z = 0; }
    bool InsertOccupant(cISC4Occupant*, std::uint32_t) override { return false; }
    bool RemoveOccupant(cISC4Occupant*, bool, std::uint32_t) override { return false; }
    bool RemoveOccupants(int, bool, std::uint32_t) override { return false; }
    bool RemoveOccupants(cISC4OccupantFilter*, bool, std::uint32_t) override { return false; }
    bool MoveOccupant(cISC4Occupant*, bool) override { return false; }
    bool IsCellEmpty(int, int) const override { return true; }
    int GetBoundingCells(int, int, int (*)[2], int& count) override {
        count = 0;
        return 0;
    }
    bool FindOccupant(cISC4Occupant*, bool, int*, int*) override { return false; }
    bool GetFirstOccupantByPosition(cISC4Occupant*&, float, float, std::uint32_t) override { return false; }
    bool GetFirstOccupantByPosition(cISC4Occupant*&, float, float, cISC4OccupantFilter*) override { return false; }
    bool GetFirstOccupant(cISC4Occupant*&, int, int, std::uint32_t) override { return false; }
    bool GetFirstOccupant(cISC4Occupant*&, int, int, cISC4OccupantFilter*) override { return false; }
    bool GetFirstOccupantByStandardCityCell(cISC4Occupant*&, int, int, std::uint32_t) override { return false; }
    bool GetFirstOccupantByStandardCityCell(cISC4Occupant*&, int, int, cISC4OccupantFilter*) override { return false; }
    bool GetFirstOccupantByStandardCityCells(cISC4Occupant*&, const int*, const int*, std::uint32_t) override { return false; }
    bool GetFirstOccupantByStandardCityCells(cISC4Occupant*&, const int*, const int*, cISC4OccupantFilter*) override { return false; }
    bool GetOccupantsByBBox(OccupantList&, const float*, const float*, std::uint32_t, std::uint32_t) override { return false; }
    bool GetOccupantsByBBox(OccupantList&, const float*, const float*, cISC4OccupantFilter*, std::uint32_t) override { return false; }
    bool GetOccupantsByOccupantManagerCells(OccupantList&, const int*, const int*, std::uint32_t, std::uint32_t) override { return false; }
    bool GetOccupantsByOccupantManagerCells(OccupantList& out, const int* cell, const int*, cISC4OccupantFilter* filter, std::uint32_t) override {
        return Fill(out, filter, cell);
    }
    bool GetOccupantsByStandardCityCells(OccupantList& out, const int*, const int*, std::uint32_t type, std::uint32_t) override {
        lastType = type;   // 0: all, as with no filter
        for (cISC4Occupant* occupant : occupants) {
            if (type != 0 && occupant->GetType() != type) continue;
            occupant->AddRef();
            out.push_back(occupant);
        }
        return true;
    }
    bool GetOccupantsByStandardCityCells(OccupantList& out, const int*, const int*, cISC4OccupantFilter* filter, std::uint32_t) override {
        return Fill(out, filter);
    }
    bool IterateOccupantsByBBox(OccupantCallback, void*, const float*, const float*, std::uint32_t) override { return false; }
    bool IterateOccupantsByBBox(OccupantCallback, void*, const float*, const float*, cISC4OccupantFilter*) override { return false; }
    bool IterateOccupants(OccupantCallback, void*, const int*, const int*, std::uint32_t) override { return false; }
    bool IterateOccupants(OccupantCallback, void*, const int*, const int*, cISC4OccupantFilter*) override { return false; }
    bool IterateOccupantsByStandardCityCell(OccupantCallback, void*, const int*, const int*, cISC4OccupantFilter*) override { return false; }
    bool IterateOccupantsByStandardCityCell(OccupantCallback, void*, const int*, const int*, std::uint32_t) override { return false; }
    void ReleaseOccupantList(OccupantList& list) override {
        for (cISC4Occupant* occupant : list) occupant->Release();
        list.clear();
    }
    std::uint32_t lastType = 1;
    bool Fill(OccupantList& out, cISC4OccupantFilter* filter, const int* cell = nullptr) {
        ++queries;
        lastFilter = filter;
        for (cISC4Occupant* occupant : occupants) {
            if (cell) {   // 4 city cells a side, counted from 0x40
                SC4CellRect on{};
                occupant->GetBoundingCityCells(on);
                const int x = cell[0] - 0x40, z = cell[1] - 0x40;
                if (x < on.x0 >> 2 || on.x1 >> 2 < x || z < on.z0 >> 2 || on.z1 >> 2 < z) continue;
            }
            if (applyFilter && filter && !filter->IsOccupantIncluded(occupant)) continue;
            occupant->AddRef();
            out.push_back(occupant);
        }
        return true;
    }
};

// The lot manager: one scripted lot at one cell.
struct FakeLotManager final : cISC4LotManager {
    cSC4Lot* lot = nullptr;   // borrowed
    int cellX = 0;
    int cellZ = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    cSC4Lot* GetLot(int x, int z, bool) override {
        return (x == cellX && z == cellZ) ? lot : nullptr;
    }
    cSC4Lot* GetLot(const cS3DVector3&) override { return nullptr; }
    int GetLotsInCellRect(std::list<cRZAutoRefCount<cSC4Lot>>&, int, int, int, int, bool) override { return 0; }
    int GetLotsSurroundingLot(const cSC4Lot*, std::list<cRZAutoRefCount<cSC4Lot>>&, int) override { return 0; }
    int GetLotsSurroundingLot(int, int, std::list<cRZAutoRefCount<cSC4Lot>>&, int) override { return 0; }
    int GetLotsSurroundingRect(const sc4::SC4Rect<int>&, std::list<cRZAutoRefCount<cSC4Lot>>&, int) override { return 0; }
    void GetVerticesAtEdgeOfLot(const sc4::SC4Rect<int>&, int, sc4::SC4Rect<int>&) const override {}
    bool GetNeighborCellsAtEdgeOfLot(const sc4::SC4Rect<int>&, int, sc4::SC4Rect<int>&) const override { return false; }
    cSC4Lot* GetRandomLot() override { return nullptr; }
    cSC4Lot* GetOccupantLot(cISC4Occupant*) override { return nullptr; }
    sc4::IZoneDeveloperLotIterator* GetSafeLotIterator() override { return nullptr; }
    int GetLotCount() override { return lot ? 1 : 0; }
    float GetLotSavvyTerrainVertexAltitude(int, int, const cSC4Lot*, bool*) const override { return 0; }
    float GetLotSavvyTerrainAltitude(float, float, bool*) const override { return 0; }
    float GetLotSavvyCellAltitude(int, int, bool*) const override { return 0; }
    int CanCreateLot(int, int, int, int, bool, bool, sc4::cSC4LotConfiguration*) override { return 0; }
    int CanCreatePloppedLot(sc4::SC4Rect<int>, int, sc4::cSC4LotConfiguration*) override { return 0; }
    bool CreateLotIfPossible(int, int, int, int, int, cSC4Lot*&, bool, bool, sc4::cSC4LotConfiguration*) override { return false; }
    bool CreateLot(int, int, int, int, int, cSC4Lot*&) override { return false; }
    void DeleteLot(cSC4Lot*) override {}
    void DeleteLots(int, int, int, int) override {}
    void GetLotVertexAltitudeAdjustmentRange(int, int, float& minAltitude, float& maxAltitude) override {
        minAltitude = 0;
        maxAltitude = 0;
    }
    sc4::cSC4SimGrid<std::uint16_t>* GetMaximumCapacityGrid() const override { return nullptr; }
};

// The two helper objects.
struct FakeLoader final : sc4::IModelBackgroundLoader {
    int refCount = 1;
    int expandCalls = 0;
    int startCalls = 0;
    int cancelCalls = 0;
    int suspendCalls = 0;
    int resumeCalls = 0;
    int refocusCalls = 0;
    int dropPauseCalls = 0;
    void DropSimulatorPause() override { ++dropPauseCalls; }
    int comesFrom = 1000;   // the load has yet to come to the cells from this x on
    bool StillComesTo(const SC4CellRect& cells) const override { return cells.x0 >= comesFrom; }
    int communicationCalls = 0;
    int pendingCells = 0;
    int margin = 0;         // the load reaches so much further
    int lastZoom = -1;
    int lastRotation = -1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    void Shutdown() override {}
    bool Init(sc4::cSC4ModelMaker*) override { return true; }
    void ExpandLoadRect(sc4::SC4RectT<int>& rect, int cells) override {
        ++expandCalls;
        pendingCells = cells;
        cells += margin;
        rect.x0 -= cells;
        rect.z0 -= cells;
        rect.x1 += cells;
        rect.z1 += cells;
    }
    void StartLoadingForZoomAndRotation(int zoom, int rotation, const sc4::SC4RectT<int>&,
                                        const sc4::SC4Point<int>&) override {
        ++startCalls;
        lastZoom = zoom;
        lastRotation = rotation;
    }
    void RefocusLoadToNewViewLocation(const sc4::SC4RectT<int>&, const sc4::SC4Point<int>&) override {
        ++refocusCalls;
    }
    void CancelAllLoadTasks() override { ++cancelCalls; }
    void SuspendLoading() override { ++suspendCalls; }
    void ResumeLoading() override { ++resumeCalls; }
    void ProcessBackgroundThreadToMainThreadCommunications() override { ++communicationCalls; }
};

struct FakeCoordinator final : sc4::IModelAnimationCoordinator {
    int refCount = 1;
    int calls = 0;
    int shuts = 0;
    bool lastValue = false;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    void Shutdown() override { ++shuts; }
    bool Init() override { return true; }
    void SetOccupantAnimation(cISC4Occupant*, bool on) override {
        ++calls;
        lastValue = on;
    }
};

// The message server and the animation tick manager (both only need the notification calls the model maker makes).
struct FakeMessageServer final : cIGZMessageServer2 {
    std::vector<std::uint32_t> added;
    std::vector<std::uint32_t> removed;
    int refCount = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refCount); }
    bool MessageSend(cIGZMessage2*) override { return false; }
    bool MessagePost(cIGZMessage2*, bool) override { return false; }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t type) override {
        added.push_back(type);
        return true;
    }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t type) override {
        removed.push_back(type);
        return true;
    }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return false; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return false; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
};

// The host seam: every value scripted, every call recorded.
struct FakeHost : sc4::IModelMakerHost {
    int foundationCalls = 0;
    float foundationX = 0.0f, foundationZ = 0.0f;
    void EnsureBuildingFoundation(sc4::cISC4Occupant*, sc4::cISC4BuildingOccupant*, float x, float z) override {
        ++foundationCalls;
        foundationX = x;
        foundationZ = z;
    }
    FakeMessageServer messages;
    cIGZMessageServer2* server = nullptr;   // a real message server in place of `messages`
    FakeMessageServer* tick = nullptr;
    FakeOccupantManager* occupantManager = nullptr;
    FakeLotManager* lotManager = nullptr;
    FakeLoader* loader = nullptr;
    sc4::cSC4ModelBackgroundLoader* cityLoader = nullptr;   // the real one, instead of the fake
    FakeCoordinator* coordinator = nullptr;
    FakeFilter* viewFilter = nullptr;
    FakeFilter* zoomFilter = nullptr;
    FakeResourceManager* resources = nullptr;
    FakeResModel* resource = nullptr;

    float focusX = 40.0f;
    float focusZ = 60.0f;
    float groundRect[4] = {320.0f, 480.0f, 640.0f, 800.0f};
    int viewZoom = 2;
    int viewRotation = 1;
    float rotationAngle = 0.0f;
    float viewportUnitsPerWorldUnit = 1.0f;
    float modelSizeThreshold = 0.0f;
    float textureAlpha = 1.0f;
    int detailLevel = 2;
    float lighting[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    int terrainX = 100;
    int terrainZ = 100;
    // the terrain's cell flags and what the occupants on a cell answer the terrain hiding
    std::map<std::pair<int, int>, std::uint32_t> cellFlags;
    std::uint32_t defaultCellFlags = 3;
    std::vector<std::pair<int, int>> setCellFlags;
    std::vector<sc4::SC4RectT<int>> redisplayed;
    std::map<cISC4Occupant*, std::uint32_t> networkFlags;                   // present = a network piece
    std::map<cISC4Occupant*, std::pair<bool, bool>> undergroundTriangles;   // present = an underground piece
    std::map<cISC4Occupant*, int> foundationUsage;
    std::map<std::pair<int, int>, std::uint32_t> lotFlags;
    std::map<cISC4Occupant*, std::set<std::pair<int, int>>> baseTextureCovered;   // the cells an opaque texture covers
    std::vector<std::pair<int, int>> baseTextureAsked;
    int cityCellX = 0;
    int cityCellZ = 0;
    std::string configBackgroundLoad;
    std::string configIgnoreMissing;
    std::vector<int> zoomFilterValues;
    int filterRefreshes = 0;
    int rendererChanges = 0;
    int rendererUpdates = 0;
    int shadowDecals = 0;
    int shadowQuality = 5;
    float shadowMinimum = 0.0f;
    struct FakeOverlay final : sc4::IShadowOverlay {
        int adds = 0;
        std::uint64_t lastTexture = 0;
        int lastCount = 0;
        cS3DBoundingBox lastBox;
        std::uint32_t AddShadow(std::uint64_t texture, int count, const cS3DVector3*, const cS3DVector2*, const cS3DBoundingBox& box,
                                const cS3DTransform&) override {
            ++adds; lastTexture = texture; lastCount = count; lastBox = box;
            return 7;
        }
    } overlay;
    int ShadowRenderQuality() override { return shadowQuality; }
    float ShadowMinimumHeight() override { return shadowMinimum; }
    sc4::IShadowOverlay* ShadowOverlay(int) override { return &overlay; }
    std::vector<s3d::cIS3DModelInstance*> rendererModels;
    std::vector<std::pair<s3d::cIS3DModelInstance*, int>> changeCodes;

    cIGZUnknown* Renderer() override { return reinterpret_cast<cIGZUnknown*>(resources); }
    cISC4OccupantFilter* givenView = nullptr;   // a real filter instead
    cISC4OccupantFilter* CurrentViewFilter() override {
        if (givenView) return givenView->AddRef(), givenView;
        if (!viewFilter) return nullptr;
        viewFilter->AddRef();
        return viewFilter;
    }
    void RefreshViewFilter() override { ++filterRefreshes; }
    bool RendererHasModelInstance(s3d::cIS3DModelInstance*) override { return true; }
    void RendererUpdateModelInstance(s3d::cIS3DModelInstance* instance) override {
        ++rendererUpdates;
        rendererModels.push_back(instance);
    }
    void RendererChangeModelInstance(s3d::cIS3DModelInstance* instance, int code) override {
        ++rendererChanges;
        rendererModels.push_back(instance);
        changeCodes.emplace_back(instance, code);
    }
    int ViewZoom() override { return viewZoom; }
    int ViewRotation() override { return viewRotation; }
    float ViewRotationAngle() override { return rotationAngle; }
    float ViewportUnitsPerWorldUnit() override { return viewportUnitsPerWorldUnit; }
    bool ViewGroundRectangle(float& fx, float& fz, float rect[4]) override {
        fx = focusX;
        fz = focusZ;
        for (int i = 0; i < 4; ++i) rect[i] = groundRect[i];
        return true;
    }
    float ModelSizeThreshold() override { return modelSizeThreshold; }
    float TextureTintAlpha() override { return textureAlpha; }
    std::map<std::uint64_t, std::uint64_t> swapped;     // base binding -> its +delta binding
    std::uint32_t swapDelta = 0;
    std::uint64_t SwappedTexture(std::uint64_t binding, std::uint32_t delta) override {
        swapDelta = delta;
        auto it = swapped.find(binding);
        return it == swapped.end() ? 0 : it->second;
    }
    std::uint64_t dynamicBinding = 0;
    std::uint32_t dynamicInstance = 0, dynamicTint = 0;
    std::uint64_t DynamicTexture(std::uint32_t instance, std::uint32_t argb) override {
        dynamicInstance = instance;
        dynamicTint = argb;
        return dynamicBinding;
    }
    float DynamicTextureScale() override { return 50.0f; }
    int RenderDetailLevel() override { return detailLevel; }
    bool keepSimulatorRunning = false;
    bool KeepSimulatorRunningWhileViewMoves() override { return keepSimulatorRunning; }
    void LightingColour(float out[4]) override {
        for (int i = 0; i < 4; ++i) out[i] = lighting[i];
    }
    int TerrainSizeX() override { return terrainX; }
    int TerrainSizeZ() override { return terrainZ; }
    std::uint32_t TerrainCellFlags(int x, int z) override {
        const auto found = cellFlags.find({x, z});
        return found == cellFlags.end() ? defaultCellFlags : found->second;
    }
    void TerrainSetCellFlags(int x, int z, std::uint32_t flags) override {
        cellFlags[{x, z}] = flags;
        setCellFlags.emplace_back(x, z);
    }
    void TerrainRedisplay(const sc4::SC4RectT<int>& cells) override { redisplayed.push_back(cells); }
    bool NetworkPieceFlags(cISC4Occupant* occupant, std::uint32_t mask, std::uint32_t& flags) override {
        const auto found = networkFlags.find(occupant);
        flags = found == networkFlags.end() ? 0 : found->second & mask;
        return found != networkFlags.end();
    }
    bool UndergroundHiddenTriangles(cISC4Occupant* occupant, bool& even, bool& odd) override {
        const auto found = undergroundTriangles.find(occupant);
        even = found != undergroundTriangles.end() && found->second.first;
        odd = found != undergroundTriangles.end() && found->second.second;
        return found != undergroundTriangles.end();
    }
    int wallModelCalls = 0;
    bool lastWallCreate = false, lastWallAddToRenderer = true;
    bool AddRetainingWallModels(cISC4Occupant*, bool create, bool addToRenderer) override {
        ++wallModelCalls;
        lastWallCreate = create;
        lastWallAddToRenderer = addToRenderer;
        return true;
    }
    int FoundationUsage(cISC4Occupant* occupant) override {
        const auto found = foundationUsage.find(occupant);
        return found == foundationUsage.end() ? -1 : found->second;
    }
    bool LotFlagsAt(int x, int z, std::uint32_t& flags) override {
        const auto found = lotFlags.find({x, z});
        flags = found == lotFlags.end() ? 0 : found->second;
        return found != lotFlags.end();
    }
    bool BaseTextureCellCovered(cISC4Occupant* occupant, int x, int z, bool& covered) override {
        baseTextureAsked.emplace_back(x, z);
        const auto found = baseTextureCovered.find(occupant);
        covered = found != baseTextureCovered.end() && found->second.count({x, z}) != 0;
        return found != baseTextureCovered.end();
    }
    bool terrainHidden = false;
    float terrainNormal[3] = {0, 1, 0};
    bool hasNetwork = false;
    float networkNormal[3] = {0, 1, 0};
    int terrainNormalAsked = 0;
    bool TerrainPointHidden(float, float) override { return terrainHidden; }
    void TerrainNormalAt(float, float, float out[3]) override {
        ++terrainNormalAsked;
        out[0] = terrainNormal[0];
        out[1] = terrainNormal[1];
        out[2] = terrainNormal[2];
    }
    bool NetworkNormalAt(const float*, float out[3]) override {
        if (!hasNetwork) return false;
        out[0] = networkNormal[0];
        out[1] = networkNormal[1];
        out[2] = networkNormal[2];
        return true;
    }
    void PositionToCityCell(float, float, int& cx, int& cz) override {
        cx = cityCellX;
        cz = cityCellZ;
    }
    bool ReadConfigOption(const char* key, std::string& value) override {
        if (std::strcmp(key, "backgroundLoad") == 0) {
            value = configBackgroundLoad;
            return !value.empty();
        }
        if (std::strcmp(key, "backgroundLoadIgnoreMissingModels") == 0) {
            value = configIgnoreMissing;
            return !value.empty();
        }
        return false;
    }
    sc4::IModelBackgroundLoader* CreateBackgroundLoader() override {
        if (cityLoader) return cityLoader;
        return loader;
    }
    sc4::IModelAnimationCoordinator* CreateAnimationCoordinator() override { return coordinator; }
    cISC4OccupantFilter* CreateZoomRotationModelChangeOccupantFilter() override {
        // returned like the other Create calls: the maker adds the reference it keeps
        return zoomFilter;
    }
    void SetZoomRotationFilter(cISC4OccupantFilter*, int zoom, int rotation) override {
        zoomFilterValues.push_back(zoom);
        zoomFilterValues.push_back(rotation);
    }
    std::uint32_t GetModelInstanceID(cISC4Occupant*, int, int, int, bool, std::uint32_t* a,
                                     std::uint32_t* b) override {
        if (a) *a = 0x11111111;
        if (b) *b = 0x22222222;
        return 0x33333333;
    }
    std::uint32_t MapShadowTexture(std::uint32_t instance, std::uint8_t& rotation, std::uint32_t,
                                   std::uint32_t) override {
        rotation = 0;
        return instance + 1;
    }
    std::uint32_t AddShadowDecal(int, const cGZPersistResourceKey&, float, float, float, float, bool) override {
        ++shadowDecals;
        return 1;
    }
    cIGZMessageServer2* MessageServer() override { return server ? server : &messages; }
    cIGZMessageServer2* AnimationTickManager() override {
        return tick ? reinterpret_cast<cIGZMessageServer2*>(tick) : nullptr;
    }
    cISC4OccupantManager* OccupantManager() override { return occupantManager; }
    cISC4LotManager* LotManager() override { return lotManager; }
    cIGZUnknown* LotDeveloper() override { return nullptr; }
    cIGZUnknown* Terrain() override { return nullptr; }
    cIGZUnknown* ViewUtilities() override { return nullptr; }
};

// The model-maker utility seam: one instance id per model.
struct FakeUtility final : sc4::IModelMakerUtility {
    int modelClass = 0x1000;
    std::vector<std::uint32_t> ids{0xdeadbeef};
    bool usesBuildingStyle = true;
    bool foundationUsesBuildingStyle = true;
    int instanceIdsCalls = 0;
    std::uint32_t lastZoom = 0;
    std::uint32_t lastRotation = 0;
    std::uint32_t propertyInstance = 0x2a0a0000;
    int GetOccupantModelClass(cISC4Occupant*) override { return modelClass; }
    void GetOccupantOrientationAndState(cISC4Occupant*, std::uint32_t& orientation, int& state) override {
        orientation = 0;
        state = 0;
    }
    void GetAllModelInstanceIDs(std::vector<std::uint32_t>& out, std::vector<float>* transforms, cISC4Occupant*,
                                int zoom, int rotation, int, bool, std::uint32_t, std::uint32_t*,
                                std::uint32_t*) override {
        ++instanceIdsCalls;
        lastZoom = static_cast<std::uint32_t>(zoom);
        lastRotation = static_cast<std::uint32_t>(rotation);
        out = ids;
        if (transforms) transforms->assign(out.size() * 3, 0.0f);
    }
    bool OccupantUsesBuildingStyleModels(cISC4Occupant*) override { return usesBuildingStyle; }
    bool FoundationOccupantUsesBuildingStyleModels(cISC4Occupant*) override { return foundationUsesBuildingStyle; }
    bool property1Formula = false;   // answer the real utility's base + zoom * 0x100 + index * 0x10
    std::uint32_t GetModelProperty1Instance(std::uint32_t base, int zoom, int index) override {
        return property1Formula ? base + static_cast<std::uint32_t>(zoom * 0x100 + index * 0x10) : propertyInstance;
    }
    bool GetAnimatedModelFromResourceKey(const cGZPersistResourceKey&,
                                         s3d::cIS3DModelInstanceAnimated**) override {
        return false;
    }
};

// The version platform: a scripted amount of memory.
struct FakeVersionPlatform final : IRZVersionPlatform {
    std::uint64_t memoryMB = 64;
    bool BundleName(std::string&) override { return false; }
    bool BundleShortVersion(std::string&) override { return false; }
    bool AppPath(std::string&) override { return false; }
    std::uint64_t CPUFrequencyMax() override { return 0; }
    bool MemoryMB(std::uint64_t& physical, std::uint32_t& available) override {
        physical = memoryMB;
        available = static_cast<std::uint32_t>(memoryMB / 2);
        return true;
    }
    bool UserName(std::string&) override { return false; }
    bool ComputerName(std::string&) override { return false; }
};

// The real background loader's host: a city of 128 x 128 cells, the loader's default tunables.
struct FakeLoaderHost final : sc4::IModelBackgroundLoaderHost {
    std::uint64_t clock = 0;
    int HardwareLevel() override { return 0; }
    sc4::cISCPropertyHolder* TunablesExemplar(int) override { return nullptr; }
    bool PhysicalMemoryMegabytes(std::uint32_t&, std::uint32_t&) override { return false; }
    std::uint32_t ViewWidth() override { return 1024; }
    bool HasViewUtilities() override { return true; }
    void CitySize(int& x, int& z) override { x = z = 128; }
    void SimulatorHiddenPause() override {}
    void SimulatorHiddenResume() override {}
    void PreloadOccupantModels(sc4::cISC4Occupant*, int, int) override {}
    void ReleasePreloadedModels() override {}
    std::uint64_t NowMicroseconds() override { return clock += 10; }
};

// ---- a fake message --------------------------------------------------------------------------------------------
struct FakeMessage final : cIGZMessage2Standard {
    std::uint32_t type = 0;
    std::uint64_t data1 = 0;
    std::uint64_t data2 = 0;
    std::uint64_t data3 = 0;
    void* void1 = nullptr;
    void* void2 = nullptr;
    cIGZUnknown* unknown = nullptr;
    int refCount = 1;

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != 0x65297976) return false;
        *out = this;
        ++refCount;
        return true;
    }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refCount); }
    std::uint32_t Release() override {
        if (--refCount == 0) {
            delete this;
            return 0;
        }
        return static_cast<std::uint32_t>(refCount);
    }
    bool Create(std::uint32_t, void**) const override { return false; }
    std::uint32_t GetType() const override { return type; }
    void SetType(std::uint32_t value) override { type = value; }
    bool IsEqual(const cIGZMessage2&) const override { return false; }
    bool IsLess(const cIGZMessage2&) const override { return false; }
    bool GetHasData1() const override { return data1 != 0; }
    std::uint64_t GetData1() const override { return data1; }
    void* GetVoid1() const override { return void1; }
    void SetData1(std::uint64_t value) override { data1 = value; }
    void SetVoid1(void* value) override { void1 = value; }
    bool GetHasData2() const override { return data2 != 0; }
    std::uint64_t GetData2() const override { return data2; }
    void* GetVoid2() const override { return void2; }
    void SetData2(std::uint64_t value) override { data2 = value; }
    void SetVoid2(void* value) override { void2 = value; }
    bool GetHasData3() const override { return data3 != 0; }
    std::uint64_t GetData3() const override { return data3; }
    void* GetVoid3() const override { return nullptr; }
    void SetData3(std::uint64_t value) override { data3 = value; }
    void SetVoid3(void*) override {}
    bool GetHasData4() const override { return false; }
    std::uint64_t GetData4() const override { return 0; }
    void* GetVoid4() const override { return nullptr; }
    void SetData4(std::uint64_t) override {}
    void SetVoid4(void*) override {}
    bool GetHasString() const override { return false; }
    bool GetString(std::uint32_t, void**) override { return false; }
    void SetString(cIGZString*) override {}
    bool GetHasIGZUnknown() const override { return unknown != nullptr; }
    cIGZUnknown* GetIGZUnknown() override { return unknown; }
    void SetIGZUnknown(cIGZUnknown* value) override { unknown = value; }
    bool GetHasExtra() const override { return false; }
    bool GetExtra(std::uint32_t, void**) override { return false; }
    void SetExtra(cIGZSerializable*) override {}
};

// A stream that records the tagged write calls (the model maker only needs SetUint16 / SetSint32 / SetUint32 /
// SetFloat32 and GetError for its run; the serializable objects go through QueryInterface, which fails here).
struct FakeOStream final : cIGZOStream {
    std::vector<std::pair<char, double>> calls;
    bool error = false;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    void Flush() override {}
    bool SetSint8(std::int8_t) override { return true; }
    bool SetUint8(std::uint8_t) override { return true; }
    bool SetSint16(std::int16_t) override { return true; }
    bool SetUint16(std::uint16_t value) override {
        calls.emplace_back('h', value);
        return true;
    }
    bool SetSint32(std::int32_t value) override {
        calls.emplace_back('i', value);
        return true;
    }
    bool SetUint32(std::uint32_t value) override {
        calls.emplace_back('u', value);
        return true;
    }
    bool SetSint64(std::int64_t) override { return true; }
    bool SetUint64(std::uint64_t) override { return true; }
    bool SetFloat32(float value) override {
        calls.emplace_back('f', value);
        return true;
    }
    bool SetFloat64(double) override { return true; }
    bool SetRZCharStr(const char*) override { return true; }
    bool SetGZStr(const cIGZString&) override { return true; }
    bool SetGZSerializable(const cIGZSerializable&) override { return true; }
    bool SetVoid(const void*, std::uint32_t) override { return true; }
    bool GetError() const override { return error; }
    void SetUserData(cIGZVariant*) override {}
    cIGZVariant* GetUserData() override { return nullptr; }
};

// An input stream answering one version word and nothing else (Read rejects everything but version 2).
struct FakeIStream final : cIGZIStream {
    std::uint16_t version = 2;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Skip(std::uint32_t) override { return false; }
    bool GetSint8(std::int8_t&) override { return false; }
    bool GetUint8(std::uint8_t&) override { return false; }
    bool GetSint16(std::int16_t&) override { return false; }
    bool GetUint16(std::uint16_t& value) override {
        value = version;
        return true;
    }
    bool GetSint32(std::int32_t&) override { return false; }
    bool GetUint32(std::uint32_t&) override { return false; }
    bool GetSint64(std::int64_t&) override { return false; }
    bool GetUint64(std::uint64_t&) override { return false; }
    bool GetFloat32(float&) override { return false; }
    bool GetFloat64(double&) override { return false; }
    bool GetRZCharStr(char*, std::uint32_t) override { return false; }
    bool GetGZStr(cIGZString&) override { return false; }
    bool GetGZSerializable(cIGZSerializable&) override { return false; }
    bool GetVoid(void*, std::uint32_t) override { return false; }
    bool GetError() const override { return false; }
    void SetUserData(cIGZVariant*) override {}
    cIGZVariant* GetUserData() override { return nullptr; }
};

// ---- the terrain hiding as it was before the city was listed by type and the pieces answered without a cast ------------
struct TextureHost final : sc4::ILotBaseTextureHost {
    sc4::cSC4Lot* LotAtCell(int, int) override { return nullptr; }
    float TerrainAltitudeAtVertex(int, int) override { return 0; }
    sc4::ILotBaseTextureBinding* CreateTextureBinding(std::uint32_t) override { return nullptr; }
    int ViewZoom() override { return 0; }
    void RendererRemoveModel(sc4::cIS3DModelInstance*) override {}
    void RendererMoveModel(sc4::cIS3DModelInstance*) override {}
    void RendererChangeModel(sc4::cIS3DModelInstance*, int) override {}
    sc4::ILotBaseTextureViewSet* AcquireViewSet() override { return nullptr; }
    void MoveOccupant(cISC4Occupant*) override {}
    sc4::ILotCellTextureModel* CreateCellTextureModel(const sc4::LotBaseTextureSpecification&) override { return nullptr; }
};

std::vector<const void*> g_boxes;   // the occupants asked for their boxes, in order
template <class Base>
struct Boxed : Base {
    void GetBoundingBox(float* low, float* high) override {
        g_boxes.push_back(static_cast<const cISC4Occupant*>(this));
        Base::GetBoundingBox(low, high);
    }
};
struct Plain : sc4::cSC4Occupant {   // a plant, a prop, a building, a connection
    float at[2] = {}, size = 0;
    void Place(std::uint32_t type, float x, float z, float width) { type_ = type, at[0] = x, at[1] = z, size = width; }
    void GetBoundingBox(float* low, float* high) override {
        low[0] = at[0], low[1] = 0, low[2] = at[1], high[0] = at[0] + size, high[1] = 9, high[2] = at[1] + size;
    }
};
struct Pipe : Boxed<sc4::cSC4PipeOccupant> {
    bool even = false, odd = false;
    void GetHiddenTriangles(bool& a, bool& b, bool& c) const override { a = false, b = even, c = odd; }
};

struct HidingHost final : FakeHost {   // app/NativeTerrainHiding.cpp's answers, or those of before
    bool before = false;
    cISC4OccupantManager* manager = nullptr;
    cISC4OccupantManager* OccupantManager() override { return manager; }
    bool NetworkPieceFlags(cISC4Occupant* occupant, std::uint32_t mask, std::uint32_t& flags) override {
        if (!before) return native::TerrainHidingNetworkFlags(occupant, mask, flags);
        flags = 0;
        auto* piece = dynamic_cast<sc4::cSC4NetworkOccupant*>(occupant);
        for (std::uint32_t bit = 1; piece && bit != 0; bit <<= 1)
            if ((mask & bit) != 0 && piece->HasNetworkFlag(bit)) flags |= bit;
        return piece != nullptr;
    }
    bool UndergroundHiddenTriangles(cISC4Occupant* occupant, bool& even, bool& odd) override {
        if (!before) return native::TerrainHidingUndergroundTriangles(occupant, even, odd);
        bool first = even = odd = false;
        auto* piece = dynamic_cast<sc4::cSC4UndergroundOccupant*>(occupant);
        if (piece) piece->GetHiddenTriangles(first, even, odd);
        return piece != nullptr;
    }
    bool BaseTextureCellCovered(cISC4Occupant* occupant, int x, int z, bool& covered) override {
        auto* texture = dynamic_cast<sc4::cSC4LotBaseTextureOccupant*>(occupant);
        return texture && texture->IsCellCovered(x, z, &covered);
    }
};

void HideTerrainAsBefore(HidingHost& host, cISC4OccupantFilter* types, cISC4OccupantFilter* view, const sc4::SC4RectT<int>& rect) {
    struct Filter final : sc4::cSC4OccupantFilter {
        cISC4OccupantFilter *types, *view;
        bool boxFirst;
        bool IsOccupantIncluded(cISC4Occupant* occupant) override {
            return types->IsOccupantTypeIncluded(occupant->GetType()) && (!view || view->IsOccupantIncluded(occupant));
        }
        bool AskAfterBox() const override { return boxFirst; }
    } filter;
    filter.AddRef();
    filter.types = types, filter.view = view;
    filter.boxFirst = !(rect.x1 - rect.x0 + 1 == host.terrainX && rect.z1 - rect.z0 + 1 == host.terrainZ) && view && view->AskAfterBox();
    std::map<std::pair<int, int>, std::uint32_t> wanted;
    for (int x = rect.x0; x <= rect.x1; ++x)
        for (int z = rect.z0; z <= rect.z1; ++z) wanted[{x, z}] = host.TerrainCellFlags(x, z) & 0xfffffff8u;
    sc4::OccupantList list;
    const int low[2] = {rect.x0, rect.z0}, high[2] = {rect.x1, rect.z1};
    host.manager->GetOccupantsByStandardCityCells(list, low, high, &filter, 0xffffffffu);
    for (cISC4Occupant* occupant : list) {
        const std::uint32_t type = occupant->GetType();
        SC4CellRect cells{};
        occupant->GetBoundingCityCells(cells);
        std::uint32_t keep = 0xffffffffu, bits = 0, flags = 0;
        if (type == sc4::kModelOccupantTypeNetwork) {
            if (host.NetworkPieceFlags(occupant, 0xf004000u, flags) && (flags & 0x4000u) == 0) {
                if (flags & 0x1000000u) bits |= 8;
                if ((flags & 0x8000000u) == 0) bits |= ((flags & 0x2000000u) == 0 ? 1u : 0u) | ((flags & 0x4000000u) == 0 ? 2u : 0u);
                keep = 0xfffffff7u;
            }
            bool even = false, odd = false;
            if (host.UndergroundHiddenTriangles(occupant, even, odd)) bits |= (even ? 1u : 0u) | (odd ? 2u : 0u);
        } else if (type == sc4::kModelOccupantTypeUnderground || type == sc4::kModelOccupantTypeMiscA) {
            bits = 3;
        }
        for (int x = std::max(cells.x0, rect.x0); x <= std::min(cells.x1, rect.x1); ++x)
            for (int z = std::max(cells.z0, rect.z0); z <= std::min(cells.z1, rect.z1); ++z) {
                bool covered = false;
                if (type == sc4::kModelOccupantTypeLotBaseTexture && host.BaseTextureCellCovered(occupant, x - rect.x0, z - rect.z0, covered) && covered)
                    wanted[{x, z}] |= 4;
                wanted[{x, z}] = (wanted[{x, z}] & keep) | bits;
            }
    }
    host.manager->ReleaseOccupantList(list);
    for (const auto& [cell, flags] : wanted)
        if (host.TerrainCellFlags(cell.first, cell.second) != flags) host.TerrainSetCellFlags(cell.first, cell.second, flags);
}

void TestTerrainHidingAsBefore() {
    TextureHost textures;
    sc4::SetLotBaseTextureHost(&textures);
    auto* manager = new sc4::cSC4OccupantManager();
    manager->AddRef();
    manager->SetCitySize(1024, 1024);
    manager->Init();
    std::vector<sc4::cSC4Occupant*> occupants;
    std::uint32_t seed = 1;
    const auto any = [&seed](int below) { return static_cast<int>((seed = seed * 1103515245u + 12345u) >> 16) % below; };
    const auto add = [&](sc4::cSC4Occupant* occupant) { occupant->AddRef(); occupants.push_back(occupant); };
    for (int i = 0; i < 1500; ++i) {
        const int cx = any(62), cz = any(62), kind = any(12);
        const float x = static_cast<float>(cx) * 16, z = static_cast<float>(cz) * 16;
        if (kind < 6) {   // roads, a bridge, a tunnel, a pipe
            sc4::cSC4NetworkOccupant* piece = nullptr;
            if (kind == 5) {
                auto* pipe = new Pipe();
                pipe->even = any(2) != 0, pipe->odd = any(2) != 0;
                piece = pipe;
            } else if (kind == 4) {
                piece = new Boxed<sc4::cSC4NetworkTunnelOccupant>();
            } else if (kind == 3) {
                piece = new Boxed<sc4::cSC4NetworkBridgeOccupant>();
            } else {
                piece = new Boxed<sc4::cSC4NetworkOccupant>();
            }
            add(piece);
            const float width = kind == 3 ? 48.0f : 16.0f, corners[4][3] = {{x, 0, z}, {x, 0, z + 16}, {x + width, 0, z + 16}, {x + width, 0, z}};
            piece->sc4::cSC4NetworkOccupant::Init(corners);
            piece->ClearNetworkFlag(0xf004000u);
            piece->SetNetworkFlag((kind == 5 ? (any(2) != 0 ? 0x10u : 0x80u) : 1u) | (static_cast<std::uint32_t>(any(16)) << 24) | (any(4) == 0 ? 0x4000u : 0u));
        } else if (kind == 6) {
            auto* texture = new sc4::cSC4LotBaseTextureOccupant();
            add(texture);
            sc4::LotBaseTextureSpecification cells[4];
            for (int c = 0; c < 4; ++c) {
                cells[c].cellX = static_cast<std::uint16_t>(cx + c % 2), cells[c].cellZ = static_cast<std::uint16_t>(cz + c / 2);
                cells[c].textureId = 7, cells[c].alpha = any(3) != 0 ? 0xff : 0x40;
            }
            texture->SetTextureSpecification(cells, 4, nullptr);
        } else {
            static const std::uint32_t kTypes[] = {sc4::kModelOccupantTypeFlora, sc4::kModelOccupantTypeProp, sc4::kModelOccupantTypeBuilding,
                                                   sc4::kModelOccupantTypeMiscA, sc4::kModelOccupantTypeUnderground};
            auto* plain = new Boxed<Plain>();
            plain->Place(kTypes[kind - 7], x + 2, z + 2, kind == 9 ? 40.0f : 5.0f);
            add(plain);
        }
    }
    for (sc4::cSC4Occupant* occupant : occupants) CHECK(manager->InsertOccupant(occupant, 0));

    HidingHost host;
    host.manager = manager;
    host.terrainX = host.terrainZ = 64;
    sc4::cSC4DefaultOccupantFilter normal;   // without the underground pieces
    sc4::cSC4ComplexViewOccupantFilter pipes;
    sc4::cSC4WaterOccupantFilter water;
    normal.AddRef(), pipes.AddRef(), water.AddRef();
    pipes.SetIncludeUnlistedTypes(true);
    pipes.SetIncludeUnlistedNetworks(true);
    pipes.NetworkTypes().push_back(7);
    pipes.SetForceIncludePipeOccupants(&water);
    std::map<std::pair<int, int>, std::uint32_t> first;
    for (int x = 0; x < 64; ++x)
        for (int z = 0; z < 64; ++z) first[{x, z}] = static_cast<std::uint32_t>(any(16));
    for (cISC4OccupantFilter* view : {static_cast<cISC4OccupantFilter*>(nullptr), static_cast<cISC4OccupantFilter*>(&normal), static_cast<cISC4OccupantFilter*>(&pipes)}) {
        host.givenView = view;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->AddRef();
        maker->Init();
        maker->DoPostCityInit();
        for (const sc4::SC4RectT<int>& rect : {sc4::SC4RectT<int>{0, 0, 63, 63}, sc4::SC4RectT<int>{0, 0, 30, 17}, sc4::SC4RectT<int>{21, 9, 40, 33}, sc4::SC4RectT<int>{12, 12, 12, 12}}) {
            std::map<std::pair<int, int>, std::uint32_t> flags[2];
            std::vector<std::pair<int, int>> set[2];
            std::vector<const void*> boxes[2];
            for (const bool before : {true, false}) {
                host.before = before;
                host.cellFlags = first;
                host.setCellFlags.clear();
                g_boxes.clear();
                if (before) HideTerrainAsBefore(host, maker->TerrainHidingFilter(), view, rect);
                else maker->DoTerrainHidingForCells(rect, false);
                flags[before] = host.cellFlags, set[before] = host.setCellFlags, boxes[before] = g_boxes;
            }
            CHECK(flags[0] == flags[1] && flags[0] != first);
            CHECK(set[0] == set[1]);         // the same cells written, in the same order
            CHECK(boxes[0] == boxes[1] && !boxes[0].empty());
        }
        maker->Release();
        sc4::SetModelMakerHost(nullptr);
    }
    pipes.SetForceIncludePipeOccupants(nullptr);
    manager->Shutdown();
    manager->Release();
    for (sc4::cSC4Occupant* occupant : occupants) occupant->Release();
    sc4::SetLotBaseTextureHost(nullptr);
}

}  // namespace

// ================================================================================================================
// the tests
// ================================================================================================================
int main() {
    FakeVersionPlatform platform;
    SetRZVersionPlatform(&platform);
    TestTerrainHidingAsBefore();

    // ---- 1. the constructor's defaults ------------------------------------------------------------------------
    {
        auto* maker = new sc4::cSC4ModelMaker();
        CHECK(maker->Zoom() == -1);
        CHECK(maker->Rotation() == -1);
        CHECK(maker->ZoomMask() == 0x1f);
        CHECK(maker->RotationMask() == 0xf);
        CHECK(maker->BackgroundLoadingEnabled());
        CHECK(!maker->IgnoreMissingModels());
        CHECK(maker->LoadRadius(0) == 0x100);   // memset_pattern16
        CHECK(maker->LoadRadius(4) == 0x100);
        CHECK(maker->DeferredDepth() == 0);
        CHECK(maker->DeferredOperations().empty());
        CHECK(maker->ModelFilter() == nullptr);
        maker->Release();   // reference count 0 -> destroys
    }

    // ---- 2. QueryInterface / AddRef / Release --------------------------------------------------------------
    {
        auto* maker = new sc4::cSC4ModelMaker();
        void* out = nullptr;
        CHECK(maker->QueryInterface(1, &out) && out == static_cast<cIGZMessageTarget2*>(maker));
        out = nullptr;
        CHECK(maker->QueryInterface(0x452294aa, &out) && out == static_cast<cIGZMessageTarget2*>(maker));
        out = nullptr;
        CHECK(maker->QueryInterface(sc4::kGZCLSID_cSC4ModelMaker, &out) &&
              out == static_cast<cIGZSerializable*>(maker));
        out = nullptr;
        CHECK(maker->QueryInterface(0xe4fda3d4, &out) && out == static_cast<cIGZSerializable*>(maker));
        out = nullptr;
        CHECK(!maker->QueryInterface(0x12345678, &out) && out == nullptr);
        CHECK(!maker->QueryInterface(0, &out));
        // four successful QueryInterface calls each took a reference
        CHECK(maker->Release() == 3);
        CHECK(maker->Release() == 2);
        CHECK(maker->Release() == 1);
        CHECK(maker->Release() == 0);   // reference count below 2 deletes
    }
    {
        auto* maker = new sc4::cSC4ModelMaker();
        CHECK(maker->AddRef() == 1);
        CHECK(maker->AddRef() == 2);
        CHECK(maker->Release() == 1);   // still alive
        CHECK(maker->Release() == 0);   // deleted
    }

    // ---- 3. Init: filters, messages, view filter, LOD offset ------------------------------------------------
    {
        FakeHost host;
        host.detailLevel = 1;
        FakeFilter viewFilter;
        host.viewFilter = &viewFilter;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        CHECK(maker->Init());
        CHECK(maker->Init());   // idempotent
        CHECK(maker->ModelFilter() != nullptr);
        CHECK(maker->TerrainHidingFilter() != nullptr);
        // the model filter includes the eleven model-bearing types, the terrain filter five of them
        CHECK(maker->ModelFilter()->IsOccupantTypeIncluded(sc4::kModelOccupantTypeBuilding));
        CHECK(maker->ModelFilter()->IsOccupantTypeIncluded(sc4::kModelOccupantTypeMiscB));
        CHECK(!maker->ModelFilter()->IsOccupantTypeIncluded(0x1234));
        CHECK(maker->TerrainHidingFilter()->IsOccupantTypeIncluded(sc4::kModelOccupantTypeNetwork));
        CHECK(!maker->TerrainHidingFilter()->IsOccupantTypeIncluded(sc4::kModelOccupantTypeBuilding));
        // the view filter took one reference from CurrentViewFilter
        CHECK(viewFilter.refCount == 2);
        // the three basic notifications
        CHECK(host.messages.added.size() == 3);
        CHECK(host.messages.added[0] == 0x26d31ec1);
        CHECK(host.messages.added[1] == 0x26c63343);
        CHECK(host.messages.added[2] == 0x26c63345);
        // the LOD offset follows the render detail level (1 here)
        CHECK(sc4::nModelLODOffset == 1);
        // the load radius doubled to 64 MB of memory
        CHECK(maker->LoadRadius(0) == 32);
        CHECK(maker->LoadRadius(1) == 16);
        CHECK(maker->LoadRadius(4) == 6);
        CHECK(maker->Shutdown());
        CHECK(!maker->IsInitialized());
        CHECK(host.messages.removed.size() == 3);
        maker->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 4. the load-radius rounding / clamping --------------------------------------------------------------
    {
        FakeHost host;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        platform.memoryMB = 4;   // 0.5*4 = 2 -> clamped to 8
        maker->DetermineLoadRadiusAroundVisibleArea();
        CHECK(maker->LoadRadius(0) == 8);
        CHECK(maker->LoadRadius(2) == 6);
        platform.memoryMB = 0x400;   // 1024 MB: 512, 256, 128, 64, 32
        maker->DetermineLoadRadiusAroundVisibleArea();
        CHECK(maker->LoadRadius(0) == 512);
        CHECK(maker->LoadRadius(1) == 256);
        CHECK(maker->LoadRadius(2) == 128);
        CHECK(maker->LoadRadius(3) == 64);
        CHECK(maker->LoadRadius(4) == 32);
        platform.memoryMB = 64;
        maker->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 5. the occupant messages, deferred and immediate ----------------------------------------------------
    {
        FakeHost host;
        FakeFilter* viewFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        FakeCoordinator* coordinator = new FakeCoordinator();
        host.coordinator = coordinator;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->type = sc4::kModelOccupantTypeBuilding;
        occupant->placeable = placeable;
        occupant->cells = SC4CellRect{0, 0, 1, 1};
        occupant->flags = sc4::kOccupantFlagVisible;

        FakeMessage message;
        message.type = sc4::kMessageOccupantInitialized;
        message.void1 = occupant;
        message.data3 = occupant->type;
        // deferred: the operation is queued, the handler is not called
        maker->EnableDeferredOccupantOperations(true);
        CHECK(maker->DeferredDepth() == 1);
        CHECK(maker->DoMessage(&message));
        CHECK(maker->DeferredOperations().size() == 1);
        CHECK(maker->DeferredOperations()[0].operation == sc4::DeferredOccupantOperation::kCreated);
        CHECK(maker->DeferredOperations()[0].occupant == occupant);
        // showing queues a second record
        message.type = sc4::kMessageOccupantShown;
        message.data2 = 1;
        CHECK(maker->DoMessage(&message));
        CHECK(maker->DeferredOperations().size() == 2);
        CHECK(maker->DeferredOperations()[1].operation == sc4::DeferredOccupantOperation::kShown);
        // committing empties the queue
        maker->EnableDeferredOccupantOperations(false);
        CHECK(maker->DeferredDepth() == 0);
        CHECK(maker->DeferredOperations().empty());
        CHECK(occupant->createdPlaceable);
        // highlight: old == new is ignored, a change records the two bytes
        maker->EnableDeferredOccupantOperations(true);
        message.type = sc4::kMessageOccupantHighlight;
        message.data2 = 0;
        message.data3 = 2;
        CHECK(maker->DoMessage(&message));
        CHECK(maker->DeferredOperations().size() == 1);
        CHECK(maker->DeferredOperations()[0].arg1 == 0);
        CHECK(maker->DeferredOperations()[0].arg2 == 2);
        maker->EnableDeferredOccupantOperations(false);
        // coalescing (Windows 0x00494b30): a "destroyed" record blanks every earlier record of its occupant back to the
        // "created" one, which cancels both; a "changed" record goes when an EARLIER "inserted" one exists
        {
            using Op = sc4::DeferredOccupantOperation;
            maker->PushDeferredForTest(occupant, Op::kCreated);
            maker->PushDeferredForTest(occupant, Op::kShown);
            maker->PushDeferredForTest(occupant, Op::kDestroyed);
            maker->CoalesceDeferredOccupantOperations();
            const auto& q = maker->DeferredOperations();
            CHECK(q.size() == 3 && q[0].operation == 0 && q[1].operation == 0 && q[2].operation == 0);
            maker->ClearDeferredForTest();
            maker->PushDeferredForTest(occupant, Op::kInserted);
            maker->PushDeferredForTest(occupant, Op::kChanged);
            maker->CoalesceDeferredOccupantOperations();
            CHECK(q.size() == 2 && q[0].operation == Op::kInserted && q[1].operation == 0);
            maker->ClearDeferredForTest();
        }
        // the city messages
        message.type = sc4::kMessageCityLoaded;
        CHECK(maker->DoMessage(&message));
        message.type = sc4::kMessageCityUnloaded;
        CHECK(maker->DoMessage(&message));
        // an unknown message is accepted and ignored
        message.type = 0x12345678;
        CHECK(maker->DoMessage(&message));
        CHECK(maker->DoMessage(nullptr));

        maker->Shutdown();
        maker->Release();
        coordinator->Release();
        occupant->Release();
        placeable->Release();
        viewFilter->Release();   // the maker released its own reference in Shutdown
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 6. the model path: AddModels -> LoadBuildingModels -> AddModel -> the placeable object --------------
    {
        FakeHost host;
        FakeFilter* viewFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        FakeResourceManager resources;
        FakeResModel* resource = new FakeResModel();
        resource->bounds.min[0] = 0;
        resource->bounds.min[1] = 0;
        resource->bounds.min[2] = 0;
        resource->bounds.max[0] = 16;
        resource->bounds.max[1] = 8;
        resource->bounds.max[2] = 16;
        resources.resource = resource;
        host.resources = &resources;
        FakeUtility utility;
        utility.ids = {0xdeadbeef};
        sc4::SetModelMakerHost(&host);
        sc4::SetModelMakerUtility(&utility);
        SL::spRM = &resources;

        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        CHECK(maker->OccupantManager() == nullptr);   // Init does not take the managers
        maker->DoPostCityInit();                      // takes the view zoom / rotation and the terrain size
        CHECK(maker->CityRect().x1 == 99);
        CHECK(maker->CityRect().z1 == 99);
        CHECK(maker->Zoom() == 2);
        CHECK(maker->Rotation() == 1);
        maker->UpdateModelLoadRect();
        // 64 MB -> radius[2] = 8; the ground rectangle is 320..640 x 480..800 world units -> cells 20..40 x 30..50
        CHECK(maker->LoadRect().x0 == 20 - 8);
        CHECK(maker->LoadRect().z0 == 30 - 8);
        CHECK(maker->LoadRect().x1 == 40 + 8);
        CHECK(maker->LoadRect().z1 == 50 + 8);

        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->type = sc4::kModelOccupantTypeBuilding;
        occupant->placeable = placeable;
        occupant->cells = SC4CellRect{30, 40, 31, 41};
        occupant->position[0] = 100.0f;
        occupant->position[1] = 2.0f;
        occupant->position[2] = 200.0f;
        occupant->flags = sc4::kOccupantFlagVisible;

        FakeBuildingOccupant foundationBuilding;   // LoadModelsCommon asks the lot developer for its foundation (0x00490c70)
        foundationBuilding.occupant = occupant;
        occupant->asBuilding = &foundationBuilding;
        CHECK(maker->AddModels(occupant, 2, 1, sc4::kModelOccupantTypeBuilding, false));
        CHECK(host.foundationCalls == 1 && host.foundationX == 100.0f && host.foundationZ == 200.0f);
        occupant->asBuilding = nullptr;
        CHECK(utility.instanceIdsCalls == 1);
        CHECK(utility.lastZoom == 2);
        CHECK(utility.lastRotation == 1);
        CHECK(resource->created == 1);
        CHECK(placeable->models.size() == 1);
        CHECK(placeable->zooms == (1u << 2));
        CHECK(placeable->rotations == (1u << 1));
        {   // a retaining wall builds its own models: cSC4LotRetainingWallOccupant::AddRetainingWallModels(occupant, true, false)
            auto* wallPlaceable = new FakePlaceable();
            auto* wall = new FakeOccupant();
            wall->type = sc4::kModelOccupantTypeRetainingWall;
            wall->placeable = wallPlaceable;
            wall->cells = SC4CellRect{30, 40, 30, 40};
            wall->flags = sc4::kOccupantFlagVisible;
            const int before = host.wallModelCalls;
            maker->AddModels(wall, 2, 1, sc4::kModelOccupantTypeRetainingWall, false);
            CHECK(host.wallModelCalls == before + 1);
            CHECK(host.lastWallCreate && !host.lastWallAddToRenderer);
            CHECK(resource->created == 1);   // no exemplar models were made for it
            wall->Release();
            wallPlaceable->Release();
        }
        {   // a foundation that is not drawn building-style gets one cSC4FoundationModel: the occupant's box, its top raised by 0.2
            auto* foundationPlaceable = new FakePlaceable();
            auto* foundation = new FakeOccupant();
            foundation->type = sc4::kModelOccupantTypeFoundation;
            foundation->placeable = foundationPlaceable;
            foundation->cells = SC4CellRect{30, 40, 30, 40};
            foundation->position[0] = 480.0f;
            foundation->position[1] = 10.0f;
            foundation->position[2] = 640.0f;
            foundation->flags = sc4::kOccupantFlagVisible;
            utility.foundationUsesBuildingStyle = false;
            maker->AddModels(foundation, 2, 1, sc4::kModelOccupantTypeFoundation, false);
            CHECK(foundationPlaceable->models.size() == 1);
            CHECK(resource->created == 1);   // not from an exemplar
            if (!foundationPlaceable->models.empty()) {
                cS3DBoundingBox box;
                reinterpret_cast<s3d::cIS3DModelInstance*>(foundationPlaceable->models[0])->GetWorldBounds(box);
                CHECK(std::fabs(box.max[1] - 11.2f) < 1e-5f && box.min[0] == 479.0f && box.max[2] == 641.0f);
            }
            foundation->Release();
            foundationPlaceable->Release();
        }
        if (!placeable->models.empty()) {
            auto* model = static_cast<FakeModel*>(placeable->models[0]);
            CHECK(model->owner == occupant);
            CHECK((model->properties & 0x40) != 0);   // the building flag
            // the transform: translation = the occupant position, translation and rotation flagged
            CHECK(model->transform.translation[0] == 100.0f);
            CHECK(model->transform.translation[1] == 2.0f);
            CHECK(model->transform.translation[2] == 200.0f);
            CHECK((model->transform.flags & nS3D::kTransformTranslation) != 0);
            CHECK((model->transform.flags & nS3D::kTransformRotation) != 0);
            // ChangeModels re-adds to the renderer with the layer argument (3 when zero)
            const int changesBefore = host.rendererChanges;
            CHECK(maker->ChangeModels(occupant, 0, 0));
            CHECK(host.rendererChanges == changesBefore + 1);
            CHECK(host.changeCodes.back().second == 3);
            CHECK(maker->ChangeModels(occupant, 0, 2));
            CHECK(host.changeCodes.back().second == 2);
            // the highlight path sets bit 0 and the highlight byte, then re-adds to the renderer
            const int highlightChanges = host.rendererChanges;
            maker->DoOccupantHilighted(occupant, 0, 3);
            CHECK((model->attributes.flags & 1u) == 1u);
            CHECK(((model->attributes.flags >> 8) & 0xff) == 3u);
            CHECK(host.rendererChanges == highlightChanges + 1);
            CHECK(host.changeCodes.back().second == 1);
            // old == new is a no-op
            const int noChanges = host.rendererChanges;
            maker->DoOccupantHilighted(occupant, 2, 2);
            CHECK(host.rendererChanges == noChanges);
            // moving the occupant rewrites the translation for props, flora and buildings (Windows 0x004937d0)
            model->transform.translation[0] = -1;
            maker->DoOccupantMoved(occupant, false, 0x12345678u);
            CHECK(model->transform.translation[0] == -1);   // another type: untouched
            occupant->type = sc4::kModelOccupantTypeProp;
            const int updatesBefore = host.rendererUpdates;
            maker->DoOccupantMoved(occupant, false, sc4::kModelOccupantTypeProp);
            CHECK(model->transform.translation[0] == 100.0f);
            CHECK((model->transform.flags & nS3D::kTransformTranslation) != 0);
            CHECK(host.rendererUpdates == updatesBefore + 1);
            // building completion (spec model-maker 9.5): the unfinished bit's flips are draw-property changes (renderer
            // ChangeModel 5), every call moves the model (MoveModel). Re-inserting instead left a second grid element behind.
            occupant->type = sc4::kModelOccupantTypeBuilding;
            FakeBuildingOccupant building;
            building.occupant = occupant;
            model->properties &= ~1u;
            const int completionChanges = host.rendererChanges, completionMoves = host.rendererUpdates;
            building.completion = 0.5f;
            maker->DoBuildingCompletionChanged(&building);
            CHECK((model->properties & 1u) == 1u);
            CHECK(host.rendererChanges == completionChanges + 1);
            CHECK(host.changeCodes.back().second == 5);
            CHECK(host.rendererUpdates == completionMoves + 1);
            maker->DoBuildingCompletionChanged(&building);   // still unfinished: no change, a move
            CHECK(host.rendererChanges == completionChanges + 1);
            CHECK(host.rendererUpdates == completionMoves + 2);
            building.completion = 1.0f;
            maker->DoBuildingCompletionChanged(&building);
            CHECK((model->properties & 1u) == 0u);
            CHECK(host.rendererChanges == completionChanges + 2);
            CHECK(host.rendererUpdates == completionMoves + 3);
            // RemoveModels clears the placeable object and calls RemoveAll
            CHECK(maker->RemoveModels(occupant, sc4::kModelOccupantTypeBuilding));
            CHECK(placeable->removeAllCalls == 1);
            CHECK(placeable->models.empty());
        }

        maker->Shutdown();
        maker->Release();
        occupant->Release();
        placeable->Release();
        delete resource;
        SL::spRM = nullptr;
        sc4::SetModelMakerUtility(nullptr);
        sc4::SetModelMakerHost(nullptr);
        viewFilter->Release();
    }

    // ---- 7. the lot condition --------------------------------------------------------------------------------
    {
        FakeHost host;
        FakeLotManager lotManager;
        cSC4Lot lot(10, 10, 2, 2, 0);
        lot.SetCondition(3);
        lotManager.lot = &lot;
        lotManager.cellX = 10;
        lotManager.cellZ = 10;
        host.lotManager = &lotManager;
        FakeOccupantManager manager;
        host.occupantManager = &manager;
        FakeFilter* viewFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        host.cityCellX = 10;
        host.cityCellZ = 10;
        auto* occupant = new FakeOccupant();
        std::uint32_t condition = 0;
        // the city rectangle is empty until DoPostCityInit filled it -> no lot
        CHECK(!maker->GetOccupantLotCondition(occupant, condition));
        // give the maker a city rectangle through Read (not needed here): use a fake city size by Init + DoPostCityInit
        FakeCoordinator* coordinator = new FakeCoordinator();
        host.coordinator = coordinator;
        maker->DoPostCityInit();
        CHECK(maker->CityRect().x1 == 99);
        CHECK(maker->IgnoreMissingModels() == false);
        CHECK(maker->GetOccupantLotCondition(occupant, condition));
        CHECK(condition == 3);
        host.cityCellX = 50;   // no lot there
        CHECK(!maker->GetOccupantLotCondition(occupant, condition));
        // the lot-condition message resolves the lot from the occupant's cell and visits the lot's occupants
        host.cityCellX = 10;
        host.cityCellZ = 10;
        auto* placeable = new FakePlaceable();
        auto* neighbour = new FakeOccupant();
        neighbour->placeable = placeable;
        manager.occupants.push_back(neighbour);
        FakeMessage message;
        message.type = sc4::kMessageLotConditionChanged;
        message.unknown = occupant;
        message.data1 = 1;
        message.data2 = 3;
        const int queriesBefore = manager.queries;
        CHECK(maker->DoMessage(&message));
        CHECK(manager.queries == queriesBefore + 1);   // DoLotStateChanged queried the lot's cells
        neighbour->Release();
        placeable->Release();
        maker->Shutdown();
        maker->Release();
        coordinator->Release();   // the maker AddRef-ed it; this is the creation reference
        occupant->Release();
        sc4::SetModelMakerHost(nullptr);
        viewFilter->Release();   // the maker dropped its own reference in Shutdown
    }

    // ---- 8. the zoom / rotation and translation updates ------------------------------------------------------
    {
        FakeHost host;
        FakeFilter* viewFilter = new FakeFilter();
        FakeFilter* zoomFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        host.zoomFilter = zoomFilter;
        FakeOccupantManager manager;
        host.occupantManager = &manager;
        FakeLoader* loader = new FakeLoader();
        host.loader = loader;
        FakeResourceManager resources;
        SL::spRM = &resources;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        maker->DoPostCityInit();
        CHECK(maker->BackgroundLoader() == loader);   // background loading is on by default
        {   // GOG Windows 0x0048f660: the view's ground rectangle in cells, the min corner and the focus rounded down, the max
            // corner up; the loader widens it for the zoom (0x0048f899 passes the zoom, not a radius)
            const float savedRect[4] = {host.groundRect[0], host.groundRect[1], host.groundRect[2], host.groundRect[3]};
            const float savedFocus[2] = {host.focusX, host.focusZ};
            host.groundRect[0] = 321.0f; host.groundRect[1] = 488.0f; host.groundRect[2] = 639.0f; host.groundRect[3] = 800.0f;
            host.focusX = 495.0f; host.focusZ = 650.0f;
            loader->expandCalls = 0;
            maker->UpdateModelLoadRect();
            CHECK(loader->expandCalls == 1);
            CHECK(loader->pendingCells == host.viewZoom);
            CHECK(maker->LoadRect().x0 == 20 - host.viewZoom && maker->LoadRect().z0 == 30 - host.viewZoom);
            CHECK(maker->LoadRect().x1 == 40 + host.viewZoom && maker->LoadRect().z1 == 50 + host.viewZoom);
            for (int i = 0; i < 4; ++i) host.groundRect[i] = savedRect[i];
            host.focusX = savedFocus[0]; host.focusZ = savedFocus[1];
        }
        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->type = sc4::kModelOccupantTypeProp;
        occupant->placeable = placeable;
        occupant->cells = SC4CellRect{30, 40, 31, 41};
        manager.occupants.push_back(occupant);
        // the translation update iterates the model filter's occupants
        maker->DoViewTranslationChange();
        CHECK(loader->dropPauseCalls == 0);   // a load a view move starts keeps its pause unless the built-in mod is on
        {   // with it on, the next view move after a finished load starts one without the pause
            maker->LoadForZoomLevelCompleted(2);
            host.keepSimulatorRunning = true;
            const int starts = loader->startCalls;
            maker->DoViewTranslationChange();
            CHECK(loader->startCalls == starts + 1 && loader->dropPauseCalls == 1);
            host.keepSimulatorRunning = false;
            maker->LoadForZoomLevelCompleted(2);
        }
        CHECK(manager.queries > 0);
        CHECK(manager.lastFilter == maker->ModelFilter());
        // background loading is on and the city is not loaded yet: the change starts a background load task
        const int startsBefore = loader->startCalls;
        maker->DoZoomAndRotationChange(2, 1, 3, 2);
        CHECK(maker->Zoom() == 3);
        CHECK(maker->Rotation() == 2);
        CHECK(loader->startCalls == startsBefore + 1);
        CHECK(loader->lastZoom == 3 && loader->lastRotation == 2);
        CHECK(host.zoomFilterValues.empty());
        // once the city is loaded the change is done synchronously: the filter gets the new values and the
        // occupants are visited
        FakeMessage loaded;
        loaded.type = sc4::kMessageCityLoaded;
        maker->DoMessage(&loaded);
        const int queriesBefore = manager.queries;
        maker->DoZoomAndRotationChange(3, 2, 4, 3);
        CHECK(loader->cancelCalls == 1);
        CHECK(host.zoomFilterValues.size() == 2);
        CHECK(host.zoomFilterValues[0] == 4 && host.zoomFilterValues[1] == 3);
        CHECK(manager.queries > queriesBefore);
        // suspension / resumption
        FakeMessage message;
        message.type = sc4::kMessageSuspendLoading;
        maker->DoMessage(&message);
        CHECK(loader->suspendCalls == 1);
        message.type = sc4::kMessageResumeLoading;
        maker->DoMessage(&message);
        CHECK(loader->resumeCalls == 1);
        // the background loader's main-thread message
        message.type = sc4::kMessageBackgroundLoaderCommunication;
        maker->DoMessage(&message);
        CHECK(loader->communicationCalls == 1);
        // the lighting update only rebuilds when a channel moved
        maker->DoLightingChanged();
        CHECK(host.lighting[0] == 0.0f);
        host.lighting[0] = 1.0f;
        host.lighting[1] = 0.5f;
        host.lighting[2] = 0.25f;
        host.dynamicTint = 0;
        maker->DoLightingChanged();
        // the five dynamic textures are tinted by ColorToColorARGB8 of the light (i386 0x0067fedc): round(256 f), 256 -> 255
        CHECK(host.dynamicTint == 0xffff8040u);
        host.dynamicTint = 0;
        maker->DoLightingChanged();   // same value: no work
        CHECK(host.dynamicTint == 0);
        host.lighting[0] = 0.75f;
        host.lighting[1] = 0.0f;
        host.lighting[2] = 1.0f;
        maker->DoLightingChanged();
        CHECK(host.dynamicTint == 0xffc000ffu);
        // port: what a static record depends on outside its model is told. The water: the network pieces with add-on parts; a lot's
        // lock: the ground texture of the cell is set up anew.
        {
            struct Ground final : sc4::ILotCellTextureModel {
                int setups = 0;
                cS3DBoundingBox* raises = nullptr;
                bool QueryInterface(std::uint32_t, void**) override { return false; }
                std::uint32_t AddRef() override { return 1; }
                std::uint32_t Release() override { return 1; }
                void UpdateTextures(int, const sc4::LotBaseTextureSpecification&) override {}
                void SetupVertices(bool, bool, void*, void*) override {
                    ++setups;
                    if (raises) raises->max[1] += 8.0f;
                }
                sc4::cIS3DModelInstance* ModelInstance() override { return nullptr; }
            } ground;
            static std::vector<s3d::cIS3DModelInstance*> told;
            told.clear();
            FakeModel* models[3];
            sc4::cSC4NetworkOccupant* pieces[3];
            const float at[3][3] = {{16, 3, 32}, {20, 3, 32}, {16, 3, 40}}, uv[3][2] = {{0, 0}, {1, 0}, {0, 1}};
            const std::uint32_t order[3] = {0, 1, 2};
            for (int i = 0; i < 3; ++i) {   // with a part, without one, the ground texture of cell (1, 2)
                models[i] = new FakeModel();
                models[i]->custom = &ground;
                auto* shown = new FakePlaceable();
                shown->models.push_back(models[i]);
                pieces[i] = new sc4::cSC4NetworkOccupant();
                pieces[i]->AddRef();
                pieces[i]->SetPlaceableObject(shown);
                shown->Release();
                manager.occupants.push_back(pieces[i]);
            }
            pieces[0]->AddPart(at, uv, order, 0x300);
            models[2]->ground = &ground;
            models[2]->bounds = cS3DBoundingBox{{16.1f, 0.0f, 32.1f}, {31.9f, 1.0f, 47.9f}};
            s3d::lookListener = [](s3d::cIS3DModelInstance* model) { told.push_back(model); };
            for (const std::uint32_t type : {0x6ab97795u, 0x678e6e3au, 0x278e6003u}) {
                message.type = type;
                maker->DoMessage(&message);
            }
            CHECK((told == std::vector<s3d::cIS3DModelInstance*>{models[0], models[0], models[0]}) && manager.lastType == 0);   // no walk: every occupant is listed, as ever
            maker->LotCellLocked(2, 2);
            CHECK(ground.setups == 0);
            maker->LotCellLocked(1, 2);
            CHECK(ground.setups == 1);
            const int updates = host.rendererUpdates;   // the lot's height is another one than the ground's: the renderer hears of the new box
            ground.raises = &models[2]->bounds;
            maker->LotCellLocked(1, 2);
            CHECK(ground.setups == 2 && host.rendererUpdates == updates + 1 && host.rendererModels.back() == models[2]);
            s3d::lookListener = nullptr;
            manager.occupants.resize(manager.occupants.size() - 3);
            for (sc4::cSC4NetworkOccupant* piece : pieces) piece->Release();
        }
        // new render properties: the pre-built pieces' shadows are made anew once, after every target has had the message
        {
            struct Piece final : sc4::cSC4NetworkOccupant {
                int refreshed = 0;
                void RefreshShadow() override { ++refreshed; }
            };
            auto* piece = new Piece();
            piece->AddRef();
            manager.occupants.push_back(piece);
            message.type = sc4::kMessageRenderDetailLevelChanged;
            maker->DoMessage(&message);
            CHECK(piece->refreshed == 0);
            message.type = sc4::kMessageBackgroundLoaderCommunication;
            maker->DoMessage(&message);
            maker->DoMessage(&message);
            CHECK(piece->refreshed == 1);
            manager.occupants.pop_back();
            piece->Release();
        }
        // the unload path keeps the models while more than 32 MB is free (0x100310c73) and unloads below that
        platform.memoryMB = 0x400;   // 512 MB available
        const int collectionsBefore = resources.collections;
        maker->DoViewTranslationChange();
        maker->UnloadUnnecessaryModels();
        CHECK(resources.collections == collectionsBefore);
        platform.memoryMB = 16;      // 8 MB available
        maker->DoViewTranslationChange();
        maker->UnloadUnnecessaryModels();
        CHECK(resources.collections == collectionsBefore + 1);   // an unload ends with the resource manager's collection
        maker->Shutdown();
        maker->Release();
        occupant->Release();
        placeable->Release();
        sc4::SetModelMakerHost(nullptr);
        zoomFilter->Release();
        viewFilter->Release();   // the test's own references (the maker took its own)
        loader->Release();
        SL::spRM = nullptr;
    }

    // ---- 8b. the app's idle message while a zoom's load runs (Windows 0x00492530), with the real background loader -----------
    {
        FakeHost host;
        FakeResourceManager resources;
        FakeOccupantManager manager;
        FakeLoaderHost loaderHost;
        sc4::SetModelBackgroundLoaderHost(&loaderHost);
        sc4::SetModelMakerHost(&host);
        SL::spRM = &resources;
        auto* loader = new sc4::cSC4ModelBackgroundLoader();
        loader->AddRef();
        host.cityLoader = loader;
        host.occupantManager = &manager;
        host.viewZoom = 3;
        host.focusX = 60 * 16, host.focusZ = 70 * 16;   // inside the fake city of 100 x 100 cells
        host.groundRect[0] = 44 * 16, host.groundRect[1] = 54 * 16, host.groundRect[2] = 77 * 16, host.groundRect[3] = 87 * 16;
        auto* maker = new sc4::cSC4ModelMaker();
        maker->AddRef();   // the loader holds a reference too
        maker->Init();
        maker->DoPostCityInit();
        FakeMessage tick, unload;
        tick.type = sc4::kMessageBackgroundLoaderCommunication;
        unload.type = sc4::kMessageUnloadModels;
        const auto load = [&] {   // the loader's ticks, far enough apart for its thread's sleep
            for (int i = 0; i < 100 && !loader->Idle(); ++i) {
                loaderHost.clock += 100000;
                maker->DoMessage(&tick);
            }
        };
        maker->UpdateModelLoadRect();
        maker->DoZoomAndRotationChange(2, 0, 3, 0);
        maker->DoMessage(&tick);
        CHECK(loader->Tasks().size() == 1);   // 2,116 cells, 1,000 may wait at once: a load takes ticks
        platform.memoryMB = 64;               // 32 MB free, the most at which the models outside the view are unloaded
        maker->DoMessage(&unload);
        CHECK(resources.collections == 1);
        CHECK(loader->Tasks().size() == 1);   // the load goes on
        load();
        CHECK(loader->Idle());
        // the load has ended for the model maker too: the next view move, however small, starts a new one
        host.focusX += 32.0f;
        maker->UpdateModelLoadRect();
        maker->DoViewTranslationChange();
        CHECK(loader->Tasks().size() == 1);
        maker->Shutdown();
        maker->Release();
        loader->Release();
        SL::spRM = nullptr;
        sc4::SetModelMakerHost(nullptr);
        sc4::SetModelBackgroundLoaderHost(nullptr);
    }

    // ---- 9. FindModelTransform ------------------------------------------------------------------------------
    {
        FakeHost host;
        host.rotationAngle = 0.0f;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        const float position[3] = {10.0f, 20.0f, 30.0f};
        cS3DTransform transform;
        maker->FindModelTransform(nullptr, false, 0, position, nullptr, transform);
        CHECK(transform.translation[0] == 10.0f);
        CHECK(transform.translation[1] == 20.0f);
        CHECK(transform.translation[2] == 30.0f);
        CHECK((transform.flags & nS3D::kTransformTranslation) != 0);
        CHECK((transform.flags & nS3D::kTransformRotation) != 0);
        CHECK(transform.rotation[0][0] == 1.0f);   // angle 0
        CHECK(transform.rotation[1][1] == 1.0f);
        CHECK(transform.rotation[2][2] == 1.0f);
        CHECK(transform.rotation[0][2] == 0.0f);
        CHECK(transform.changeCounter == 2);
        // with an offset and a rotation, the translation is the position plus the offset
        const float offset[3] = {1.0f, 2.0f, 3.0f};
        cS3DTransform rotated;
        maker->FindModelTransform(nullptr, true, 0, position, offset, rotated);
        CHECK(rotated.translation[0] == 11.0f);
        CHECK(rotated.translation[1] == 22.0f);
        CHECK(rotated.translation[2] == 33.0f);
        // a 90 degree object rotation turns the x axis into -z
        cS3DTransform quarter;
        maker->FindModelTransform(nullptr, true, 1, position, offset, quarter);
        CHECK(quarter.rotation[0][0] < 0.0001f && quarter.rotation[0][0] > -0.0001f);
        CHECK(quarter.rotation[0][2] < -0.99f && quarter.rotation[0][2] > -1.01f);
        // a model that follows the terrain (0x69f14d33, i386 0x002459a4) stands on the face normal: the rotation's middle
        // column is the normal, the other two stay perpendicular to it
        sc4::cSCPropertyHolder follows;
        sc4::cSCPropertyHelp::SetPropertyValue(&follows, 0x69f14d33, true);
        const auto near = [](float a, float b) { return a - b < 0.001f && b - a < 0.001f; };
        host.terrainNormal[0] = 0.2f; host.terrainNormal[1] = 0.9f; host.terrainNormal[2] = 0.1f;
        cS3DTransform tilted;
        maker->FindModelTransform(&follows, true, 0, position, nullptr, tilted);
        CHECK(near(tilted.rotation[0][1], 0.2f) && near(tilted.rotation[1][1], 0.9f) && near(tilted.rotation[2][1], 0.1f));
        CHECK(near(tilted.rotation[0][0] * 0.2f + tilted.rotation[1][0] * 0.9f + tilted.rotation[2][0] * 0.1f, 0.0f));
        CHECK(tilted.changeCounter == 3);
        // where the terrain point is hidden and no network piece is there, the model stays upright (the terrain is not asked)
        host.terrainHidden = true;
        const int asked = host.terrainNormalAsked;
        cS3DTransform hidden;
        maker->FindModelTransform(&follows, true, 0, position, nullptr, hidden);
        CHECK(hidden.rotation[1][1] == 1.0f && hidden.rotation[0][1] == 0.0f && hidden.changeCounter == 2);
        CHECK(host.terrainNormalAsked == asked);
        // a network piece's normal wins over a hidden point and is normalized (0, 3, 4) -> (0, 0.6, 0.8)
        host.hasNetwork = true;
        host.networkNormal[0] = 0.0f; host.networkNormal[1] = 3.0f; host.networkNormal[2] = 4.0f;
        cS3DTransform onNetwork;
        maker->FindModelTransform(&follows, true, 0, position, nullptr, onNetwork);
        CHECK(host.terrainNormalAsked == asked);
        // the normal is pulled back to a 0.5 horizontal part: (0, 0.6, 0.5) normalized
        const float f = 1.0f / std::sqrt(0.36f + 0.25f);
        CHECK(near(onNetwork.rotation[1][1], 0.6f * f) && near(onNetwork.rotation[2][1], 0.5f * f));
        // without the property the model never asks
        cS3DTransform plain;
        maker->FindModelTransform(nullptr, true, 0, position, nullptr, plain);
        CHECK(plain.rotation[1][1] == 1.0f && plain.changeCounter == 2);
        maker->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 10. the terrain hiding -----------------------------------------------------------------------------
    {
        FakeHost host;
        FakeOccupantManager occupants;
        auto* viewFilter = new FakeFilter();
        host.occupantManager = &occupants;
        host.viewFilter = viewFilter;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        maker->DoPostCityInit();                              // the managers, the view filter, the city rectangle 0..99
        const auto flagsAt = [&host](int x, int z) { return host.TerrainCellFlags(x, z); };
        const auto occupant = [&occupants](std::uint32_t type, int x0, int z0, int x1, int z1) {
            auto* made = new FakeOccupant();
            made->type = type;
            made->cells = SC4CellRect{x0, z0, x1, z1};
            occupants.occupants.push_back(made);
            return made;
        };
        const auto reset = [&host](std::uint32_t everywhere) {
            host.cellFlags.clear();
            host.defaultCellFlags = everywhere;
            host.setCellFlags.clear();
            host.redisplayed.clear();
            host.baseTextureAsked.clear();
        };

        // nothing stands on the cells: the three low flags go, the flipped diagonal stays
        reset(0xf);
        const sc4::SC4RectT<int> rect{10, 20, 12, 21};
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(host.setCellFlags.size() == 6 && flagsAt(10, 20) == 8 && flagsAt(12, 21) == 8);
        CHECK(flagsAt(13, 21) == 0xf && flagsAt(10, 19) == 0xf);        // outside the rectangle: untouched
        CHECK(!maker->DoTerrainHidingForCells(rect, false));           // a second pass changes nothing
        CHECK(host.setCellFlags.size() == 6);
        // "hide all" first hides every cell of the rectangle outright (a foundation going up); the pass then puts back what
        // the occupants ask for, here nothing
        reset(4);
        CHECK(maker->DoTerrainHidingForCells(rect, true));
        CHECK(host.setCellFlags.size() == 12 && flagsAt(11, 20) == 0);

        // a network piece hides both triangles of its cells; its flags take triangles back, flip the diagonal, or
        // (a see-through preview piece) leave everything alone
        reset(8);
        FakeOccupant* road = occupant(sc4::kModelOccupantTypeNetwork, 11, 20, 11, 21);
        host.networkFlags[road] = 0;
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(11, 20) == 3 && flagsAt(11, 21) == 3);          // hidden, and the piece's own (unflipped) diagonal
        CHECK(flagsAt(10, 20) == 8 && flagsAt(12, 21) == 8);          // the cells beside it keep their diagonal
        host.networkFlags[road] = 0x1000000;
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(11, 20) == 0xb);
        host.networkFlags[road] = 0x2000000;
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(11, 20) == 2);
        host.networkFlags[road] = 0x4000000;
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(11, 20) == 1);
        host.networkFlags[road] = 0x8000000 | 0x1000000;
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(11, 20) == 8);
        reset(0xb);
        host.networkFlags[road] = 0x4000;                               // see-through: it hides nothing and flips nothing
        CHECK(maker->DoTerrainHidingForCells(rect, false));           // (the rectangle's hide flags went)
        CHECK(flagsAt(11, 20) == 8);
        // an occupant of the network type that is no network piece does nothing, unless it is an underground piece:
        // that adds the triangles it hides
        reset(0);
        host.networkFlags.erase(road);
        CHECK(!maker->DoTerrainHidingForCells(rect, false));
        host.undergroundTriangles[road] = {true, false};
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(11, 20) == 1);
        host.undergroundTriangles[road] = {false, true};
        host.networkFlags[road] = 0x2000000 | 0x4000000;                // a piece that hides nothing itself
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(11, 20) == 2);
        // an occupant the current view leaves out is not asked (the normal view and the pipes)
        reset(0);
        viewFilter->included = false;
        occupants.applyFilter = true;
        CHECK(!maker->DoTerrainHidingForCells(rect, false));
        viewFilter->included = true;
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(11, 20) == 2);
        occupants.applyFilter = false;
        // an occupant that reaches out of the rectangle only counts inside it
        reset(0);
        host.undergroundTriangles.erase(road);
        host.networkFlags[road] = 0;
        road->cells = SC4CellRect{9, 19, 10, 20};
        maker->DoTerrainHidingForCells(rect, false);
        CHECK(flagsAt(10, 20) == 3 && flagsAt(9, 19) == 0 && flagsAt(11, 20) == 0 && host.setCellFlags.size() == 1);
        occupants.occupants.clear();
        road->Release();

        // a foundation hides its cells only when it is of usage 2 on a lot with flag 1 and one of flags 2 / 4
        reset(0);
        FakeOccupant* foundation = occupant(sc4::kModelOccupantTypeFoundation, 10, 20, 10, 21);
        host.foundationUsage[foundation] = 2;
        CHECK(!maker->DoTerrainHidingForCells(rect, false));           // no lot there
        host.lotFlags[{10, 20}] = 1;
        CHECK(!maker->DoTerrainHidingForCells(rect, false));
        host.lotFlags[{10, 20}] = 6;
        CHECK(!maker->DoTerrainHidingForCells(rect, false));
        host.lotFlags[{10, 20}] = 5;
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(10, 20) == 3 && flagsAt(10, 21) == 3 && flagsAt(11, 20) == 0);
        host.foundationUsage[foundation] = 1;
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(10, 20) == 0);
        // shown through the occupant entry: a foundation of usage 2 hides its cells outright first; the pass after it
        // finds them as they should be, so it reports no change (and asks for no redisplay)
        reset(0);
        host.foundationUsage[foundation] = 2;
        CHECK(!maker->DoTerrainHidingForOccupantCells(foundation, sc4::kModelOccupantTypeFoundation, true));
        CHECK(flagsAt(10, 20) == 3 && flagsAt(10, 21) == 3 && host.setCellFlags.size() == 2 && host.redisplayed.empty());
        // not being shown (or another usage): no outright pass
        reset(0);
        host.lotFlags.clear();
        CHECK(!maker->DoTerrainHidingForOccupantCells(foundation, sc4::kModelOccupantTypeFoundation, false));
        CHECK(host.setCellFlags.empty());
        host.foundationUsage[foundation] = 1;
        CHECK(!maker->DoTerrainHidingForOccupantCells(foundation, sc4::kModelOccupantTypeFoundation, true));
        CHECK(host.setCellFlags.empty());
        occupants.occupants.clear();
        foundation->Release();

        // through the occupant entry the changed cells are redisplayed, one cell further each way; an occupant outside the
        // city does nothing, one across the edge is cut to the city
        reset(0);
        FakeOccupant* street = occupant(sc4::kModelOccupantTypeNetwork, 30, 40, 31, 40);
        host.networkFlags[street] = 0;
        CHECK(maker->DoTerrainHidingForOccupantCells(street, sc4::kModelOccupantTypeNetwork, true));
        CHECK(flagsAt(30, 40) == 3 && flagsAt(31, 40) == 3 && host.setCellFlags.size() == 2);
        CHECK(host.redisplayed.size() == 1);
        if (host.redisplayed.size() == 1)
            CHECK(host.redisplayed[0].x0 == 30 && host.redisplayed[0].z0 == 40 && host.redisplayed[0].x1 == 32 && host.redisplayed[0].z1 == 41);
        CHECK(!maker->DoTerrainHidingForOccupantCells(street, sc4::kModelOccupantTypeNetwork, true));   // nothing changes: no redisplay
        CHECK(host.redisplayed.size() == 1);
        occupants.occupants.clear();                                   // the piece is gone: its cells show again
        CHECK(maker->DoTerrainHidingForOccupantCells(street, sc4::kModelOccupantTypeNetwork, false));
        CHECK(flagsAt(30, 40) == 0 && flagsAt(31, 40) == 0 && host.redisplayed.size() == 2);
        occupants.occupants.push_back(street);
        street->cells = SC4CellRect{100, 20, 101, 21};
        CHECK(!maker->DoTerrainHidingForOccupantCells(street, sc4::kModelOccupantTypeNetwork, true));
        street->cells = SC4CellRect{98, 20, 101, 20};
        reset(0);
        CHECK(maker->DoTerrainHidingForOccupantCells(street, sc4::kModelOccupantTypeNetwork, true));
        CHECK(flagsAt(98, 20) == 3 && flagsAt(99, 20) == 3 && host.cellFlags.count({100, 20}) == 0);
        occupants.occupants.clear();
        street->Release();

        // pipe and subway connections hide both triangles
        reset(0);
        FakeOccupant* pipeEnd = occupant(sc4::kModelOccupantTypeUnderground, 10, 20, 10, 20);
        FakeOccupant* subwayEnd = occupant(sc4::kModelOccupantTypeMiscA, 12, 21, 12, 21);
        CHECK(maker->DoTerrainHidingForCells(rect, false));
        CHECK(flagsAt(10, 20) == 3 && flagsAt(12, 21) == 3 && flagsAt(11, 20) == 0);
        occupants.occupants.clear();
        pipeEnd->Release();
        subwayEnd->Release();

        // a lot's base texture marks the cells an opaque texture covers. Quirk kept: it is asked about cells counted from
        // the rectangle's corner, so a rectangle at the city's corner finds them and any other one does not
        reset(0);
        FakeOccupant* ground = occupant(sc4::kModelOccupantTypeLotBaseTexture, 1, 1, 2, 1);
        host.baseTextureCovered[ground] = {{1, 1}};
        const sc4::SC4RectT<int> corner{0, 0, 3, 2};
        CHECK(maker->DoTerrainHidingForCells(corner, false));
        CHECK(flagsAt(1, 1) == 4 && flagsAt(2, 1) == 0);
        CHECK(host.baseTextureAsked.size() == 2 && host.baseTextureAsked[0] == std::make_pair(1, 1) && host.baseTextureAsked[1] == std::make_pair(2, 1));
        reset(4);
        const sc4::SC4RectT<int> own{1, 1, 2, 1};
        CHECK(maker->DoTerrainHidingForCells(own, false));             // the lot's own rectangle: asked (0, 0) and (1, 0)
        CHECK(host.baseTextureAsked.size() == 2 && host.baseTextureAsked[0] == std::make_pair(0, 0) && host.baseTextureAsked[1] == std::make_pair(1, 0));
        CHECK(flagsAt(1, 1) == 0 && flagsAt(2, 1) == 0);               // so the mark goes until the next whole-city pass
        // an occupant of the type that is not a base texture marks nothing
        reset(0);
        host.baseTextureCovered.erase(ground);
        CHECK(!maker->DoTerrainHidingForCells(corner, false));
        occupants.occupants.clear();
        ground->Release();

        maker->Release();
        viewFilter->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 10b. a view filter another one replaces: held, it costs no walk and the city ends up the same ---------
    {
        struct Result {
            std::vector<std::uint32_t> flags;
            std::vector<bool> visible;
            std::map<std::pair<int, int>, std::uint32_t> cells;
            int queries = 0;
            bool operator==(const Result& o) const { return flags == o.flags && visible == o.visible && cells == o.cells; }
        };
        const auto run = [](bool hold) {
            FakeHost host;
            FakeOccupantManager occupants;
            occupants.applyFilter = true;
            auto* first = new FakeFilter();
            host.occupantManager = &occupants;
            host.viewFilter = first;
            host.defaultCellFlags = 0;
            sc4::SetModelMakerHost(&host);
            auto* maker = new sc4::cSC4ModelMaker();
            maker->Init();
            maker->DoPostCityInit();
            // a building, a street and a pipe connection, each with a model
            std::vector<FakeOccupant*> made;
            const std::uint32_t types[3] = {sc4::kModelOccupantTypeBuilding, sc4::kModelOccupantTypeNetwork, sc4::kModelOccupantTypeUnderground};
            for (int i = 0; i < 3; ++i) {
                auto* occupant = new FakeOccupant();
                occupant->type = types[i];
                occupant->cells = SC4CellRect{10 * i, 20, 10 * i, 20};
                occupant->placeable = new FakePlaceable();
                occupant->placeable->models.push_back(new FakeModel());
                occupants.occupants.push_back(occupant);
                made.push_back(occupant);
            }
            host.networkFlags[made[1]] = 0;
            const auto change = [maker](FakeFilter* filter) {
                cISC4OccupantFilter* information = filter;
                FakeMessage message;
                message.type = sc4::kMessageViewFilterChange;
                message.void2 = &information;
                maker->DoMessage(&message);
            };
            // the thumbnail's layer view (no buildings), the normal view (no pipes), the player's own (no street either)
            auto* layer = new FakeFilter();
            auto* normal = new FakeFilter();
            auto* own = new FakeFilter();
            layer->leftOut = {made[0]};
            normal->leftOut = {made[2]};
            own->leftOut = {made[1], made[2]};
            change(layer);
            CHECK(!made[0]->placeable->visible && made[2]->placeable->visible && host.TerrainCellFlags(20, 20) == 3);
            const int before = occupants.queries;
            maker->HoldViewUpdates(hold);
            change(normal);
            maker->HoldViewUpdates(false);
            CHECK(occupants.queries == before + (hold ? 0 : 2));
            CHECK(made[0]->placeable->visible == !hold && normal->refCount == 2);   // taken either way
            change(own);
            CHECK(normal->refCount == 1 && own->refCount == 2);
            Result result;
            for (FakeOccupant* occupant : made) {
                result.flags.push_back(occupant->flags);
                result.visible.push_back(occupant->placeable->visible);
            }
            for (int x : {0, 10, 20}) result.cells[{x, 20}] = host.TerrainCellFlags(x, 20);
            result.queries = occupants.queries - before;
            maker->Release();
            for (FakeOccupant* occupant : made) {
                occupant->placeable->Release();
                occupant->Release();
            }
            for (FakeFilter* filter : {first, layer, normal, own}) filter->Release();
            sc4::SetModelMakerHost(nullptr);
            return result;
        };
        const Result walked = run(false), held = run(true);
        CHECK(held == walked);
        CHECK(walked.queries == 4 && held.queries == 2);
        CHECK(held.visible == std::vector<bool>({true, false, false}) && held.cells.at({10, 20}) == 0 && held.cells.at({20, 20}) == 0);
    }

    // ---- 10c. the work of a changed view filter: only what the change shows or hides -----------------------------
    {
        FakeHost host;
        FakeOccupantManager occupants;
        occupants.applyFilter = true;
        auto* first = new FakeFilter();
        auto* loader = new FakeLoader();
        auto* coordinator = new FakeCoordinator();
        host.occupantManager = &occupants;
        host.viewFilter = first;
        host.loader = loader;
        host.coordinator = coordinator;
        host.defaultCellFlags = 0;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        maker->DoPostCityInit();                              // in view: the cells 20..40 by 30..50
        CHECK(maker->LoadRect().x0 < 20 && maker->LoadRect().x1 > 40);
        struct CountingFilter final : sc4::cSC4OccupantFilter {
            std::map<cISC4Occupant*, int> asked;
            std::set<cISC4Occupant*> leftOut;
            bool IsOccupantIncluded(cISC4Occupant* occupant) override { ++asked[occupant]; return leftOut.count(occupant) == 0; }
        };
        auto* one = new CountingFilter();
        auto* two = new CountingFilter();
        one->AddRef();
        two->AddRef();
        // walls: the host counts how often their models are asked for, and makes none
        const auto made = [&occupants](std::uint32_t type, int x) {
            auto* occupant = new FakeOccupant();
            occupant->type = type;
            occupant->cells = SC4CellRect{x, 40, x, 40};
            occupant->placeable = new FakePlaceable();
            occupants.occupants.push_back(occupant);
            return occupant;
        };
        FakeOccupant* wall = made(sc4::kModelOccupantTypeRetainingWall, 30);
        FakeOccupant* street = made(sc4::kModelOccupantTypeNetwork, 31);
        FakeOccupant* hidden = made(sc4::kModelOccupantTypeRetainingWall, 32);
        host.networkFlags[street] = 0;
        two->leftOut = {hidden};
        one->leftOut = {hidden, street};
        const auto change = [maker](CountingFilter* filter) {
            cISC4OccupantFilter* information = filter;
            FakeMessage message;
            message.type = sc4::kMessageViewFilterChange;
            message.void2 = &information;
            maker->DoMessage(&message);
        };
        change(one);
        CHECK(host.wallModelCalls == 1 && wall->placeable->visible && !street->placeable->visible && !hidden->placeable->visible);
        // the terrain hiding asks the filter about the street alone, and an occupant that stays hidden costs its one question
        CHECK(one->asked[wall] == 1 && one->asked[hidden] == 1 && one->asked[street] == 2);
        CHECK(coordinator->calls == 1);
        coordinator->calls = 0;
        change(two);
        CHECK(host.wallModelCalls == 1);                      // tried for this view already, and it has none
        CHECK(street->placeable->visible && host.TerrainCellFlags(31, 40) == 3 && coordinator->calls == 2);
        coordinator->calls = 0;
        change(one);
        CHECK(!street->placeable->visible && host.TerrainCellFlags(31, 40) == 0 && coordinator->calls == 2);   // the street is told it went
        // a wall whose marks went (it changed) is tried again; one the running load still comes to is left to it, out of view only
        wall->placeable->zooms = wall->placeable->rotations = 0;
        change(two);
        CHECK(host.wallModelCalls == 2);
        FakeOccupant* far = made(sc4::kModelOccupantTypeRetainingWall, 41);
        FakeOccupant* near = made(sc4::kModelOccupantTypeRetainingWall, 40);
        maker->DoViewTranslationChange();                     // starts a load
        CHECK(loader->startCalls == 1 && maker->LoadRect().x1 >= 41);
        loader->comesFrom = 40;
        change(one);
        CHECK(host.wallModelCalls == 3 && near->placeable->zooms != 0 && far->placeable->zooms == 0 && far->placeable->visible);
        loader->comesFrom = 1000;
        change(two);
        CHECK(host.wallModelCalls == 4 && far->placeable->zooms != 0);
        // a save photographs the whole city: nothing is left to the load until its pictures are taken
        const auto unmade = [far] { far->placeable->zooms = far->placeable->rotations = 0; };
        loader->comesFrom = 40;
        unmade();
        FakeMessage picture;
        picture.type = sc4::kMessageRegionPictureBegin;
        maker->DoMessage(&picture);
        change(one);
        CHECK(host.wallModelCalls == 5 && far->placeable->zooms != 0);
        maker->EndWholeCityLoads();
        unmade();
        change(two);
        CHECK(host.wallModelCalls == 5 && far->placeable->zooms == 0);
        maker->Release();
        for (cISC4Occupant* occupant : occupants.occupants) {
            static_cast<FakeOccupant*>(occupant)->placeable->Release();
            occupant->Release();
        }
        first->Release();
        one->Release();
        two->Release();
        loader->Release();
        coordinator->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 10d. with the simulation thread on a changed view filter's walk goes in pieces, the view first, and ends as the whole one does ----
    {
        struct NoTicks final : platform::CityWorkerHooks {
            bool CanTick() override { return false; }
            double MsUntilTick() override { return 0; }
            std::uint32_t Tick(std::uint32_t) override { return 0; }
        } hooks;
        const auto run = [](bool pieces) {
            FakeHost host;
            FakeOccupantManager occupants;
            occupants.applyFilter = true;
            occupants.managerCells = 25;   // the host's 100 city cells
            auto* first = new FakeFilter();
            host.occupantManager = &occupants;
            host.viewFilter = first;
            host.defaultCellFlags = 0;
            sc4::SetModelMakerHost(&host);
            auto* maker = new sc4::cSC4ModelMaker();
            maker->Init();
            maker->DoPostCityInit();   // in view: the cells 20..40 by 30..50
            // in view, out of view, one that goes during the walk, a street that is shown, a building on two of the manager's cells
            std::vector<FakeOccupant*> made;
            const SC4CellRect places[5] = {{30, 40, 30, 40}, {2, 2, 2, 2}, {98, 98, 98, 98}, {60, 60, 60, 60}, {71, 70, 72, 70}};
            for (int i = 0; i < 5; ++i) {
                auto* occupant = new FakeOccupant();
                occupant->type = i == 3 ? sc4::kModelOccupantTypeNetwork : sc4::kModelOccupantTypeBuilding;
                occupant->cells = places[i];
                occupant->placeable = new FakePlaceable();
                occupant->placeable->models.push_back(new FakeModel());
                occupants.occupants.push_back(occupant);
                made.push_back(occupant);
            }
            host.networkFlags[made[3]] = 0;
            const auto change = [maker](FakeFilter* filter) {
                cISC4OccupantFilter* information = filter;
                FakeMessage message;
                message.type = sc4::kMessageViewFilterChange;
                message.void2 = &information;
                maker->DoMessage(&message);
            };
            const auto shown = [&made](int i) { return made[static_cast<std::size_t>(i)]->placeable->visible; };
            auto* all = new FakeFilter();
            auto* none = new FakeFilter();
            none->leftOut = {made[0], made[1], made[2], made[4]};
            change(all);
            while (maker->FilterWalkWaiting()) maker->FilterWalkPiece(1000.0);
            CHECK(shown(0) && shown(1) && shown(2) && shown(3) && host.TerrainCellFlags(60, 60) == 3);
            host.networkFlags[made[3]] = 0x4000;   // it hides no ground any more
            change(none);
            CHECK(maker->FilterWalkWaiting() == pieces && shown(0) == pieces);
            if (pieces) {
                int count = 0;
                while (shown(0) && ++count < 1000) CHECK(!maker->FilterWalkPiece(0.0));   // no time: a cell each
                CHECK(count > 1 && count <= 36 && shown(1) && host.TerrainCellFlags(60, 60) == 3);   // the view's 6 by 6 cells come first
                const auto viewWhole = [&] {   // no picture until they and the ground are: the piece that ends it says so
                    while (maker->ViewFilterWaits() && ++count < 1000) CHECK(maker->FilterWalkPiece(0.0) == !maker->ViewFilterWaits());
                };
                CHECK(maker->ViewFilterWaits());
                viewWhole();
                CHECK(count == 37 && shown(1) && maker->FilterWalkWaiting() && host.TerrainCellFlags(60, 60) != 3);
                host.networkFlags[made[3]] = 0;
                change(all);   // a second one before the first is over: the view waits again, then has the ground of the second
                CHECK(maker->ViewFilterWaits() && !shown(0));
                count = 0;
                viewWhole();
                CHECK(count == 37 && shown(0) && host.TerrainCellFlags(60, 60) == 3);
                host.networkFlags[made[3]] = 0x4000;
                change(none);
                occupants.occupants.erase(occupants.occupants.begin() + 2);
                CHECK(made[2]->refCount == 1);
                count = 0;
                while (maker->FilterWalkWaiting() && ++count < 1000) maker->FilterWalkPiece(0.0);
                CHECK(count == 627 && !maker->ViewFilterWaits() && shown(2));   // 625 cells, the ground, the end
                change(all);
                viewWhole();
                CHECK(!shown(1));
                host.focusX = host.focusZ = 40.0f;   // the view goes to the cell 2, 2 before the walk was there
                maker->WalkAroundView(4);
                CHECK(shown(1) && !shown(4));
                change(none);
                while (maker->ViewFilterWaits()) maker->FilterWalkPiece(0.0, 4);
                CHECK(!shown(1) && shown(0));   // and a walk begins where the view is
                CHECK(maker->FinishFilterWalk());
                change(all);
                FakeMessage picture;
                picture.type = sc4::kMessageRegionPictureBegin;
                maker->DoMessage(&picture);
                change(none);   // a save's picture has the whole city, whatever waited
                CHECK(!maker->FilterWalkWaiting() && !shown(1));
                maker->EndWholeCityLoads();
                change(all);
                change(none);
                const std::uint32_t ground = host.TerrainCellFlags(60, 60);
                host.networkFlags[made[3]] = 0;
                std::thread([&] { CHECK(!maker->FinishFilterWalk()); }).join();   // not for a save that the simulation thread writes
                CHECK(maker->FilterWalkWaiting() && host.TerrainCellFlags(60, 60) == ground);
                CHECK(maker->FinishFilterWalk() && !maker->FilterWalkWaiting() && host.TerrainCellFlags(60, 60) != ground);   // a save that keeps its old picture
                host.networkFlags[made[3]] = 0x4000;
                change(all);
                change(none);
                CHECK(maker->FinishFilterWalk() && !maker->FinishFilterWalk());
            }
            std::vector<std::uint32_t> result;
            for (int i : {0, 1, 3, 4}) result.push_back(made[static_cast<std::size_t>(i)]->flags << 1 | (shown(i) ? 1u : 0u));
            result.push_back(host.TerrainCellFlags(60, 60));
            maker->Release();
            for (FakeOccupant* occupant : made) {
                occupant->placeable->Release();
                occupant->Release();
            }
            for (FakeFilter* filter : {first, all, none}) filter->Release();
            sc4::SetModelMakerHost(nullptr);
            return result;
        };
        // ---- 10e. ... and so do the old models after a turn, those around the view ahead of its picture, and it ends as if all had gone at once ----
        struct City {
            enum { kInView, kNear, kFar, kTwoCells, kWall, kCar };
            const bool pieces;   // on a thread that is not the main one, with the simulation thread up; else as with the mod off
            FakeHost host;
            FakeOccupantManager occupants;
            FakeResourceManager resources;
            FakeResModel resource;
            FakeUtility utility;
            FakeLoader* loader = new FakeLoader();
            FakeFilter *first = new FakeFilter(), *all = new FakeFilter(), *some = new FakeFilter();
            sc4::cSC4ModelMaker* maker = nullptr;
            std::vector<FakeOccupant*> made;
            int rotation = 1;
            explicit City(bool inPieces) : pieces(inPieces) {
                occupants.applyFilter = true;
                occupants.managerCells = 25;
                resources.resource = &resource;
                host.occupantManager = &occupants;
                host.resources = &resources;
                host.viewFilter = first;
                host.loader = loader;
                host.shadowQuality = 0;
                host.focusX = 480.0f, host.focusZ = 640.0f;   // the cell 30, 40; in view: 28..32 by 38..42
                const float view[4] = {448.0f, 608.0f, 512.0f, 672.0f};
                std::copy_n(view, 4, host.groundRect);
                loader->margin = 100;
                sc4::SetModelMakerHost(&host);
                sc4::SetModelMakerUtility(&utility);
                SL::spRM = &resources;
                // a wall serves every rotation; a car is none of the model maker's, and its one model has no marks
                const SC4CellRect places[6] = {{30, 40, 30, 40}, {37, 47, 37, 47}, {90, 90, 90, 90}, {71, 70, 72, 70}, {3, 3, 3, 3}, {4, 4, 4, 4}};
                for (int i = 0; i < 6; ++i) {
                    auto* occupant = new FakeOccupant();
                    occupant->type = i == kWall ? sc4::kModelOccupantTypeRetainingWall : i == kCar ? 0xc7cc75f1u : sc4::kModelOccupantTypeBuilding;
                    occupant->cells = places[i];
                    occupant->flags = 1 | sc4::kOccupantFlagVisible;
                    occupant->placeable = new FakePlaceable();
                    occupants.occupants.push_back(occupant);
                    made.push_back(occupant);
                }
                maker = new sc4::cSC4ModelMaker();
                maker->Init();
                maker->DoPostCityInit();
                for (int i : {kWall, kCar}) Object(i).models.push_back(new FakeModel());
                for (int i = 0; i < 6; ++i) CHECK(Models(i) == 1 && Object(i).rotations == (i == kWall ? 0xfu : i == kCar ? 0u : 2u));
            }
            ~City() {
                maker->Release();
                for (FakeOccupant* occupant : made) {
                    occupant->placeable->Release();
                    occupant->Release();
                }
                for (FakeFilter* filter : {first, all, some}) filter->Release();
                loader->Release();
                sc4::SetModelMakerHost(nullptr);
                sc4::SetModelMakerUtility(nullptr);
                SL::spRM = nullptr;
            }
            City(const City&) = delete;
            City& operator=(const City&) = delete;
            FakePlaceable& Object(int i) const { return *made[static_cast<std::size_t>(i)]->placeable; }
            std::size_t Models(int i) const { return Object(i).models.size(); }
            bool Old(int i) const { return maker->HasOldModels(made[static_cast<std::size_t>(i)]); }
            void Do(const std::function<void()>& call) const { pieces ? std::thread(call).join() : call(); }
            void Turn(int to) {
                Do([&] {
                    int from[2] = {2, rotation}, now[2] = {2, to};
                    rotation = to;
                    for (std::uint32_t type : {sc4::kMessageViewZoomRotation, sc4::kMessageViewZoomRotationDeferred}) {
                        FakeMessage message;
                        message.type = type;
                        message.void1 = from;
                        message.void2 = now;
                        maker->DoMessage(&message);
                    }
                });
            }
            void Tell(std::uint32_t type, int i, std::uint64_t data2 = 1) {
                Do([&] {
                    FakeMessage message;
                    message.type = type;
                    message.void1 = static_cast<cISC4Occupant*>(made[static_cast<std::size_t>(i)]);
                    message.data2 = data2;
                    message.data3 = type == sc4::kMessageOccupantHighlight ? 1 : made[static_cast<std::size_t>(i)]->type;
                    maker->DoMessage(&message);
                });
            }
            void Filter(FakeFilter* filter) {
                Do([&] {
                    cISC4OccupantFilter* information = filter;
                    FakeMessage message;
                    message.type = sc4::kMessageViewFilterChange;
                    message.void2 = &information;
                    maker->DoMessage(&message);
                });
            }
            void Around(int reach) { Do([&] { maker->WalkAroundView(reach); }); }
            int Pieces(int most) {   // no time: a cell each
                int count = 0;
                Do([&] { while (maker->FilterWalkWaiting() && count < most) ++count, maker->FilterWalkPiece(0.0); });
                return count;
            }
            void Load() {   // what the loader's own filter lets through
                Do([&] {
                    for (cISC4Occupant* occupant : occupants.occupants) {
                        const cISC43DPlaceableObject* object = occupant->GetPlaceableObject();
                        if (occupant != made[kCar] && ((object->GetRotationsCreatedFor() >> rotation & 1) == 0 || (object->GetZoomLevelsCreatedFor() >> 2 & 1) == 0))
                            maker->LoadOccupantModelsForZoomAndRotation(occupant, 2, rotation);
                    }
                });
            }
            std::vector<std::uint32_t> State() {   // when all is walked and loaded
                Pieces(1000);
                CHECK(!maker->FilterWalkWaiting() && !maker->TurnWaits());
                Load();
                std::vector<std::uint32_t> state;
                for (int i = 0; i < 6; ++i) {
                    CHECK(!Old(i));
                    const FakePlaceable& object = Object(i);
                    for (std::uint32_t value : {static_cast<std::uint32_t>(Models(i)), object.rotations, object.zooms, object.visible ? 1u : 0u, made[static_cast<std::size_t>(i)]->flags}) state.push_back(value);
                }
                for (const auto& [cell, flags] : host.cellFlags) state.push_back(flags);
                return state;
            }
        };
        const auto turns = [](bool pieces) {
            std::vector<std::vector<std::uint32_t>> ends;
            const auto rotating = {City::kInView, City::kNear, City::kFar, City::kTwoCells};
            {   // one turn: what the picture may show first, then the rest; nothing is to be drawn anew for it, and no ground is asked
                City city(pieces);
                city.Turn(2);
                CHECK(city.maker->TurnWaits() == pieces && city.Models(City::kWall) == 1 && city.Models(City::kCar) == 1);
                for (int i : rotating) CHECK(city.Models(i) == (pieces ? 1u : 0u) && city.Old(i) == pieces);
                city.Around(8);
                CHECK(city.Models(City::kInView) == 0 && city.Models(City::kNear) == 0);
                CHECK(city.Old(City::kFar) == pieces && city.Old(City::kTwoCells) == pieces && city.maker->TurnWaits() == pieces);
                city.host.setCellFlags.clear();
                if (pieces) {
                    city.Do([&] { while (city.maker->FilterWalkWaiting()) CHECK(!city.maker->FilterWalkPiece(1000.0)); });
                }
                CHECK(city.Models(City::kFar) == 0 && city.Models(City::kTwoCells) == 0 && city.Models(City::kWall) == 1 && city.Models(City::kCar) == 1 && city.host.setCellFlags.empty());
                ends.push_back(city.State());
            }
            for (int last : {3, 1}) {   // two in a row, and there and back
                City city(pieces);
                city.Turn(2);
                if (last == 3 && pieces) {   // the view's 2 by 2 cells first
                    CHECK(city.Pieces(3) == 3 && city.Old(City::kFar) && city.Old(City::kTwoCells) && city.Pieces(1) == 1 && !city.Old(City::kInView));
                }
                city.Around(8);
                for (int i : {City::kInView, City::kNear}) city.Do([&] { city.maker->LoadOccupantModelsForZoomAndRotation(city.made[static_cast<std::size_t>(i)], 2, 2); });
                city.Pieces(40);
                city.Turn(last);
                CHECK(city.Old(City::kInView) == pieces);   // the one between
                if (pieces) CHECK(city.Models(City::kFar) == 1 && city.Old(City::kFar) == (last == 3));   // of the first: right again
                ends.push_back(city.State());
            }
            {   // whatever happens to an occupant whose cell waits
                City city(pieces);
                s3d::cIS3DModelInstance* const old = city.Object(City::kFar).models[0];
                old->AddRef();   // no new one gets its address
                city.Turn(2);
                city.Load();   // the loader comes first: new ones, not the old ones turned
                CHECK(city.Models(City::kFar) == 1 && city.Object(City::kFar).models[0] != old && !city.Old(City::kFar));
                old->Release();
                city.Turn(3);
                CHECK(city.Old(City::kInView) == pieces);
                city.Pieces(300);
                city.made[City::kFar]->cells = {30, 40, 30, 40};   // where the walk has been
                city.Tell(sc4::kMessageOccupantMoved, City::kFar);
                CHECK(city.Models(City::kFar) == 0);
                city.Tell(sc4::kMessageOccupantMoved, City::kCar);
                CHECK(city.Models(City::kCar) == 1);
                city.Tell(sc4::kMessageOccupantHighlight, City::kTwoCells);
                CHECK(city.Models(City::kTwoCells) == 0);
                city.Load();
                city.Turn(2);
                city.Tell(sc4::kMessageOccupantInitialized, City::kInView);   // as if it came now: it has the new ones
                CHECK(city.Models(City::kInView) == 1 && !city.Old(City::kInView));
                // it goes out of the lists, and its message comes when the walk is over
                auto& list = city.occupants.occupants;
                list.erase(std::find(list.begin(), list.end(), city.made[City::kTwoCells]));
                city.Pieces(1000);
                CHECK(city.Old(City::kTwoCells) == pieces);
                city.Tell(sc4::kMessageOccupantRemovedFromManager, City::kTwoCells);
                CHECK(city.Models(City::kTwoCells) == 0 || !pieces);
                list.push_back(city.made[City::kTwoCells]);
                city.Tell(sc4::kMessageOccupantInserted, City::kTwoCells);
                ends.push_back(city.State());
            }
            {   // a building goes up whose cell waits: the message names it by its own interface, not as an occupant
                City city(pieces);
                city.Turn(2);
                FakeBuildingOccupant building;
                building.occupant = city.made[City::kFar];
                building.completion = 0.5f;
                CHECK(city.Old(City::kFar) == pieces);
                city.Object(City::kFar).overlaysVisible = true;
                city.Do([&] {
                    FakeMessage message;
                    message.type = sc4::kMessageBuildingCompletionChanged;
                    message.void1 = static_cast<sc4::cISC4BuildingOccupant*>(&building);
                    city.maker->DoMessage(&message);
                });
                CHECK(city.Models(City::kFar) == 0 && building.refs == 1);
                CHECK(!city.Object(City::kFar).overlaysVisible);   // unfinished: none, with the mod off as with it
                ends.push_back(city.State());
            }
            for (bool turnFirst : {false, true}) {   // the view's filter changes too
                City city(pieces);
                city.some->leftOut = {city.made[City::kFar], city.made[City::kNear]};
                city.host.networkFlags[city.made[City::kFar]] = 0;
                if (turnFirst) city.Turn(2);
                else city.Filter(city.some);
                city.Pieces(10);
                if (turnFirst) city.Filter(city.some);
                else city.Turn(2);
                city.Around(8);
                CHECK(city.maker->FilterWalkWaiting() == pieces && !city.Old(City::kInView) && city.Object(City::kFar).visible == pieces && city.Old(City::kFar) == pieces);
                ends.push_back(city.State());
                CHECK(!city.Object(City::kFar).visible && city.Object(City::kInView).visible);
            }
            if (pieces) {   // every road gets another look: the walk makes its models anew, the view first, and hides no turn; or the whole change does
                for (bool whole : {false, true}) {
                    City city(pieces);
                    city.Turn(2);
                    city.State();   // that load goes on, and has yet to come to every cell: no look waits for it
                    if (!whole) city.loader->comesFrom = 0;
                    s3d::cIS3DModelInstance* old[2] = {city.Object(City::kInView).models[0], city.Object(City::kFar).models[0]};
                    for (s3d::cIS3DModelInstance* model : old) model->AddRef();   // no new one gets its address
                    city.Do([&] { CHECK(city.maker->LooksLater()); });
                    for (int i : rotating) city.Object(i).rotations = 0;
                    city.Filter(city.all);
                    CHECK(city.Old(City::kInView) && city.Models(City::kFar) == 1 && city.maker->ViewFilterWaits() && !city.maker->TurnWaits());
                    if (whole) {
                        const platform::ParkScope park;
                        CHECK(!city.maker->LooksLater());
                        city.Filter(city.some);
                    } else {
                        while (city.maker->ViewFilterWaits()) city.Pieces(1);
                        CHECK(city.Models(City::kInView) == 1 && city.Object(City::kInView).models[0] != old[0] && city.Object(City::kInView).visible);
                        CHECK(city.Old(City::kFar) && city.Object(City::kFar).models[0] == old[1]);
                        city.Around(100);   // the view goes there ahead of the walk
                    }
                    for (int i : rotating) CHECK(!city.Old(i) && city.Models(i) == 1 && city.Object(i).rotations == 4 && city.Object(i).visible);
                    CHECK(city.Object(City::kFar).models[0] != old[1] && city.Models(City::kWall) == 1);
                    for (s3d::cIS3DModelInstance* model : old) model->Release();
                }
            } else {
                City city(pieces);
                CHECK(!city.maker->LooksLater() && !city.maker->FilterWalkWaiting());   // each road tells its own change, as ever
            }
            if (pieces) {   // a turn, the pipe view and a scroll, one right behind the other: each road in a picture has one model, see-through and turned
                City city(pieces);
                sc4::SetNetworkModelFactory([](cISC4Occupant* occupant, int, int turned, s3d::cIS3DModelInstance** out, int) {
                    auto* model = new FakeModel();
                    model->attributes.shade[3] = occupant->AsNetworkOccupant()->Corner(0).color[3];
                    model->sortValue = static_cast<std::uint32_t>(turned);
                    out[0] = model;
                    return 1;
                });
                sc4::SetNetworkViewDependence([](cISC4Occupant* occupant) { return occupant->AsNetworkOccupant()->PieceId() != 0; });   // every second one
                // the first view's edge, the new view's middle and edge, which the load has yet to come to, and one that no picture shows
                const float at[4][2] = {{37, 47}, {60, 60}, {67, 53}, {90, 20}};
                sc4::cSC4NetworkOccupant* roads[8];
                FakeModel* old[8];
                const auto shown = [&roads](int i) { return static_cast<FakePlaceable*>(roads[i]->GetPlaceableObject()); };
                for (int i = 0; i < 8; ++i) {
                    const float x = at[i / 2][0] * 16, z = at[i / 2][1] * 16, corners[4][3] = {{x, 0, z}, {x, 0, z + 16}, {x + 16, 0, z + 16}, {x + 16, 0, z}};
                    roads[i] = new sc4::cSC4NetworkOccupant();
                    roads[i]->AddRef();
                    roads[i]->Init(corners);
                    roads[i]->SetQuadDraw(static_cast<std::uint32_t>(i % 2), 0);
                    roads[i]->SetFlag(1 | sc4::kOccupantFlagVisible);
                    auto* object = new FakePlaceable();
                    roads[i]->SetPlaceableObject(object);
                    object->Release();
                    city.occupants.occupants.push_back(roads[i]);
                    city.maker->LoadOccupantModelsForZoomAndRotation(roads[i], 2, 1);
                    old[i] = static_cast<FakeModel*>(object->models.at(0));
                    old[i]->AddRef();
                }
                city.loader->comesFrom = 0;
                city.Turn(2);
                city.Do([&] {   // as sc4/UndergroundCustomView.cpp
                    CHECK(city.maker->LooksLater());
                    for (sc4::cSC4NetworkOccupant* road : roads) {
                        road->MarkTranslucent(true, 0x40);
                        road->GetPlaceableObject()->SetRotationsCreatedFor(0);
                    }
                });
                city.Filter(city.all);
                city.Tell(0x6ab97795, 0);   // the view's own message, which comes behind the command: the walk has only begun
                CHECK(city.occupants.lastType == sc4::kModelOccupantTypeNetwork);
                const auto scroll = [&city](float x, float z) {
                    city.host.focusX = x * 16, city.host.focusZ = z * 16;
                    const float view[4] = {(x - 2) * 16, (z - 2) * 16, (x + 2) * 16, (z + 2) * 16};
                    std::copy_n(view, 4, city.host.groundRect);
                    city.Do([&] {
                        FakeMessage message;
                        message.type = sc4::kMessageViewTranslation;
                        city.maker->DoMessage(&message);
                    });
                };
                const auto right = [&](int i) {
                    const FakePlaceable& object = *shown(i);
                    const auto* model = object.models.size() == 1 ? static_cast<const FakeModel*>(object.models[0]) : nullptr;
                    return model && model != old[i] && old[i]->refCount == 1 && object.visible && model->attributes.shade[3] == 0x40 && model->sortValue == 2;
                };
                scroll(60, 60);
                while (city.maker->ViewFilterWaits()) city.Pieces(1);   // no picture till then (app/NativeSimThread.cpp)
                city.Around(8);
                for (int i : {2, 3, 4, 5}) CHECK(right(i));
                CHECK(city.maker->FilterWalkWaiting() && shown(6)->models.at(0) == old[6]);
                scroll(30, 40);   // and back, ahead of the walk
                city.Around(8);
                CHECK(right(0) && right(1));
                city.Pieces(1000);
                for (int i = 0; i < 8; ++i) CHECK(right(i));
                city.occupants.occupants.resize(city.occupants.occupants.size() - 8);
                for (int i = 0; i < 8; ++i) roads[i]->Release(), old[i]->Release();
                sc4::SetNetworkModelFactory(nullptr);
                sc4::SetNetworkViewDependence(nullptr);
            }
            {   // the filter's change is made whole: so is the rest of the turn
                City city(pieces);
                city.Turn(2);
                {
                    const platform::ParkScope park;
                    city.Filter(city.all);
                }
                CHECK(!city.maker->FilterWalkWaiting() && !city.Old(City::kFar) && !city.Old(City::kTwoCells));
                ends.push_back(city.State());
            }
            for (bool picture : {false, true}) {   // a save by the main thread, and a picture of the region
                City city(pieces);
                city.Turn(2);
                if (pieces) city.Do([&] { CHECK(!city.maker->FinishFilterWalk() && city.maker->TurnWaits()); });
                if (picture) {
                    FakeMessage message;
                    message.type = sc4::kMessageRegionPictureBegin;
                    city.maker->DoMessage(&message);
                } else {
                    CHECK(!city.maker->FinishFilterWalk());   // nothing is to be drawn anew
                }
                CHECK(!city.maker->FilterWalkWaiting());
                for (int i : rotating) CHECK(city.Models(i) == 0);
                city.Load();
                city.Object(City::kFar).rotations = 1;   // from here on a load turns what serves both views, as ever
                const s3d::cIS3DModelInstance* const model = city.Object(City::kFar).models[0];
                city.Load();
                CHECK(city.Models(City::kFar) == 1 && city.Object(City::kFar).models[0] == model && city.Object(City::kFar).rotations == 4);
                city.maker->EndWholeCityLoads();
                ends.push_back(city.State());
            }
            return ends;
        };
        const std::vector<std::uint32_t> whole = run(false);
        const auto wholeTurns = turns(false);
        platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
        CHECK(run(true) == whole && whole.back() == 0);
        CHECK(turns(true) == wholeTurns);
        {   // the main thread's own turn waits for nothing
            City city(false);
            city.Turn(2);
            CHECK(!city.maker->FilterWalkWaiting() && city.Models(City::kFar) == 0 && city.Models(City::kInView) == 0);
        }
        platform::CityShutdownRelease();
    }

    // ---- 11. ApplyStateEffectToModels dispatch --------------------------------------------------------------
    {
        FakeHost host;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->placeable = placeable;
        // every type is accepted; nothing crashes without a texture factory
        CHECK(maker->ApplyStateEffectToModels(occupant, sc4::kModelOccupantTypeBuilding, 0));
        CHECK(maker->ApplyStateEffectToModels(occupant, sc4::kModelOccupantTypeProp, 2));
        CHECK(maker->ApplyStateEffectToModels(occupant, sc4::kModelOccupantTypeNetwork, 1));
        CHECK(maker->ApplyStateEffectToModels(occupant, sc4::kModelOccupantTypeFoundation, 1));
        CHECK(maker->ApplyStateEffectToModels(occupant, 0x1234, 1));
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 2);
        maker->RebuildDynamicTexture(0);
        maker->RebuildDynamicTexture(4);
        maker->RebuildDynamicTexture(5);   // out of range
        CHECK(maker->DynamicTexture(0) == nullptr);
        maker->Release();
        occupant->Release();
        placeable->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 11b. the state textures on the materials (model-maker.md 9.1, 11.2, 12.4) ---------------------------
    {
        FakeHost host;
        host.viewZoom = 4;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->placeable = placeable;
        auto* model = new FakeModel();
        model->meshes = new s3d::cS3DMeshAndMaterial();
        model->meshes->AddRef();
        model->meshes->Materials().resize(2);
        const auto material = [&](int i) {
            s3d::cS3DMaterial m;
            std::memcpy(&m, model->meshes->Materials()[static_cast<std::size_t>(i)].data(), sizeof m);
            return m;
        };
        for (int i = 0; i < 2; ++i) {   // two one-layer textured materials (bindings 0x1110 / 0x2220)
            s3d::cS3DMaterial m;
            m.layerCount = 1;
            m.layers[0].textureId = 0x1000u * static_cast<std::uint32_t>(i + 1);
            m.layers[0].texture = 0x1110u * static_cast<std::uint64_t>(i + 1);
            std::memcpy(model->meshes->Materials()[static_cast<std::size_t>(i)].data(), &m, sizeof m);
        }
        placeable->models.push_back(model);

        // abandoned (condition 2 = dynamic texture 0): 0x294ecdd0 + zoom, the grime on every material's second layer
        host.dynamicBinding = 0xabc0;
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 2);
        CHECK(host.dynamicInstance == 0x294ecdd4u && (host.dynamicTint >> 24) == 0xffu);
        for (int i = 0; i < 2; ++i) {
            const s3d::cS3DMaterial m = material(i);
            CHECK(m.layerCount == 2 && m.layers[1].texture == 0xabc0 && m.layers[1].used == 2 && m.layers[1].pad16 == 1);
            CHECK(m.layers[1].scale == 50.0f && m.layers[1].sampler[0] == 3 && m.layers[1].sampler[2] == 1);
        }
        CHECK(host.rendererChanges == 1);
        // burnt (condition 4 = dynamic texture 4): 0x894fd650 + zoom
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 4);
        CHECK(host.dynamicInstance == 0x894fd654u);
        // a normal state restores the static textures
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 1);
        CHECK(material(0).layerCount == 1 && material(0).layers[1].texture == 0 && host.rendererChanges == 3);
        // nothing to restore: no change is sent
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 1);
        CHECK(host.rendererChanges == 3);
        // the night swap: a material whose texture has a +0x8000 twin shows it, the other stays static
        host.swapped[0x1110] = 0x9990;
        CHECK(sc4::cSC4ModelMaker::SwapTexturesByOffset(placeable, 0x8000));
        CHECK(host.swapDelta == 0x8000);
        CHECK(material(0).layerCount == 2 && material(0).layers[1].texture == 0x9990 && material(0).layers[1].textureId == 0x9000);
        CHECK(material(0).layers[1].sampler[0] == 2 && material(0).layers[1].sampler[2] == 0 && material(0).layers[1].pad16 == 0);
        CHECK(material(1).layerCount == 1);
        CHECK(sc4::cSC4ModelMaker::RestoreStaticTextures(placeable) && material(0).layerCount == 1);
        // an exemplar that keeps its models (0x09f00e59) is left alone
        occupant->hasProperties = true;
        occupant->properties.AddRef();
        sc4::cSCPropertyHelp::SetPropertyValue(occupant->AsPropertyHolder(), 0x09f00e59, true);
        maker->ApplyLotStateEffect(occupant, sc4::kModelOccupantTypeBuilding, 2);
        CHECK(material(0).layerCount == 1);

        maker->Release();
        occupant->Release();
        placeable->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 12. the persistence handshake ----------------------------------------------------------------------
    {
        FakeHost host;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        // Write starts with version 2 and then writes the four cached view words, the city rectangle and +0x58
        FakeOStream out;
        host.viewZoom = 2;
        host.viewRotation = 1;
        CHECK(maker->Write(out));
        CHECK(!out.calls.empty());
        CHECK(out.calls[0].first == 'h' && out.calls[0].second == 2);
        // the four ints after the (null) renderer reference and before the rectangle
        CHECK(out.calls.size() >= 10);
        int intCount = 0;
        for (std::size_t i = 1; i < out.calls.size() && intCount < 4; ++i) {
            if (out.calls[i].first == 'i') ++intCount;
        }
        CHECK(intCount == 4);
        // a failed stream makes Write report failure
        out.error = true;
        CHECK(!maker->Write(out));
        // Read only accepts version 2
        FakeIStream in;
        in.version = 3;
        CHECK(!maker->Read(in));
        in.version = 2;
        // version 2 is accepted; the original never checks the individual reads, only the stream's error flag, so a
        // stream that answers nothing still reports success (quirk kept)
        CHECK(maker->Read(in));
        maker->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 12b. CreateOccupantShadow: the textured meshes of the model become decals on the land overlay ----------
    {
        FakeHost host;
        FakeResourceManager resources;
        FakeResModel* resource = new FakeResModel();
        resource->bounds.max[0] = 16; resource->bounds.max[1] = 8; resource->bounds.max[2] = 16;
        s3d::ShadowMeshData textured;
        textured.points = {{0, 0, 0}, {1, 0, 0}, {0, 0, 1}};
        textured.uvs = {{0, 0}, {1, 0}, {0, 1}};
        textured.textureLayers = 1;
        textured.texture = 0x1234;
        resource->shadowMeshes = {textured};
        resources.resource = resource;
        host.resources = &resources;
        FakeUtility utility;
        sc4::SetModelMakerHost(&host);
        sc4::SetModelMakerUtility(&utility);
        SL::spRM = &resources;
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        auto* placeable = new FakePlaceable();
        auto* occupant = new FakeOccupant();
        occupant->type = 0x2890d4de;
        occupant->placeable = placeable;
        CHECK(maker->CreateOccupantShadow(occupant, 2, 1));
        CHECK(host.overlay.adds == 1 && host.overlay.lastTexture == 0x1234 && host.overlay.lastCount == 3);
        CHECK(resources.lastKey.type == 0x11111111 && resources.lastKey.group == 0x22222222 && resources.lastKey.instance == 0x33333333);
        CHECK(host.overlay.lastBox.max[1] > 7.0f);   // quality 5 passes the model's own box
        // too small on screen: no shadow, no decal
        host.shadowMinimum = 100.0f;
        CHECK(!maker->CreateOccupantShadow(occupant, 2, 1) && host.overlay.adds == 1);
        // an occupant that is neither a building, prop, flora nor the shadow type casts none
        host.shadowMinimum = 0.0f;
        occupant->type = 5;
        CHECK(!maker->CreateOccupantShadow(occupant, 2, 1) && host.overlay.adds == 1);
        maker->Release();
        occupant->Release();
        placeable->Release();
        delete resource;
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- 13. the placeholder instance ids ----------------------------------------------------------------
    {
        FakeHost host;
        FakeResourceManager resources;
        FakeResModel* resource = new FakeResModel();
        resources.resource = resource;
        host.resources = &resources;
        sc4::SetModelMakerUtility(nullptr);
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        // without a resource manager there is no placeholder
        auto* occupant = new FakeOccupant();
        CHECK(maker->CreatePlaceHolderModelInstance(occupant, 2, 1, 0, false) == nullptr);
        maker->Release();

        // Windows 0x0048f920: base by the footprint's longer side, + zoom * 0x100 + ((rotation * 3 + facing) % 4) * 0x10;
        // a model that turns with its object leaves the facing out.
        FakeUtility utility;
        utility.property1Formula = true;
        sc4::SetModelMakerUtility(&utility);
        SL::spRM = &resources;
        maker = new sc4::cSC4ModelMaker();
        maker->Init();
        struct Case { int sizeX, sizeZ, zoom, rotation, facing; bool lit; std::uint32_t instance; };
        const Case cases[] = {
            {0, 0, 0, 0, 0, false, 0x2a0e0000}, {1, 0, 4, 0, 0, false, 0x2a0e0400}, {2, 1, 3, 0, 0, false, 0x2a0c0300},
            {1, 3, 2, 0, 0, false, 0x2a0b0200}, {4, 4, 1, 0, 0, false, 0x2a0a0100}, {9, 2, 0, 0, 0, false, 0x2a0a0000},
            {0, 0, 2, 1, 0, false, 0x2a0e0230}, {0, 0, 2, 1, 2, false, 0x2a0e0210}, {0, 0, 2, 1, 2, true, 0x2a0e0230},
            {0, 0, 5, 3, 3, false, 0x2a0e0500}, {0, 0, 5, 2, 1, true, 0x2a0e0520},
        };
        for (const Case& c : cases) {
            occupant->cells = SC4CellRect{10, 20, 10 + c.sizeX, 20 + c.sizeZ};
            s3d::cIS3DModelInstance* instance =
                maker->CreatePlaceHolderModelInstance(occupant, c.zoom, c.rotation, c.facing, c.lit);
            CHECK(instance != nullptr);
            if (instance) instance->Release();
            CHECK(resources.lastKey.type == 0x5ad0e817 && resources.lastKey.group == 0xbadb57f1);
            CHECK(resources.lastKey.instance == c.instance);
        }
        maker->Release();
        SL::spRM = nullptr;
        sc4::SetModelMakerUtility(nullptr);
        occupant->Release();
        delete resource;
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- a save: the model maker hears the save-started message before the city's stand-in -----------------
    {
        // the stand-in does what the region picture pass does first: it asks for zoom 0, rotation 0
        struct Pictures final : cIGZMessageTarget2 {
            sc4::cSC4ModelMaker* maker = nullptr;
            FakeLoader* loader = nullptr;
            int drawn = 0;
            bool loadLeftToTheBackground = false;
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return 1; }
            std::uint32_t Release() override { return 1; }
            bool DoMessage(cIGZMessage2*) override {
                ++drawn;
                const int starts = loader->startCalls;
                maker->DoZoomAndRotationChange(2, 1, 0, 0);
                loadLeftToTheBackground = loader->startCalls != starts;
                return true;
            }
        } pictures;
        cGZMessageServer2 server;
        FakeHost host;
        host.server = &server;
        FakeFilter* viewFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        FakeOccupantManager manager;
        host.occupantManager = &manager;
        FakeLoader* loader = new FakeLoader();
        host.loader = loader;
        sc4::SetModelMakerHost(&host);
        auto* maker = new sc4::cSC4ModelMaker();
        maker->AddRef();   // the view's: the server's references go when the maker shuts down
        pictures.maker = maker;
        pictures.loader = loader;
        server.AddNotification(&pictures, sc4::kMessageCityLoaded);      // an earlier city's Init
        server.RemoveNotification(&pictures, sc4::kMessageCityLoaded);   // and its shutdown
        maker->Init();                                  // this city's view makes its model maker,
        maker->DoPostCityInit();
        server.AddNotification(&pictures, sc4::kMessageCityLoaded);      // then the city's Init
        FakeMessage saveStarted;
        saveStarted.type = sc4::kMessageCityLoaded;   // the save-started message
        server.MessageSend(&saveStarted);
        CHECK(pictures.drawn == 1);
        CHECK(!pictures.loadLeftToTheBackground);
        maker->Shutdown();
        maker->Release();
        viewFilter->Release();
        loader->Release();
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- built-in mod "lotfill": its pieces, in no manager (app/NativeLotFill.h) ---------------------------------
    {
        FakeHost host;
        FakeOccupantManager occupants;   // empty
        FakeResourceManager resources;
        FakeResModel resource;
        FakeUtility utility;
        resources.resource = &resource;
        host.occupantManager = &occupants;
        host.resources = &resources;
        auto* viewFilter = new FakeFilter();
        host.viewFilter = viewFilter;
        host.shadowQuality = 0;
        host.focusX = 480.0f, host.focusZ = 640.0f;   // the cell 30, 40
        sc4::SetModelMakerHost(&host);
        sc4::SetModelMakerUtility(&utility);
        SL::spRM = &resources;
        auto* maker = new sc4::cSC4ModelMaker();
        maker->Init();
        maker->DoPostCityInit();
        struct Drawn final : sc4::IPlaceableHost {   // the lawns in the renderer: only they are in the game's own placeable object here
            int models = 0;
            bool AddModelToRenderer(sc4::cIS3DModelInstance*) override { return ++models != 0; }
            void RemoveModelFromRenderer(sc4::cIS3DModelInstance*) override { --models; }
            void RemoveOverlay(std::uint32_t) override {}
            void SetOverlayVisible(std::uint32_t, bool) override {}
        } lawns;
        sc4::SetPlaceableHost(&lawns);
        FakeOccupant* made[3] = {};   // by the object's id: a tree, an animated prop, and a tree far from the middle
        for (FakeOccupant*& one : made) {
            one = new FakeOccupant();
            one->type = sc4::kModelOccupantTypeBuilding;   // the type with models for one zoom and rotation
            one->flags = sc4::kOccupantFlagVisible;
            one->placeable = new FakePlaceable();
        }
        made[1]->hasProperties = true;
        made[1]->properties.AddProperty(0xea123cef, std::uint32_t{1}, true);
        const auto make = [&](const sc4::lotfill::Object& object, int x, int z) {
            made[object.id]->cells = SC4CellRect{x, z, x, z};
            made[object.id]->AddRef();
            return static_cast<sc4::cISC4Occupant*>(made[object.id]);
        };
        const auto shown = [&](int which) { return made[which]->placeable->models.size(); };
        native::LotFillPieces pieces;
        for (int i = 0; i < 2; ++i) {
            sc4::lotfill::FillCell plan;
            plan.x = 33 - 3 * i, plan.z = 40, plan.lawn = i ? 0x1234 : 0;
            plan.objects.resize(i + 1);
            plan.objects[0].id = i ? 0 : 2;
            if (i) plan.objects[1].id = 1;
            pieces.Plan(std::move(plan), maker);
        }
        const native::LotFillPieces::Cells view{28, 38, 32, 42};
        const auto inTime = [] { return false; };
        const auto atOnceUp = [] { return true; };
        pieces.Show(*maker, 1, 1, view, make, inTime);   // far out: nothing, so nothing in a save's region picture
        CHECK(lawns.models == 0 && shown(0) == 0);
        pieces.Show(*maker, 2, 1, view, make, atOnceUp);   // an object a tick, the middle of the view first
        CHECK(lawns.models == 1 && shown(0) == 0 && shown(2) == 0);
        pieces.Show(*maker, 2, 1, view, make, atOnceUp);
        CHECK(shown(0) == 1 && shown(2) == 0);
        pieces.Show(*maker, 2, 1, view, make, inTime);
        CHECK(shown(2) == 1 && pieces.Waiting() == 0 && pieces.Count().models == 3);
        CHECK(shown(0) == 1 && (made[0]->placeable->models[0]->GetProperties() & s3d::kModelNotPicked));   // a click goes through it
        CHECK(shown(1) == 0 && made[1]->placeable->zooms == 0 && made[1]->refCount == 1);   // an animated one is left out, before it has a model
        const auto nothingLeft = [&] { return lawns.models == 0 && shown(0) == 0 && shown(2) == 0 && made[0]->refCount == 1 && made[2]->refCount == 1; };
        pieces.Heard(sc4::kMsgCameraZoomRotationChanged, maker);   // all of it goes with the message, before any tick
        CHECK(nothingLeft());
        pieces.Show(*maker, 3, 2, view, make, inTime);   // and comes back for the new zoom
        CHECK(lawns.models == 1 && shown(0) == 1 && made[0]->placeable->zooms == 1u << 3 && made[0]->placeable->rotations == 1u << 2);
        std::vector<std::uint8_t> preferences(0x1000);
        const auto tick = [&](std::uint8_t detail) {   // City Detail, changed while the city is open
            preferences[0xf16] = detail;
            if (pieces.Allowed(preferences.data(), maker)) pieces.Show(*maker, 3, 2, view, make, inTime);
        };
        tick(1);
        CHECK(nothingLeft());
        tick(3);
        CHECK(lawns.models == 1 && shown(0) == 1 && shown(2) == 1);
        pieces.Clear(maker);
        CHECK(nothingLeft() && pieces.places.empty());
        for (FakeOccupant* one : made) {
            one->placeable->Release();
            one->Release();
        }

        // A cell that the power simulator's look-up names (a pole, a wire over it, a pylon) stays empty; the open strip goes on around it.
        const auto filled = [](bool wired) {
            sc4::lotfill::Map map;
            map.width = map.depth = 16;
            map.cells.resize(16 * 16);
            map.heights.assign(17 * 17, 300.0f);
            for (int i = 0; i < 16 * 16; ++i)
                if (i % 16 != 8) map.cells[i] = {sc4::lotfill::Ground::Lot, sc4::lotfill::Kind::House2};
            FakeOccupant occupant;
            native::ReadOccupant(map, {0, 0, 15, 15}, occupant, [wired](sc4::cISC4Occupant*, int& x, int& z) { return x = 8, z = 5, wired; });
            bool there = false, beside = false;
            for (const sc4::lotfill::Piece& piece : sc4::lotfill::Fill(map))
                for (const sc4::lotfill::FillCell& cell : piece.cells) (cell.z == 5 ? there : beside) |= cell.lawn || !cell.objects.empty();
            return std::pair(there, beside);
        };
        CHECK(filled(false) == std::pair(true, true));
        CHECK(filled(true) == std::pair(false, true));

        // A prop leaves its cell empty; a visual effect does not: a building site's sparks fly to other cells and no message tells it.
        for (const bool effect : {false, true}) {
            sc4::lotfill::Map map;
            map.width = map.depth = 4;
            map.cells.resize(4 * 4);
            FakeOccupant prop;
            prop.type = sc4::kModelOccupantTypeProp;
            prop.position[0] = prop.position[2] = 24.0f;
            prop.visualEffect = effect;
            native::ReadOccupant(map, {0, 0, 3, 3}, prop, [](sc4::cISC4Occupant*, int&, int&) { return false; });
            CHECK(map.cells[1 * 4 + 1].planted == !effect && prop.refCount == 1);
        }

        // What the city's messages tell of is read again on the next tick, and laid out as a whole new fill would be; the rest stays as it stands.
        {
            sc4::lotfill::Map city;   // three rows of open land between rows of lots
            city.width = city.depth = 48;
            city.heights.assign(49 * 49, 300.0f);
            for (int i = 0; i < 48 * 48; ++i) {
                sc4::lotfill::Cell& cell = city.cells.emplace_back();
                if (i / 48 != 20 && i / 48 != 24 && i / 48 != 40) cell = {sc4::lotfill::Ground::Lot, sc4::lotfill::Kind(1 + i / 3 % 10)};
            }
            const auto read = [&](sc4::lotfill::Map& map, const native::LotFillCells& cells) {
                for (int z = cells.z0; z <= cells.z1; ++z)
                    for (int x = cells.x0; x <= cells.x1; ++x) map.cells[z * 48 + x] = city.cells[z * 48 + x];
                for (int z = cells.z0; z <= cells.z1 + 1; ++z)
                    for (int x = cells.x0; x <= cells.x1 + 1; ++x) map.heights[z * 49 + x] = city.heights[z * 49 + x];
            };
            native::LotFillFollower follower(48, 48);
            const auto tick = [&] {
                CHECK(follower.Step(pieces, maker, read, inTime) && !follower.Busy());
                std::size_t cells = 0;
                for (const sc4::lotfill::Piece& piece : sc4::lotfill::Fill(city))
                    for (const sc4::lotfill::FillCell& cell : piece.cells)
                        if (cell.lawn || !cell.objects.empty()) CHECK((++cells && pieces.places.count({cell.z, cell.x}) && pieces.places[{cell.z, cell.x}].plan == cell));
                CHECK(cells == pieces.places.size() && cells > 0);
            };
            for (int i = 0; i < 4; ++i) host.groundRect[i] = i < 2 ? 320.0f : 704.0f;   // the cells 20..44
            maker->DoPostCityInit();
            const auto show = [&] { pieces.Show(*maker, 3, 1, {20, 16, 44, 44}, [](const auto&, int, int) { return nullptr; }, inTime); };
            const auto standing = [&](int z) {   // cells of a row that are as they were shown
                int count = 0;
                for (const auto& [at, place] : pieces.places) count += at.first == z && place.done > place.plan.objects.size();
                return count;
            };
            tick();
            show();
            const int before[] = {standing(20), standing(24), standing(40)};
            CHECK(before[0] > 10 && before[1] > 10 && before[2] > 10 && lawns.models > 0);

            FakeOccupant building;   // in the first strip: cut in two, one part with another look
            building.type = sc4::kModelOccupantTypeBuilding;
            building.managed[0] = building.managed[2] = 0x40 + 30 / 4, building.managed[1] = building.managed[3] = 0x40 + 20 / 4;
            cRZMessage2Standard message;
            message.SetType(sc4::kMessageOccupantInserted);
            message.SetVoid1(static_cast<sc4::cISC4Occupant*>(&building));
            message.SetData3(building.type);
            city.cells[20 * 48 + 30] = {sc4::lotfill::Ground::Taken};
            follower.Hear(message);
            CHECK(follower.Busy());
            tick();
            CHECK(pieces.places.count({20, 30}) == 0 && standing(20) < before[0] && standing(24) == before[1] && standing(40) == before[2]);
            show();

            auto zoned = sc4::SC4CellRegion<int>::Make({32, 24, 35, 24}, true);
            message.SetType(native::LotFillFollower::kZonesChanged);
            message.SetVoid2(&zoned);
            for (int x = 32; x <= 35; ++x) city.cells[24 * 48 + x] = {sc4::lotfill::Ground::Taken};
            follower.Hear(message);
            tick();
            for (int x = 32; x <= 35; ++x) CHECK(pieces.places.count({24, x}) == 0);
            CHECK(standing(40) == before[2]);

            message.SetType(native::LotFillFollower::kWaterChanged);   // erosion between the corners 33 and 39: its water reaches a corner farther
            message.SetData1(33 << 16 | 39);
            message.SetData2(41 << 16 | 41);
            city.cells[40 * 48 + 31] = city.cells[40 * 48 + 40] = {sc4::lotfill::Ground::Water};
            follower.Hear(message);
            tick();

            show();
            CHECK(lawns.models > 0);   // the view goes elsewhere: all of it is taken away
            pieces.Show(*maker, 3, 1, {20, 60, 44, 70}, [](const auto&, int, int) { return nullptr; }, inTime);
            CHECK(lawns.models == 0);
            pieces.Clear(maker);
        }

        // LOTFILL_TIMES=1: the longest tick at 1024 x 1024 cells, as a city opens and after one changed cell: rows of lots with a cell between
        // two, roads and open fields; a strip three cells wide from end to end; and the longest strip there can be, up and down through the whole city.
        for (const int kind : {0, 1, 2}) {
            if (!std::getenv("LOTFILL_TIMES")) break;
            constexpr int size = 1024;
            sc4::lotfill::Map city;
            city.width = city.depth = size;
            city.cells.resize(size * size);
            city.heights.resize((size + 1) * (size + 1), 300.0f);
            for (int i = 0; i < size * size; ++i) {
                const int x = i % size, z = i / size;
                const bool open = kind == 0 ? x % 8 == 3 || z % 12 > 6 : kind == 1 ? z / 3 == 171 : z % 2 == 0 || x == z / 2 * 7 % size;
                if (kind == 0 && (x % 8 == 7 || z % 12 == 6)) city.cells[i].ground = sc4::lotfill::Ground::Network;
                else if (!open && (kind != 1 || z == 512 || z == 516)) city.cells[i] = {sc4::lotfill::Ground::Lot, sc4::lotfill::Kind(1 + i / 8 % 10)};
            }
            const auto read = [&](sc4::lotfill::Map& map, const native::LotFillCells& at) {
                for (int z = at.z0; z <= at.z1; ++z) std::copy_n(&city.cells[z * size + at.x0], at.x1 - at.x0 + 1, &map.cells[z * size + at.x0]);
                for (int z = at.z0; z <= at.z1 + 1; ++z) std::copy_n(&city.heights[z * (size + 1) + at.x0], at.x1 - at.x0 + 2, &map.heights[z * (size + 1) + at.x0]);
            };
            host.terrainX = host.terrainZ = size;
            for (int i = 0; i < 4; ++i) host.groundRect[i] = 16.0f * (i < 2 ? 432 : 592);   // 160 x 160 cells, a large window at the farthest zoom with pieces
            maker->DoPostCityInit();
            native::LotFillPieces plan;
            native::LotFillFollower follower(size, size);
            const auto run = [&](const char* what) {
                double longest = 0, laying = 0, all = 0;
                int ticks = 0;
                for (bool more = true; more; ++ticks) {
                    const auto start = std::chrono::steady_clock::now();
                    const auto ms = [start] { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(); };
                    const auto up = [&] { return ms() >= 1.0; };
                    const bool laid = follower.Step(plan, maker, read, up);
                    laying = std::max(laying, ms());
                    if (laid) plan.Show(*maker, 2, 1, {432, 432, 592, 592}, [](const auto&, int, int) { return nullptr; }, up);
                    more = !laid || plan.Waiting() != 0;
                    longest = std::max(longest, ms()), all += ms();
                }
                std::printf("lotfill times, city %d, %s: %zu cells with pieces, %d ticks, %.1f ms, longest %.2f ms, longest without the show pass %.2f ms\n",
                            kind, what, plan.places.size(), ticks, all, longest, laying);
            };
            run("opened");
            for (int i = 0; i < 3; ++i) {
                const int x = 515 + 8 * i, z = kind == 0 ? 504 : 514;
                auto cell = sc4::SC4CellRegion<int>::Make({x, z, x, z}, true);
                city.cells[z * size + x] = {sc4::lotfill::Ground::Taken};
                cRZMessage2Standard message;
                message.SetType(native::LotFillFollower::kZonesChanged);
                message.SetVoid2(&cell);
                follower.Hear(message);
                run("a changed cell");
            }
            plan.Clear(maker);
        }
        sc4::SetPlaceableHost(nullptr);
        maker->Shutdown();
        maker->Release();
        viewFilter->Release();
        SL::spRM = nullptr;
        sc4::SetModelMakerUtility(nullptr);
        sc4::SetModelMakerHost(nullptr);
    }

    // ---- a traffic circle's cell (mod "realistic"): its traffic lights and its stop sign are not shown, all else is -----------
    {
        struct Mod final : sc4::INetworkOccupantHost {
            bool on = true;
            sc4::cSC4ModelMaker* maker = nullptr;
            void PostMessage(std::uint32_t message, cISC4Occupant* piece, std::uint32_t) override {
                if (message == sc4::kMessageOccupantChanged) maker->DoOccupantChanged(piece, true, sc4::kModelOccupantTypeNetwork);
            }
            void RegisterWithNetworkManager(cISC4Occupant*) override {}
            bool IntersectionPieceId(std::uint32_t) override { return false; }
            void ReadPersistRef(cIGZIStream&, std::uint32_t, cIGZUnknown*&) override {}
            void WritePersistRef(cIGZOStream&, cIGZUnknown*) override {}
            bool TrafficCircles() override { return on; }
        } mod;
        sc4::SetNetworkOccupantHost(&mod);
        FakeHost host;
        FakeOccupantManager occupants;
        auto* viewFilter = new FakeFilter();
        host.occupantManager = &occupants;
        host.viewFilter = viewFilter;
        sc4::SetModelMakerHost(&host);
        auto* maker = mod.maker = new sc4::cSC4ModelMaker();
        maker->Init();
        maker->DoPostCityInit();
        auto* piece = new sc4::cSC4NetworkOccupant();   // the road crossing of the cell every position here lies on
        piece->AddRef();
        const float corners[4][3] = {{0, 0, 0}, {0, 0, 16}, {16, 0, 16}, {16, 0, 0}};
        piece->Init(corners);
        piece->SetNetworkFlag(1);
        piece->SetEdgeTypesFlag(0, 0x02020202);
        piece->SetTrafficCircleMark(true);
        occupants.occupants.push_back(piece);
        const auto shown = [&](std::uint8_t usage, std::uint32_t group, std::uint32_t type) {
            auto* prop = new sc4::cSC4PropOccupant();
            prop->AddRef();
            prop->Init();
            prop->SetPropUsage(usage);
            prop->SetPropType(type);
            if (group) prop->AddOccupantGroup(group);
            const bool is = maker->Shown(prop);
            prop->Release();
            return is;
        };
        CHECK(!shown(4, 0x5002, 0x1234) && !shown(4, 0x5003, 0x1234) && !shown(4, 0, 0x1dd60000));   // the lights' two groups, the stop sign
        CHECK(shown(4, 0x5001, 0x1234) && shown(4, 0, 0x1234));   // a lamp, a street name
        CHECK(shown(2, 0x5002, 0x1dd60000));                      // a lot's prop
        CHECK(maker->Shown(piece));
        mod.on = false;                                           // the mod off
        CHECK(shown(4, 0x5002, 0x1234) && shown(4, 0, 0x1dd60000));
        mod.on = true;
        piece->SetTrafficCircleMark(false);                       // an ordinary crossing
        CHECK(shown(4, 0x5003, 0x1234) && shown(4, 0, 0x1dd60000));
        // a click on the crossing in place: the lights that stand there are hidden and come back, the lamp stays
        sc4::cSC4PropOccupant* standing[2];
        for (int i = 0; i < 2; ++i) {
            auto* prop = standing[i] = new sc4::cSC4PropOccupant();
            prop->AddRef();
            prop->Init();
            prop->SetPropUsage(4);
            prop->AddOccupantGroup(i ? 0x5001 : 0x5002);
            prop->SetFlag(1 | 2);
            occupants.occupants.push_back(prop);
        }
        piece->SetFlag(1);
        for (const bool circle : {true, false}) {
            piece->SetTrafficCircleMark(circle);
            CHECK(standing[0]->IsFlagSet(2) == !circle && standing[1]->IsFlagSet(2));
        }
        standing[1]->ClearFlag(2);                                // hidden for a reason of its own: a change of the road leaves it so
        piece->SetTrafficCircleMark(true);
        CHECK(!standing[0]->IsFlagSet(2) && !standing[1]->IsFlagSet(2));
        piece->SetTrafficCircleMark(false);
        viewFilter->included = false;                             // and the view's filter decides as before
        CHECK(!shown(2, 0, 0x1234));
        occupants.occupants.clear();
        for (auto* prop : standing) prop->Release();
        piece->Release();
        maker->Shutdown();
        maker->Release();
        viewFilter->Release();
        sc4::SetModelMakerHost(nullptr);
        sc4::SetNetworkOccupantHost(nullptr);
    }

    std::printf(g_failures == 0 ? "all model-maker tests passed\n" : "%d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
