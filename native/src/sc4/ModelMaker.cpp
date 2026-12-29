// cSC4ModelMaker — see ModelMaker.h for the object layout, the quirks kept and the seam map. The original vtable
// (address point 0x100a971f0) is: 0x000 QueryInterface, 0x008 AddRef, 0x010 Release, 0x018 DoMessage, 0x020 / 0x028
// the two destructors, 0x030 Write, 0x038 Read, 0x040 GetGZCLSID; the second group (+8, 0x100a97248) is the
// cIGZSerializable view with the three thunks and Write / Read / GetGZCLSID.
#include "sc4/ModelMaker.h"

#include "sc4/FoundationModel.h"

#include <map>
#include "platform/CityLock.h"
#include "platform/SimProfile.h"
#include "platform/PerfLog.h"
#include "platform/ToolEvents.h"
#include "platform/Unwired.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "gz/cGZMessageServer.h"
#include "rz/cRZVersion.h"
#include "s3d/S3DMath.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/DBSegment.h"
#include "sc4/GeometryUtilities.h"
#include "sc4/Lot.h"
#include "sc4/ModernCamera.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/ZoneDeveloper.h"
#include "s3d/MeshAndMaterial.h"
#include "s3d/MaterialManager.h"
#include "sc4/PropOccupant.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ServiceLocator.h"
#include "sc4/ViewUtilities.h"

namespace sc4 {

// cSC4ModelMakerUtility::nModelLODOffset (i386 data 0x00ab9580, 0): Init sets it from kModelLODOffset.
int nModelLODOffset = 0;

namespace {
// Port: the water is shown or not, its level, the ground's (cSTETerrain).
constexpr std::uint32_t kWaterMessages[] = {0x6ab97795, 0x678e6e3a, 0x278e6003};

IModelMakerHost* g_host = nullptr;
IModelMakerUtility* g_utility = nullptr;

template <class T>
void release(T*& pointer) {
    if (pointer) {
        pointer->Release();
        pointer = nullptr;
    }
}

// ---- stream helpers (SC4WriteGZSerializable 0x1000435e3 / SC4ReadGZSerializable 0x100043267) -----------------
// Both only work on a DB segment stream: the helper queries the stream for the segment interface and forwards.
bool WriteSerializable(cIGZOStream& stream, cIGZUnknown* object) {
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentOStream, &raw)) return false;
    auto* out = static_cast<cISC4DBSegmentOStream*>(raw);
    cIGZSerializable* serializable = nullptr;
    if (object &&
        object->QueryInterface(kGZIID_cIGZSerializable, reinterpret_cast<void**>(&serializable))) {
        const bool ok = out->WriteGZSerializable(serializable);
        serializable->Release();
        out->Release();
        return ok;
    }
    const bool ok = out->WriteGZSerializable(nullptr);
    out->Release();
    return ok;
}

bool ReadSerializable(cIGZIStream& stream, std::uint32_t iid, cIGZUnknown** slot) {
    *slot = nullptr;
    void* raw = nullptr;
    if (!stream.QueryInterface(kGZIID_cISC4DBSegmentIStream, &raw)) return false;
    auto* in = static_cast<cISC4DBSegmentIStream*>(raw);
    cIGZSerializable* object = nullptr;
    const bool ok = in->ReadGZSerializable(&object, false);
    in->Release();
    if (!ok || !object) return ok;
    void* out = nullptr;
    const bool matches = object->QueryInterface(iid, &out);
    object->Release();
    if (!matches) return false;
    *slot = static_cast<cIGZUnknown*>(out);
    return true;
}

// ---- the original's "(int)(v - 0.5 + 12582912) - 12582912" rounding ----------------------------------------------
int RoundMagic(float value) {
    const float biased = value + -0.5f + 12582912.0f;
    const int low = static_cast<int>(biased) - 12582912;
    const int high = static_cast<int>(biased) - 12582911;
    if (std::isnan(value) || std::isnan(biased)) return low;
    return static_cast<float>(high) == value ? high : low;
}

// ---- its "(int)(v + 0.5 + 12582912) - 12582912" partner: v rounded up (0x0048f660's max corners) ------------------
int RoundUpMagic(float value) {
    const float biased = value + 0.5f + 12582912.0f;
    const int low = static_cast<int>(biased) - 12582912;
    const int high = low - 1;
    if (std::isnan(value) || std::isnan(biased)) return low;
    return static_cast<float>(high) == value ? high : low;
}

// ---- model instance list helpers -------------------------------------------------------------------------------
// One referenced instance list from an occupant's placeable object (the original's
// cRZStackAllocator<cIS3DModelInstance*,10,1> + GetModelCount / GetModels).
class PlaceableModels {
public:
    explicit PlaceableModels(cISC43DPlaceableObject* object) : object_(object) {
        if (object_) object_->AddRef();
    }
    ~PlaceableModels() {
        if (object_) object_->Release();
    }
    PlaceableModels(const PlaceableModels&) = delete;
    PlaceableModels& operator=(const PlaceableModels&) = delete;

    cISC43DPlaceableObject* object() const { return object_; }
    std::uint32_t count() const { return count_; }
    s3d::cIS3DModelInstance** data() { return buffer_ ? buffer_->data() : nullptr; }
    // The original calls GetModelCount twice: once for the buffer, once for the loop bound.
    bool Fill() {
        if (!object_) return false;
        count_ = object_->GetModelCount();
        if (count_ == 0) return false;
        buffer_.reset(new ModelInstanceBuffer(count_));
        std::uint32_t count = count_;
        // the placeable object keeps the sc4::cIS3DModelInstance view of the same object (Occupant.h's minimal
        // interface; the object is a s3d::cIS3DModelInstance with the same vtable prefix).
        object_->GetModels(reinterpret_cast<sc4::cIS3DModelInstance**>(buffer_->data()), count);
        count_ = count;
        return true;
    }

private:
    cISC43DPlaceableObject* object_ = nullptr;
    std::unique_ptr<ModelInstanceBuffer> buffer_;
    std::uint32_t count_ = 0;
};

cISC43DPlaceableObject* Placeable(cISC4Occupant* occupant) {
    return occupant ? occupant->GetPlaceableObject() : nullptr;
}

}  // namespace

IModelMakerHost* ModelMakerHost() { return g_host; }
void SetModelMakerHost(IModelMakerHost* host) { g_host = host; }
IModelMakerUtility* ModelMakerUtility() { return g_utility; }
void SetModelMakerUtility(IModelMakerUtility* utility) { g_utility = utility; }
namespace {
NetworkModelFactory g_networkModelFactory = nullptr;
UndergroundConnectionModelFactory g_connectionModelFactory = nullptr;
}
void SetNetworkModelFactory(NetworkModelFactory factory) { g_networkModelFactory = factory; }
void SetUndergroundConnectionModelFactory(UndergroundConnectionModelFactory factory) { g_connectionModelFactory = factory; }
NetworkViewDependence g_networkViewDependence = nullptr;
void SetNetworkViewDependence(NetworkViewDependence query) { g_networkViewDependence = query; }

// ---- the deferred occupant operation (0x100314e90) --------------------------------------------------------------
DeferredOccupantOperation::DeferredOccupantOperation(cISC4Occupant* value, OperationType type)
    : occupant(value), operation(type) {
    if (occupant) occupant->AddRef();
}
DeferredOccupantOperation::DeferredOccupantOperation(const DeferredOccupantOperation& other)
    : occupant(other.occupant), operation(other.operation), arg1(other.arg1), arg2(other.arg2) {
    if (occupant) occupant->AddRef();
}
DeferredOccupantOperation& DeferredOccupantOperation::operator=(const DeferredOccupantOperation& other) {
    if (this == &other) return *this;
    cISC4Occupant* previous = occupant;
    occupant = other.occupant;
    operation = other.operation;
    arg1 = other.arg1;
    arg2 = other.arg2;
    if (occupant) occupant->AddRef();
    if (previous) previous->Release();
    return *this;
}
DeferredOccupantOperation::~DeferredOccupantOperation() {
    if (occupant) occupant->Release();
}

ModelInstanceBuffer::ModelInstanceBuffer(std::uint32_t count) {
    if (count > 10) {
        heap_ = new s3d::cIS3DModelInstance*[count]();
        data_ = heap_;
    } else {
        data_ = small_;
    }
}
ModelInstanceBuffer::~ModelInstanceBuffer() { delete[] heap_; }

// ---- construction / destruction ---------------------------------------------------------------------------------
cSC4ModelMaker::cSC4ModelMaker() {
    zoom_ = rotation_ = -1;                                        // +0x38 / +0x3c
    previousZoom_ = previousRotation_ = currentZoom_ = currentRotation_ = -1;   // +0x16c..+0x178
    backgroundLoading_ = true;                                     // +0xf8
    for (int& radius : loadRadius_) radius = 0x100;                // memset_pattern16(.., 0x01000100, 0x14)
    zoomMask_ = 0x1f;                                              // +0xf0
    rotationMask_ = 0xf;                                           // +0xf4
}

cSC4ModelMaker::~cSC4ModelMaker() {
    // +0x140 first, then the five texture bindings (the original walks them backwards from +0x138).
    deferred_.clear();
    for (int i = 4; i >= 0; --i) {
        if (dynamicTexture_[i]) {
            dynamicTexture_[i]->Release();
            dynamicTexture_[i] = nullptr;
        }
    }
    // Port: a model maker read from a save and never initialized (the native view builds its own and drops the saved one;
    // the original's view adopts the saved one, so its Shutdown always releases these) gives back what Read took.
    if (!initialized_) {
        release(terrain_);
        release(lotDeveloper_);
        release(lotManager_);
        release(occupantManager_);
        if (renderer_) {
            renderer_->Release();
            renderer_ = nullptr;
        }
    }
}

bool cSC4ModelMaker::QueryInterface(std::uint32_t iid, void** out) {
    if (out == nullptr) return false;
    if (static_cast<std::int32_t>(iid) < 1) {
        if (iid != kGZCLSID_cSC4ModelMaker && iid != kGZIID_cIGZSerializable) return false;
        *out = static_cast<cIGZSerializable*>(this);
    } else {
        if (iid != kGZIID_cIGZUnknown && iid != 0x452294aa) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
    }
    AddRef();
    return true;
}

std::uint32_t cSC4ModelMaker::AddRef() { return ++refCount_; }

std::uint32_t cSC4ModelMaker::Release() {
    if (refCount_ < 2) {
        Shutdown();
        delete this;   // the original calls vslot 0x28, the deleting destructor
        return 0;
    }
    return --refCount_;
}

// ---- Init / Shutdown --------------------------------------------------------------------------------------------
bool cSC4ModelMaker::Init() {
    if (initialized_) return true;
    if (!viewFilter_ && g_host) viewFilter_ = g_host->CurrentViewFilter();
    CreateOccupantFilters();
    if (g_host) {
        if (cIGZMessageServer2* server = g_host->MessageServer()) {
            server->AddNotification(this, kMessageCityPostInit);
            server->AddNotification(this, kMessageCityLoaded);
            server->AddNotification(this, kMessageCityUnloaded);
        }
    }
    if (!resourceManager_) {
        resourceManager_ = SL::spRM;
        if (resourceManager_) resourceManager_->AddRef();
    }
    if (!renderer_ && g_host) {
        renderer_ = g_host->Renderer();
        if (renderer_) renderer_->AddRef();
    }
    if (renderer_ && g_host) viewUtilities_ = g_host->ViewUtilities();
    lighting_[0] = lighting_[1] = lighting_[2] = 0;                 // +0x10c / +0x110 / +0x114
    if (g_host) {
        const int level = g_host->RenderDetailLevel();
        nModelLODOffset = level < 3 ? level : 2;
        if (level < 1) nModelLODOffset = 0;
    }
    DetermineLoadRadiusAroundVisibleArea();
    initialized_ = true;
    return true;
}

bool cSC4ModelMaker::Shutdown() {
    if (!initialized_) return true;
    filterWalk_.clear();
    walks_ = 0;
    filterWaits_ = turned_ = false;
    if (animationCoordinator_) {
        animationCoordinator_->Shutdown();
        animationCoordinator_->Release();
        animationCoordinator_ = nullptr;
    }
    if (backgroundLoader_) {
        backgroundLoader_->Shutdown();
        backgroundLoader_->Release();
        backgroundLoader_ = nullptr;
    }
    release(animationTimer_);      // +0x30
    release(terrain_);             // +0xa8
    release(lotDeveloper_); // +0xa0
    release(lotManager_);          // +0x98
    release(occupantManager_);     // +0x70
    if (renderer_) {
        viewUtilities_ = nullptr;                                   // +0x28 (borrowed) is dropped with the renderer
        renderer_->Release();
        renderer_ = nullptr;
    }
    release(resourceManager_);     // +0x18
    if (g_host) {
        cIGZMessageServer2* server = g_host->MessageServer();
        if (cityInitialized_) {
            cityInitialized_ = false;
            if (cIGZMessageServer2* tick = g_host->AnimationTickManager()) tick->RemoveNotification(this, 0xc0);
            if (server) {
                static const std::uint32_t kLongList[] = {
                    0x99ef1140, 0x99ef1141, 0x99ef1145, 0x99ef1146, 0xe99b3d4d, 0xe6e85114, 0x4ab04cbe,
                    0x4ab04cbf, 0xa6b79601, 0xa6b79602, 0xa6b79611, 0xa6b79620, 0x99ef1142, 0x99ef1143,
                    0x99ef1144, 0x6cdb65b, 0x2977ae2f, 0x9d8e0b6, 0xe9c86ddb, 0x49d968c4, 0xc9da96ea,
                    0xba44eb51, 0xcad61e00, 0xead61e16, 0xc9f775bb,
                };
                for (std::uint32_t type : kLongList) server->RemoveNotification(this, type);
                if (s3d::lookListener)
                    for (std::uint32_t type : kWaterMessages) server->RemoveNotification(this, type);
            }
        }
        if (server) {
            server->RemoveNotification(this, kMessageCityPostInit);
            server->RemoveNotification(this, kMessageCityLoaded);
            server->RemoveNotification(this, kMessageCityUnloaded);
        }
    }
    ReleaseViewFilter();                                            // +0x78
    release(zoomRotationFilter_);  // +0x90
    release(terrainHidingFilter_); // +0x88
    release(modelFilter_);         // +0x80
    deferred_.clear();                                              // releases the occupant references
    initialized_ = false;
    return true;
}

void cSC4ModelMaker::ReleaseViewFilter() {
    if (viewFilter_) {
        viewFilter_->Release();
        viewFilter_ = nullptr;
    }
}

// ---- the occupant filters (0x10030cebc) -------------------------------------------------------------------------
void cSC4ModelMaker::CreateOccupantFilters() {
    if (!modelFilter_) {
        auto* filter = new cSC4OccupantTypesFilterHashed();
        modelFilter_ = filter;
        filter->AddRef();   // the original AddRefs a brand-new filter (count 1)
        static const std::uint32_t kTypes[] = {
            kModelOccupantTypeBuilding,     kModelOccupantTypeFoundation, kModelOccupantTypeRetainingWall,
            kModelOccupantTypeFlora,        kModelOccupantTypeProp,       kModelOccupantTypeLotBaseTexture,
            kModelOccupantTypeNetwork,      kModelOccupantTypeNetworkShadow, kModelOccupantTypeUnderground,
            kModelOccupantTypeMiscA,        kModelOccupantTypeMiscB,
        };
        for (std::uint32_t type : kTypes) filter->AddType(type);
    }
    if (!terrainHidingFilter_) {
        auto* filter = new cSC4OccupantTypesFilterHashed();
        terrainHidingFilter_ = filter;
        filter->AddRef();
        static const std::uint32_t kTypes[] = {
            kModelOccupantTypeFoundation, kModelOccupantTypeLotBaseTexture, kModelOccupantTypeNetwork,
            kModelOccupantTypeUnderground, kModelOccupantTypeMiscA,
        };
        for (std::uint32_t type : kTypes) filter->AddType(type);
    }
    if (!zoomRotationFilter_ && g_host) {
        // cSC4ZoomRotationModelChangeOccupantFilter (0x1002c119a) is not recovered; the host builds it.
        zoomRotationFilter_ = g_host->CreateZoomRotationModelChangeOccupantFilter();
        if (zoomRotationFilter_) zoomRotationFilter_->AddRef();
    }
}

// ---- the load radius (0x10030d0fa) ------------------------------------------------------------------------------
void cSC4ModelMaker::DetermineLoadRadiusAroundVisibleArea() {
    static const float kRadiusIncrementPerMegaByte[5] = {0.5f, 0.25f, 0.125f, 0.0625f, 0.03125f};
    static const int kMinLoadRadius[5] = {8, 8, 6, 6, 6};
    cRZVersion version;
    std::uint32_t total = 0;
    std::uint32_t available = 0;
    if (!version.GetSystemMemory(total, available)) return;
    for (int i = 0; i < 5; ++i) {
        const float radius = kRadiusIncrementPerMegaByte[i] * static_cast<float>(total);
        int cells = RoundMagic(radius);
        if (cells < kMinLoadRadius[i]) cells = kMinLoadRadius[i];
        loadRadius_[i] = cells;
    }
}

// ---- persistence ------------------------------------------------------------------------------------------------
bool cSC4ModelMaker::Write(cIGZOStream& stream) const {
    stream.SetUint16(2);
    WriteSerializable(stream, renderer_);                                   // +0x20
    stream.SetSint32(zoom_);                                               // +0x38
    stream.SetSint32(rotation_);                                           // +0x3c
    stream.SetSint32(citySizeX_);                                          // +0x40
    stream.SetSint32(citySizeZ_);                                          // +0x44
    const cRZRect rect{cityRect_.x0, cityRect_.z0, cityRect_.x1, cityRect_.z1};
    stream << rect;                                                        // +0x48
    stream.SetUint32(stream58_);                                           // +0x58
    WriteSerializable(stream, reinterpret_cast<cIGZUnknown*>(occupantManager_));   // +0x70
    WriteSerializable(stream, reinterpret_cast<cIGZUnknown*>(lotManager_));        // +0x98
    WriteSerializable(stream, lotDeveloper_);                       // +0xa0
    WriteSerializable(stream, terrain_);                                   // +0xa8
    stream.SetFloat32(yaw_);                                               // +0x15c
    stream.SetFloat32(rotationAngle_);                                     // +0x160
    stream.SetFloat32(pitch_);                                             // +0x164
    stream.SetFloat32(screenPitch_);                                       // +0x168
    stream.SetSint32(previousZoom_);                                       // +0x16c
    stream.SetSint32(previousRotation_);                                   // +0x170
    stream.SetSint32(currentZoom_);                                        // +0x174
    stream.SetSint32(currentRotation_);                                    // +0x178
    return !stream.GetError();
}

bool cSC4ModelMaker::Read(cIGZIStream& stream) {
    readFromSave_ = true;
    std::uint16_t version = 0;
    if (!stream.GetUint16(version) || version != 2) return false;
    ReadSerializable(stream, 0x681bd529, reinterpret_cast<cIGZUnknown**>(&renderer_));   // +0x20
    stream.GetSint32(zoom_);                                               // +0x38
    stream.GetSint32(rotation_);                                           // +0x3c
    stream.GetSint32(citySizeX_);                                          // +0x40
    stream.GetSint32(citySizeZ_);                                          // +0x44
    stream.GetSint32(cityRect_.x0);                                        // +0x48
    stream.GetSint32(cityRect_.z0);                                        // +0x4c
    stream.GetSint32(cityRect_.x1);                                        // +0x50
    stream.GetSint32(cityRect_.z1);                                        // +0x54
    stream.GetUint32(stream58_);                                           // +0x58
    ReadSerializable(stream, 0xc6bb8334, reinterpret_cast<cIGZUnknown**>(&occupantManager_));   // +0x70
    ReadSerializable(stream, 0x681905bd, reinterpret_cast<cIGZUnknown**>(&lotManager_));        // +0x98
    ReadSerializable(stream, 0x4818e5d2, &lotDeveloper_);           // +0xa0
    ReadSerializable(stream, 0xc70bd37e, &terrain_);                       // +0xa8
    stream.GetFloat32(yaw_);                                               // +0x15c
    stream.GetFloat32(rotationAngle_);                                     // +0x160
    stream.GetFloat32(pitch_);                                             // +0x164
    stream.GetFloat32(screenPitch_);                                       // +0x168
    stream.GetSint32(previousZoom_);                                       // +0x16c
    stream.GetSint32(previousRotation_);                                   // +0x170
    stream.GetSint32(currentZoom_);                                        // +0x174
    stream.GetSint32(currentRotation_);                                    // +0x178
    return !stream.GetError();
}

// ---- DoMessage (0x10030d75a) ------------------------------------------------------------------------------------
bool cSC4ModelMaker::DoMessage(cIGZMessage2* message) {
    if (!message) return true;
    // The original calls the cIGZMessage2Standard payload slots on this very pointer (the messages the server
    // delivers are cRZMessage2Standard objects, whose standard interface sits at offset 0).
    auto* msg = static_cast<cIGZMessage2Standard*>(message);
    const std::uint32_t type = msg->GetType();
    auto occupant = [&]() -> cISC4Occupant* {
        auto* named = static_cast<cISC4Occupant*>(msg->GetVoid1());
        TakeOldModels(named);   // port: it comes, goes, moves, is shown ...: nothing old is kept, wherever the walk is
        return named;
    };
    auto data2 = [&]() -> std::uint32_t { return static_cast<std::uint32_t>(msg->GetData2()); };
    auto data3 = [&]() -> std::uint32_t { return static_cast<std::uint32_t>(msg->GetData3()); };

    if (type == kMessageOccupantInitialized) {
        cISC4Occupant* occ = occupant();
        if (occ && occ->IsInitialized()) {
            msg->GetData2();
            DoOccupantCreated(occ, false, data3());
        }
    } else if (type == kMessageOccupantShutdown) {
        cISC4Occupant* occ = occupant();
        msg->GetData2();
        DoOccupantDestroyed(occ, false, data3());
    } else if (type == kMessageOccupantInserted) {
        cISC4Occupant* occ = occupant();
        const std::uint64_t flag = msg->GetData2();
        DoOccupantInserted(occ, flag != 0, data3());
    } else if (type == kMessageOccupantRemovedFromManager) {
        cISC4Occupant* occ = occupant();
        msg->GetData2();
        DoOccupantRemoved(occ, false, data3());
    } else if (type == kMessageOccupantShown) {
        cISC4Occupant* occ = occupant();
        const std::uint64_t shown = msg->GetData2();
        DoOccupantShown(occ, shown != 0, data3());
    } else if (type == kMessageOccupantChanged) {
        cISC4Occupant* occ = occupant();
        const std::uint64_t changed = msg->GetData2();
        DoOccupantChanged(occ, changed != 0, data3());
    } else if (type == kMessageOccupantMoved) {
        cISC4Occupant* occ = occupant();
        msg->GetData2();
        DoOccupantMoved(occ, false, data3());
    } else if (type == kMessageBackgroundLoaderCommunication) {
        msg->GetData2();
        if (backgroundLoader_) backgroundLoader_->ProcessBackgroundThreadToMainThreadCommunications();
        // Port: in the original the next draw of a pre-built network piece makes its shadow anew (0x1001ba316). By this tick the
        // overlay managers, which make no shadow at quality 0, have had the message too, whoever got it first.
        if (std::exchange(shadowsStale_, false) && occupantManager_) {
            OccupantList list;
            occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, nullptr, 0xffffffff);
            for (cISC4Occupant* listed : list)
                if (cSC4NetworkOccupant* piece = listed->AsNetworkOccupant()) piece->RefreshShadow();
            occupantManager_->ReleaseOccupantList(list);
        }
    } else if (type == kMessageViewZoomRotation) {
        const int* oldPoint = static_cast<const int*>(msg->GetVoid1());
        const int* newPoint = static_cast<const int*>(msg->GetVoid2());
        if (!deferViewUpdate_) {
            UpdateModelLoadRect();
            if (oldPoint && newPoint) DoZoomAndRotationChange(oldPoint[0], oldPoint[1], newPoint[0], newPoint[1]);
        } else if (newPoint) {
            pendingZoom_ = newPoint[0];
            pendingRotation_ = newPoint[1];
        }
    } else if (type == kMessageViewZoomRotationDeferred || type == kMessageViewTranslationDeferred) {
        if (!deferViewUpdate_) {
            const int* point = static_cast<const int*>(msg->GetVoid2());
            if (point) {
                currentZoom_ = point[0];
                zoom_ = point[0];
                currentRotation_ = point[1];
                rotation_ = point[1];
            }
        }
    } else if (type == kMessageViewTranslation) {
        UpdateModelLoadRect();
        DoViewTranslationChange();
    } else if (type == kMessageViewFilterChange) {
        msg->GetVoid1();
        DoViewFilterChange(message, msg->GetVoid2());
    } else if (std::find(std::begin(kWaterMessages), std::end(kWaterMessages), type) != std::end(kWaterMessages)) {
        WaterChanged(*msg);
    } else if (type == kMessageLightingChanged) {
        DoLightingChanged();
    } else if (type == kMessageRenderDetailLevelChanged) {
        const int level = g_host ? g_host->RenderDetailLevel() : 0;
        nModelLODOffset = level < 3 ? level : 2;
        if (level < 1) nModelLODOffset = 0;
        shadowsStale_ = true;
    } else if (type == kMessageRegionPictureBegin) {
        FinishFilterWalk();     // port
        wholeCityNow_ = true;   // port: until EndWholeCityLoads
    } else if (type == kMessageSuspendLoading) {
        loadingSuspended_ = true;
        if (backgroundLoading_ && backgroundLoader_) backgroundLoader_->SuspendLoading();
    } else if (type == kMessageResumeLoading) {
        loadingSuspended_ = false;
        UpdateModelLoadRect();
        if (backgroundLoading_ && backgroundLoader_) backgroundLoader_->ResumeLoading();
        DoViewTranslationChange();
    } else if (type == kMessageOccupantHighlight) {
        cISC4Occupant* occ = occupant();
        const int from = static_cast<int>(msg->GetData2());
        const int to = static_cast<int>(msg->GetData3());
        DoOccupantHilighted(occ, from, to);
    } else if (type == kMessagePropStateChangedM) {
        auto* prop = static_cast<cISC4Occupant*>(msg->GetVoid1());
        msg->GetData2();
        DoPropStateChanged(prop, static_cast<std::uint8_t>(msg->GetData1()));
    } else if (type == kMessageLotConditionChanged) {
        // The original QueryInterfaces the message's unknown for cISC4Lot (0xe818fced) and calls DoLotStateChanged
        // with it; the port resolves the lot from the occupant's cell instead (cSC4Lot is a plain class here).
        auto* raw = static_cast<cIGZUnknown*>(msg->GetIGZUnknown());
        cISC4Occupant* occ = nullptr;
        if (raw && raw->QueryInterface(kGZIID_cISC4Occupant, reinterpret_cast<void**>(&occ))) {
            const std::uint32_t oldCondition = static_cast<std::uint32_t>(msg->GetData1());
            const std::uint32_t newCondition = data2();
            msg->GetData3();
            float position[3] = {};
            occ->GetPosition(position);
            int cx = 0;
            int cz = 0;
            if (g_host) g_host->PositionToCityCell(position[0], position[2], cx, cz);
            cSC4Lot* lot = lotManager_ ? lotManager_->GetLot(cx, cz, false) : nullptr;
            if (lot) DoLotStateChanged(lot, oldCondition, newCondition);
            occ->Release();
        }
    } else if (type == kMessageCityLoaded) {
        cityLoaded_ = true;
    } else if (type == kMessageCityUnloaded) {
        cityLoaded_ = false;
    } else if (type == kMessageCityPostInit) {
        DoPostCityInit();
    } else if (type == kMessageBuildingCompletionChanged) {
        // The sender's pointer is the building's own interface, not the occupant's (cSC4ConstructionOccupant::SetBuildingCompletion).
        auto* sent = static_cast<cIGZUnknown*>(msg->GetVoid1());
        void* raw = nullptr;
        if (sent && sent->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw)) {
            auto* building = static_cast<cISC4BuildingOccupant*>(raw);
            TakeOldModels(building->AsOccupant());   // port, as in occupant()
            DoBuildingCompletionChanged(building);
            building->Release();
        }
    } else if (type == kMessageDeferredOccupantOperations) {
        EnableDeferredOccupantOperations(msg->GetData1() != 0);
    } else if (type == kMessageUnloadModels) {
        UnloadUnnecessaryModels();
    } else if (type == kMessageLotStateChangedM) {
        // 0x9d8e0b6: the occupant's lot changed state; the effective condition comes from the lot under it.
        auto* raw = static_cast<cIGZUnknown*>(msg->GetIGZUnknown());
        cISC4Occupant* occ = nullptr;
        if (raw && raw->QueryInterface(kGZIID_cISC4Occupant, reinterpret_cast<void**>(&occ))) {
            float position[3] = {};
            occ->GetPosition(position);
            int cx = 0;
            int cz = 0;
            if (g_host) g_host->PositionToCityCell(position[0], position[2], cx, cz);
            std::uint32_t condition = 0;
            if (cSC4Lot* lot = lotManager_ ? lotManager_->GetLot(cx, cz, false) : nullptr) {
                condition = lot->GetCondition();
            }
            occ->GetOrCreatePlaceableObject();   // the original calls it for its side effect
            ApplyLotStateEffect(occ, 0, condition);
            occ->Release();
        }
    }
    return true;
}

// ---- deferred-operation bookkeeping -----------------------------------------------------------------------------
void cSC4ModelMaker::PushDeferred(cISC4Occupant* occupant, DeferredOccupantOperation::OperationType type) {
    deferred_.push_back(DeferredOccupantOperation(occupant, type));
}

void cSC4ModelMaker::EnableDeferredOccupantOperations(bool enable) {
    const int previous = deferredDepth_;
    deferredDepth_ = previous - 1 + (enable ? 2 : 0);
    if (previous > 0 && deferredDepth_ < 1 && !deferred_.empty()) CommitDeferredOccupantOperations();
}

void cSC4ModelMaker::CoalesceDeferredOccupantOperations() {
    // Pass 1 (Windows 0x00494b30): a "destroyed" record blanks every earlier record of the same occupant, back to and
    // including a "created" one, which also cancels the "destroyed" record itself.
    for (std::size_t i = deferred_.size(); i-- > 0;) {
        if (deferred_[i].operation != DeferredOccupantOperation::kDestroyed) continue;
        for (std::size_t j = i; j-- > 0;) {
            if (deferred_[j].occupant != deferred_[i].occupant || !deferred_[j].occupant) continue;
            const std::uint8_t earlier = deferred_[j].operation;
            DeferredOccupantOperation blank;
            std::swap(deferred_[j], blank);
            if (earlier == DeferredOccupantOperation::kCreated) {
                DeferredOccupantOperation blankLater;
                std::swap(deferred_[i], blankLater);
                break;
            }
        }
    }
    // Pass 2: a "changed" record is dropped when an earlier "inserted" record for the same occupant exists.
    for (std::size_t i = deferred_.size(); i-- > 0;) {
        if (deferred_[i].operation != DeferredOccupantOperation::kChanged) continue;
        for (std::size_t j = i; j-- > 0;) {
            if (deferred_[j].occupant == deferred_[i].occupant &&
                deferred_[j].operation == DeferredOccupantOperation::kInserted) {
                DeferredOccupantOperation blank;
                std::swap(deferred_[i], blank);
                break;
            }
        }
    }
}

void cSC4ModelMaker::CommitDeferredOccupantOperations() {
    if (deferred_.empty()) return;
    CoalesceDeferredOccupantOperations();
    for (const DeferredOccupantOperation& record : deferred_) {
        if (!record.occupant || record.operation == 0) continue;
        const bool visible = (record.occupant->GetFlags() & kOccupantFlagVisible) != 0;
        const std::uint32_t type = record.occupant->GetType();
        switch (record.operation) {
            case DeferredOccupantOperation::kCreated: DoOccupantCreated(record.occupant, false, type); break;
            case DeferredOccupantOperation::kDestroyed: DoOccupantDestroyed(record.occupant, false, type); break;
            case DeferredOccupantOperation::kShown: DoOccupantShown(record.occupant, visible, type); break;
            case DeferredOccupantOperation::kChanged: DoOccupantChanged(record.occupant, visible, type); break;
            case DeferredOccupantOperation::kMoved: DoOccupantMoved(record.occupant, false, type); break;
            case DeferredOccupantOperation::kHilighted:
                DoOccupantHilighted(record.occupant, static_cast<int>(static_cast<std::int8_t>(record.arg1)),
                                    static_cast<int>(static_cast<std::int8_t>(record.arg2)));
                break;
            case DeferredOccupantOperation::kInserted: DoOccupantInserted(record.occupant, visible, type); break;
            case DeferredOccupantOperation::kRemoved: DoOccupantRemoved(record.occupant, false, type); break;
            default: break;
        }
    }
    deferred_.clear();
}

// ---- the occupant handlers --------------------------------------------------------------------------------------
void cSC4ModelMaker::DoOccupantCreated(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type)) return;
    (void)flag;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kCreated);
        return;
    }
    occupant->GetOrCreatePlaceableObject();   // the original calls it and drops the reference
    currentZoom_ = zoom_;
    if (auto* placeable = Placeable(occupant)) {
        if (placeable->GetModelCount() != 0) return;
    }
    AddModels(occupant, zoom_, rotation_, type, false);
}

void cSC4ModelMaker::DoOccupantDestroyed(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type)) return;
    (void)flag;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kDestroyed);
        return;
    }
    RemoveModels(occupant, type);
}

void cSC4ModelMaker::DoOccupantChanged(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type)) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kChanged);
        return;
    }
    if (!occupant->IsFlagSet(1)) return;   // the original asks for flag 1 (+0x100 slot with value 1)
    if (type == kModelOccupantTypeNetwork && cSC4NetworkOccupant::TrafficCirclesOn()) SignalsChanged(occupant);
    if (flag) {
        const std::uint32_t occupantType = occupant->GetType();
        RemoveModels(occupant, occupantType);
        if (Shown(occupant)) {
            AddModels(occupant, zoom_, rotation_, occupantType, true);
        }
    } else if (cISC43DPlaceableObject* placeable = Placeable(occupant)) {
        placeable->AddRef();
        placeable->RemoveAll();
        placeable->SetVisibility(false);
        placeable->Release();
    }
}

void cSC4ModelMaker::DoOccupantMoved(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant) return;
    // Windows 0x004937d0: flora, props and buildings (the Mac build left buildings out)
    if (type != kModelOccupantTypeFlora && type != kModelOccupantTypeProp && type != kModelOccupantTypeBuilding) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kMoved);
        return;
    }
    float position[3] = {};
    occupant->GetPosition(position);
    PlaceableModels models(Placeable(occupant));
    if (!models.Fill()) return;
    for (std::uint32_t i = 0; i < models.count(); ++i) {
        s3d::cIS3DModelInstance* instance = models.data()[i];
        cS3DTransform transform;
        instance->GetTransform(transform);
        transform.translation[0] = position[0];
        transform.translation[1] = position[1];
        transform.translation[2] = position[2];
        ++transform.changeCounter;
        transform.flags |= nS3D::kTransformTranslation;
        instance->SetTransform(transform);
        if (g_host && g_host->RendererHasModelInstance(instance)) g_host->RendererUpdateModelInstance(instance);
    }
    (void)flag;
}

void cSC4ModelMaker::DoOccupantHilighted(cISC4Occupant* occupant, int from, int to) {
    if (!occupant || from == to) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kHilighted);
        deferred_.back().arg1 = static_cast<std::uint8_t>(from);
        deferred_.back().arg2 = static_cast<std::uint8_t>(to);
        return;
    }
    PlaceableModels models(Placeable(occupant));
    if (!models.Fill()) return;
    for (std::uint32_t i = 0; i < models.count(); ++i) {
        s3d::cIS3DModelInstance* instance = models.data()[i];
        s3d::SC4DrawAttributes attributes = instance->GetDrawAttributes();
        // +0x00 bit 0 = "highlighted", +0x01 byte = the highlight value (the original writes both raw).
        attributes.flags = (attributes.flags & ~1u) | (to != 0 ? 1u : 0u);
        attributes.flags = (attributes.flags & 0xffff00ffu) | (static_cast<std::uint32_t>(to & 0xff) << 8);
        instance->SetDrawAttributes(attributes);
        if (g_host && g_host->RendererHasModelInstance(instance)) g_host->RendererChangeModelInstance(instance, 1);
    }
}

void cSC4ModelMaker::DoOccupantInserted(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type) || !flag) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kInserted);
        return;
    }
    DoOccupantShown(occupant, true, type);
}

void cSC4ModelMaker::DoOccupantRemoved(cISC4Occupant* occupant, bool flag, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type)) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kRemoved);
        return;
    }
    DoOccupantShown(occupant, false, type);
    (void)flag;
}

void cSC4ModelMaker::DoOccupantShown(cISC4Occupant* occupant, bool shown, std::uint32_t type) {
    if (!occupant || !modelFilter_ || !modelFilter_->IsOccupantTypeIncluded(type)) return;
    if (deferredDepth_ > 0) {
        PushDeferred(occupant, DeferredOccupantOperation::kShown);
        return;
    }
    bool visible = shown;
    if (shown) {
        if (Shown(occupant)) {
            occupant->SetFlag(2);
            visible = true;
        } else {
            occupant->ClearFlag(2);
            visible = false;
        }
    } else {
        occupant->ClearFlag(2);
        visible = false;
    }
    if (terrainHidingFilter_ && terrainHidingFilter_->IsOccupantTypeIncluded(type)) {
        DoTerrainHidingForOccupantCells(occupant, type, visible);
    }
    if (cISC43DPlaceableObject* placeable = Placeable(occupant)) {
        placeable->AddRef();
        placeable->SetVisibility(visible);
        placeable->Release();
    }
    if (animationCoordinator_) animationCoordinator_->SetOccupantAnimation(occupant, shown);
}

void cSC4ModelMaker::DoPropStateChanged(cISC4Occupant* prop, std::uint8_t state) {
    if (!prop) return;
    cISCPropertyHolder* holder = prop->AsPropertyHolder();
    if (!holder || !holder->HasProperty(0x4a70d491)) {
        const std::uint32_t type = prop->GetType();
        RemoveModels(prop, type);
        AddModels(prop, zoom_, rotation_, type, true);
    } else {
        ChangeModels(prop, 0, 2);
    }
    (void)state;
}

void cSC4ModelMaker::DoLotStateChanged(cSC4Lot* lot, std::uint32_t oldState, std::uint32_t newState) {
    if (!lot || !occupantManager_) return;
    std::int32_t rect[4] = {};
    lot->GetBoundingRect(rect);
    OccupantList list;
    occupantManager_->GetOccupantsByStandardCityCells(list, rect, rect + 2, nullptr, 0xffffffff);
    for (cISC4Occupant* occupant : list) {
        if (occupant->GetPlaceableObject()) ApplyStateEffectToModels(occupant, occupant->GetType(), newState);
    }
    occupantManager_->ReleaseOccupantList(list);
    (void)oldState;
}

// ---- the view updates -------------------------------------------------------------------------------------------
void cSC4ModelMaker::UpdateModelLoadRect() {
    if (!g_host) return;
    float focusX = 0;
    float focusZ = 0;
    float rect[4] = {};
    if (!g_host->ViewGroundRectangle(focusX, focusZ, rect)) return;
    // Windows 0x0048f660: the min corner rounds down, the max corner up, the focus down
    loadRect_.x0 = RoundMagic(rect[0] * 0.0625f);
    loadRect_.z0 = RoundMagic(rect[1] * 0.0625f);
    loadRect_.x1 = RoundUpMagic(rect[2] * 0.0625f);
    loadRect_.z1 = RoundUpMagic(rect[3] * 0.0625f);
    focusX_ = RoundMagic(focusX * 0.0625f);
    focusZ_ = RoundMagic(focusZ * 0.0625f);
    groundRect_ = loadRect_;
    // the original reads the zoom straight out of the view utilities (+0x14), not the cached +0x38
    const int viewZoom = g_host->ViewZoom();
    const int radius = loadRadius_[viewZoom < 0 ? 0 : (viewZoom > 4 ? 4 : viewZoom)];
    if (!backgroundLoading_ || !backgroundLoader_) {
        loadRect_.x0 -= radius;
        loadRect_.z0 -= radius;
        loadRect_.x1 += radius;
        loadRect_.z1 += radius;
    } else {
        backgroundLoader_->ExpandLoadRect(loadRect_, viewZoom);   // Windows 0x0048f899 passes the zoom (+0xc), not a radius
    }
    if (loadRect_.x0 < 0) loadRect_.x0 = 0;
    if (loadRect_.z0 < 0) loadRect_.z0 = 0;
    if (citySizeX_ <= loadRect_.x1) loadRect_.x1 = citySizeX_ - 1;
    if (citySizeZ_ <= loadRect_.z1) loadRect_.z1 = citySizeZ_ - 1;
    static const bool rectDebug = std::getenv("SC4_LOADRECTDEBUG") != nullptr;
    if (rectDebug)
        std::fprintf(stderr, "ModelMaker: load rect %d,%d..%d,%d focus %d,%d (ground %.0f,%.0f..%.0f,%.0f) zoom %d\n", loadRect_.x0, loadRect_.z0,
                     loadRect_.x1, loadRect_.z1, focusX_, focusZ_, rect[0], rect[1], rect[2], rect[3], viewZoom);
}

void cSC4ModelMaker::DoZoomAndRotationChange(int oldZoom, int oldRotation, int zoom, int rotation) {
    if (zoom == oldZoom) {
        if (rotation == oldRotation) return;
    } else {
        for (cIGZUnknown*& binding : dynamicTexture_) {
            if (binding) {
                binding->Release();
                binding = nullptr;
            }
        }
    }
    unloadPending_ = true;
    if (!occupantManager_) return;
    // Windows 0x00495b68: the wait cursor for the rest of the change (cRZAutoCursor(0xf), popped as it goes out of scope)
    struct WaitCursor {
        WaitCursor() { if (g_host) g_host->BusyCursor(true); }
        ~WaitCursor() { if (g_host) g_host->BusyCursor(false); }
    } waitCursor;
    currentZoom_ = zoom;
    currentRotation_ = rotation;
    previousZoom_ = oldZoom;
    previousRotation_ = oldRotation;
    if (g_host) {
        SC4ViewUtilities::GetCameraViewAnglesForRotation(rotation, zoom, yaw_, pitch_, screenPitch_);
        rotationAngle_ = g_host->ViewRotationAngle();
    }
    if (!backgroundLoading_) {
        if (zoomRotationFilter_ && g_host) g_host->SetZoomRotationFilter(zoomRotationFilter_, zoom, rotation);
        OccupantList list;
        {
            platform::SimProfileScope lap("model maker: occupant list for a zoom or rotation change");
            occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, zoomRotationFilter_,
                                                                0xffffffff);
        }
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "ModelMaker: zoom/rotation %d,%d -> %d,%d: %zu occupants\n", oldZoom, oldRotation, zoom, rotation, list.size());
        if (!list.empty()) {
            inViewIteration_ = true;
            for (cISC4Occupant* occupant : list) LoadOccupantModelsForZoomAndRotation(occupant, zoom, rotation);
            static const bool modelDebug = std::getenv("SC4_MODELDEBUG") != nullptr;
            if (modelDebug) {   // occupants whose models were not made for the new view, counted by type and name
                std::map<std::string, int> stale;
                int total = 0;
                for (cISC4Occupant* occupant : list) {
                    cISC43DPlaceableObject* placeable = Placeable(occupant);
                    if (!placeable) continue;
                    const std::uint32_t zooms = placeable->GetZoomLevelsCreatedFor(), rotations = placeable->GetRotationsCreatedFor();
                    if ((zooms >> zoom & 1) && (rotations >> rotation & 1)) continue;
                    cRZString name;
                    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
                    if (holder) cSCPropertyHelp::GetPropertyValue(holder, 0x00000020, name);
                    char key[160];
                    std::snprintf(key, sizeof key, "type %08x zooms %x models %u %s", occupant->GetType(), zooms, placeable->GetModelCount(),
                                  name.str().c_str());
                    ++stale[key];
                    ++total;
                }
                std::map<std::uint32_t, int> modelCounts;   // buildings by how many model instances they hold
                for (cISC4Occupant* occupant : list) {
                    if (occupant->GetType() != 0x278128a0) continue;
                    if (cISC43DPlaceableObject* placeable = Placeable(occupant)) ++modelCounts[placeable->GetModelCount()];
                }
                for (const auto& [models, count] : modelCounts) std::fprintf(stderr, "ModelMaker: %d buildings hold %u models\n", count, models);
                for (const auto& [key, count] : stale) std::fprintf(stderr, "ModelMaker: stale x%d %s\n", count, key.c_str());
                std::fprintf(stderr, "ModelMaker: zoom %d rotation %d: %d of %zu occupants keep models of another view\n", zoom, rotation,
                             total, list.size());
            }
            occupantManager_->ReleaseOccupantList(list);
            inViewIteration_ = false;
            const SC4RectT<int> city{0, 0, citySizeX_ - 1, citySizeZ_ - 1};
            DoTerrainHidingForCells(city, false);
            if (terrain_) DoTerrainHidingForCells(city, false);
        }
        return;
    }
    const bool cityReady = cityLoaded_;
    // Port (mod "simthread"): 0.3 to 0.7 s in a full 512 city. The simulation thread takes them in pieces, those around the view before its picture.
    if (rotation != oldRotation && !cityReady && !(platform::OnSimThread() && (turned_ = StartWalk(kTurnWalk)))) RemoveModelsInappropriateForRotation(rotation);
    if (cityReady) {
        if (backgroundLoader_) {
            backgroundLoader_->CancelAllLoadTasks();
            loadTaskActive_ = false;
        }
    } else {
        loadTaskActive_ = true;
        if (backgroundLoader_) {
            const SC4Point<int> focus{focusX_, focusZ_};
            backgroundLoader_->StartLoadingForZoomAndRotation(zoom, rotation, loadRect_, focus);
            loadFocusX_ = focusX_;
            loadFocusZ_ = focusZ_;
        }
        return;
    }
    if (zoomRotationFilter_ && g_host) g_host->SetZoomRotationFilter(zoomRotationFilter_, zoom, rotation);
    OccupantList list;
    occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, zoomRotationFilter_, 0xffffffff);
    if (!list.empty()) {
        inViewIteration_ = true;
        for (cISC4Occupant* occupant : list) LoadOccupantModelsForZoomAndRotation(occupant, zoom, rotation);
        occupantManager_->ReleaseOccupantList(list);
        inViewIteration_ = false;
        const SC4RectT<int> city{0, 0, citySizeX_ - 1, citySizeZ_ - 1};
        DoTerrainHidingForCells(city, false);
    }
}

void cSC4ModelMaker::DoViewTranslationChange() {
    if (loadingSuspended_) return;
    unloadPending_ = true;
    if (!backgroundLoading_ || cityLoaded_) {
        if (!occupantManager_) return;
        const double start = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
        OccupantList list;
        occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, modelFilter_, 0xffffffff);
        for (cISC4Occupant* occupant : list) LoadOccupantModelsForZoomAndRotation(occupant, currentZoom_, currentRotation_);
        if (platform::PerfLogOn())
            platform::PerfNote("model maker: view moved, %zu occupants checked in %.1f ms", list.size(), platform::PerfNowMs() - start);
        occupantManager_->ReleaseOccupantList(list);
        return;
    }
    if (loadTaskActive_) {
        UpdateFocusOfBackgroundLoad();
        return;
    }
    if (backgroundLoader_) {
        const SC4Point<int> focus{focusX_, focusZ_};
        backgroundLoader_->StartLoadingForZoomAndRotation(currentZoom_, currentRotation_, loadRect_, focus);
        // Port: the shipped game hidden-pauses the city for every load, and while the view keeps moving (a held scroll,
        // the U-Drive-It camera) a new load starts as soon as one ends, so the clock stops; the built-in mod keeps it going.
        if (g_host && g_host->KeepSimulatorRunningWhileViewMoves()) backgroundLoader_->DropSimulatorPause();
        loadFocusX_ = focusX_;
        loadFocusZ_ = focusZ_;
    }
    loadTaskActive_ = true;
}

void cSC4ModelMaker::DoViewFilterChange(void* oldInfo, void* newInfo) {
    if (!newInfo) return;
    // cSC4ViewFilterInformation is one referenced filter pointer at +0.
    cISC4OccupantFilter* filter = *static_cast<cISC4OccupantFilter**>(newInfo);
    if (filter == viewFilter_) return;
    if (filter) filter->AddRef();
    if (viewFilter_) viewFilter_->Release();
    viewFilter_ = filter;
    if (deferViewUpdate_ || !occupantManager_) return;
    if (StartWalk(kFilterWalk)) return;   // port
    if (turned_) RemoveModelsInappropriateForRotation(currentRotation_);
    filterWalk_.clear();
    walks_ = 0;
    filterWaits_ = false;
    OccupantList list;
    const double start = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
    occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, modelFilter_, 0xffffffff);
    if (!list.empty()) {
        const std::size_t count = list.size();
        const double listed = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
        inViewIteration_ = true;
        for (cISC4Occupant* occupant : list) OccupantFilterIterationFunction(occupant);
        occupantManager_->ReleaseOccupantList(list);
        inViewIteration_ = false;
        const double shown = platform::PerfLogOn() ? platform::PerfNowMs() : 0.0;
        const SC4RectT<int> city{0, 0, citySizeX_ - 1, citySizeZ_ - 1};
        DoTerrainHidingForCells(city, false);
        if (platform::PerfLogOn())
            platform::PerfNote("model maker: view filter changed, %zu occupants listed in %.1f ms, shown or hidden in %.1f ms, terrain hiding %.1f ms", count,
                               listed - start, shown - listed, platform::PerfNowMs() - shown);
    }
    (void)oldInfo;
}

// Port (mod "simthread"): the walk takes seconds in a full 512 city. The simulation thread makes it in pieces (FilterWalkPiece), but a
// picture of the region wants the city whole, and so does who has stopped the simulation.
bool cSC4ModelMaker::StartWalk(Walk walk) {
    const platform::CityLockState& lock = platform::CityLockData();
    if (!platform::CityWorkerExists() || lock.mode != platform::SimThreadMode::Normal || lock.parkDepth != 0 || !cityInitialized_ || wholeCityNow_) return false;
    int cellsX = 0, cellsZ = 0;
    occupantManager_->GetOccupantManagerCellCount(cellsX, cellsZ);
    filterWalk_.resize(static_cast<std::size_t>(cellsX) * static_cast<std::size_t>(cellsZ));
    for (char& waits : filterWalk_) waits = static_cast<char>(waits | walk);
    walks_ |= walk;
    if (walk == kFilterWalk) filterViewWaits_ = true;
    filterWaits_ = true;
    return true;
}

bool cSC4ModelMaker::HasOldModels(cISC4Occupant* occupant) const {
    cISC43DPlaceableObject* placeable = Placeable(occupant);
    return placeable && placeable->GetModelCount() != 0 && (placeable->GetRotationsCreatedFor() & (1u << (currentRotation_ & 0x1f))) == 0 &&
           modelFilter_ && modelFilter_->IsOccupantTypeIncluded(occupant->GetType());   // a car's are no concern of the model maker, and have no marks
}

void cSC4ModelMaker::TakeOldModels(cISC4Occupant* occupant) {
    if (!turned_ || !HasOldModels(occupant)) return;
    cISC43DPlaceableObject* placeable = Placeable(occupant);
    placeable->AddRef();
    placeable->RemoveAll();
    placeable->Release();
}

// The cells within reach of the view's middle as it is now; those of the last load where that is not known.
SC4RectT<int> cSC4ModelMaker::CellsAroundView(int reach) const {
    float x = 0, z = 0, rect[4] = {};
    if (reach <= 0 || !g_host || !g_host->ViewGroundRectangle(x, z, rect)) return groundRect_;
    const int cellX = RoundMagic(x * 0.0625f), cellZ = RoundMagic(z * 0.0625f);
    return {cellX - reach, cellZ - reach, cellX + reach, cellZ + reach};
}

void cSC4ModelMaker::WalkAroundView(int reach) {
    if (!FilterWalkWaiting()) return;
    const double start = platform::PerfNowMs();
    WalkCells(CellsAroundView(reach), kFilterWalk | kTurnWalk, start, -1.0);
    if (platform::PerfLogOn()) platform::PerfNote("model maker: old models within %d cells %.1f ms", reach, platform::PerfNowMs() - start);
}

// False: the time is up (maxMs negative: it never is).
bool cSC4ModelMaker::WalkCells(const SC4RectT<int>& cityCells, int walks, double start, double maxMs) {
    int cellsX = 0, cellsZ = 0;
    occupantManager_->GetOccupantManagerCellCount(cellsX, cellsZ);
    const auto cellOf = [](int cityCell, int count) { return std::clamp(cityCell >> 2, 0, count - 1); };   // 64 m each
    const int x1 = cellOf(cityCells.x1, cellsX), z0 = cellOf(cityCells.z0, cellsZ), z1 = cellOf(cityCells.z1, cellsZ);
    for (int x = cellOf(cityCells.x0, cellsX); x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            char& waits = filterWalk_[static_cast<std::size_t>(x) * static_cast<std::size_t>(cellsZ) + static_cast<std::size_t>(z)];
            const int now = waits & walks;
            if (now == 0) continue;
            waits = static_cast<char>(waits & ~now);
            const int cell[2] = {x + 0x40, z + 0x40};
            OccupantList list;
            occupantManager_->GetOccupantsByOccupantManagerCells(list, cell, cell, modelFilter_, 0xffffffff);
            inViewIteration_ = true;
            for (cISC4Occupant* occupant : list) {
                // LooksLater, by marks of no rotation at all: made at once, also behind a turn. The load that comes with one may be long in coming to it.
                const bool look = turned_ && HasOldModels(occupant) && Placeable(occupant)->GetRotationsCreatedFor() == 0;
                TakeOldModels(occupant);
                if (look && Shown(occupant)) AddModels(occupant, zoom_, rotation_, occupant->GetType(), false);
                if ((now & kFilterWalk) != 0) OccupantFilterIterationFunction(occupant);
            }
            inViewIteration_ = false;
            occupantManager_->ReleaseOccupantList(list);
            const double spent = platform::PerfNowMs() - start;
            if (maxMs >= 0.0 && (spent >= maxMs || (spent >= 2.0 && platform::CityLockWanted()))) return false;
        }
    }
    return true;
}

// The occupants are listed anew for each cell, so none is kept that goes meanwhile; what comes meanwhile has asked the new filter already.
// One that lies on several cells is set again, to the same. Behind the cells in view comes the terrain, which goes by the filter and not by
// what is shown so far: for the whole city as ever (DoTerrainHidingForCells finds the covered cells only so) and as a piece of its own, 13 to
// 33 ms in a full 512 city. Until then no picture is published (ViewFilterWaits, app/NativeSimThread.cpp): the old view stays, then comes the new.
bool cSC4ModelMaker::FilterWalkPiece(double maxMs, int reach) {
    if (filterWalk_.empty() || !occupantManager_) return false;
    const double start = platform::PerfNowMs();
    constexpr int kBoth = kFilterWalk | kTurnWalk;
    const bool filter = (walks_ & kFilterWalk) != 0;
    const SC4RectT<int> city{0, 0, citySizeX_ - 1, citySizeZ_ - 1};
    const bool view = WalkCells(CellsAroundView(reach), kBoth, start, maxMs), waits = ViewFilterWaits();
    const bool over = view && !waits && WalkCells(city, kBoth, start, maxMs);
    const double walked = platform::PerfNowMs();
    const bool ground = view && waits && walked - start < 2.0;   // else the next piece finds the view's cells done
    if (ground) {
        DoTerrainHidingForCells(city, false);
        filterViewWaits_ = false;
    }
    if (over) {
        filterWalk_.clear();
        walks_ = 0;
        filterWaits_ = false;
    }
    if (platform::PerfLogOn())
        platform::PerfNote("model maker: %s piece %.1f ms, terrain hiding %.1f ms%s", filter ? "view filter" : "turn", walked - start, platform::PerfNowMs() - walked,
                           ground ? ", the view is whole" : over ? ", the last" : "");
    return ground || (over && filter);
}

bool cSC4ModelMaker::FinishFilterWalk() {
    if (platform::OnSimThread()) return false;
    bool filter = false;
    while (FilterWalkWaiting() && occupantManager_) filter = FilterWalkPiece(1e9) || filter;
    turned_ = false;
    return filter;
}

void cSC4ModelMaker::UpdateFocusOfBackgroundLoad() {
    if (!backgroundLoading_) return;
    int dx = focusX_ - loadFocusX_;
    if (dx < 0) dx = -dx;
    int dz = focusZ_ - loadFocusZ_;
    if (dz < 0) dz = -dz;
    if (static_cast<std::uint32_t>(dx + dz) <= 4) return;
    if (!backgroundLoader_) return;
    const SC4Point<int> focus{focusX_, focusZ_};
    backgroundLoader_->RefocusLoadToNewViewLocation(loadRect_, focus);
    loadFocusX_ = focusX_;
    loadFocusZ_ = focusZ_;
}

// ---- model creation ---------------------------------------------------------------------------------------------
bool cSC4ModelMaker::ChangeModels(cISC4Occupant* occupant, std::uint32_t type, int layer) {
    if (!occupant) return false;
    if (layer == 0) layer = 3;
    if (type == 0) (void)occupant->GetType();   // quirk: the type is computed and thrown away
    PlaceableModels models(Placeable(occupant));
    if (!models.object()) return false;
    if (!models.Fill()) return true;
    for (std::uint32_t i = 0; i < models.count(); ++i) {
        s3d::cIS3DModelInstance* instance = models.data()[i];
        if (g_host && g_host->RendererHasModelInstance(instance)) {
            g_host->RendererChangeModelInstance(instance, layer);
        }
    }
    return true;
}

bool cSC4ModelMaker::RemoveModels(cISC4Occupant* occupant, std::uint32_t type) {
    if (!occupant) return true;
    if (!inViewIteration_ && terrainHidingFilter_ && terrainHidingFilter_->IsOccupantTypeIncluded(type)) {
        DoTerrainHidingForOccupantCells(occupant, type, false);
    }
    if (cISC43DPlaceableObject* placeable = Placeable(occupant)) {
        placeable->AddRef();
        placeable->RemoveAll();
        placeable->Release();
    }
    return true;
}

void cSC4ModelMaker::RemoveModelsInappropriateForRotation(int rotation) {
    if (!occupantManager_) return;
    OccupantList list;
    occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, modelFilter_, 0xffffffff);
    for (cISC4Occupant* occupant : list) {
        if (cISC43DPlaceableObject* placeable = occupant->GetPlaceableObject()) {
            placeable->AddRef();
            if (placeable->GetModelCount() != 0) {
                const std::uint32_t rotations = placeable->GetRotationsCreatedFor();
                if ((rotations & (1u << (rotation & 0x1f))) == 0) placeable->RemoveAll();
            }
            placeable->Release();
        }
    }
    occupantManager_->ReleaseOccupantList(list);
}

// What the view's filter takes, but for the traffic lights (the stoplight filter's groups) and the stop sign, which has no group,
// among the street props (usage 4) of a traffic circle's cell (port, mod "realistic"). They stay in the city and its saves, for the
// original game and for the mod off; lamps, name signs and lot props are shown as ever.
static bool IsSignal(cISC4Occupant* occupant) {   // a light or a stop sign of a crossing
    constexpr std::uint32_t kStopSign = 0x1dd60000;
    void* raw = nullptr;
    if (occupant->GetType() != kModelOccupantTypeProp || !occupant->QueryInterface(kGZIID_cISC4PropOccupant, &raw) || !raw) return false;
    auto* prop = static_cast<cISC4PropOccupant*>(raw);
    const bool sign = prop->GetPropUsage() == 4 && (occupant->IsOccupantGroup(0x5002) || occupant->IsOccupantGroup(0x5003) || prop->GetPropType() == kStopSign);
    prop->Release();
    return sign;
}

bool cSC4ModelMaker::Shown(cISC4Occupant* occupant) {
    if (!viewFilter_ || !viewFilter_->IsOccupantIncluded(occupant)) return false;
    if (!cSC4NetworkOccupant::TrafficCirclesOn() || !occupantManager_ || !g_host || !IsSignal(occupant)) return true;
    float position[3] = {};
    occupant->GetPosition(position);
    int cell[2] = {};
    g_host->PositionToCityCell(position[0], position[2], cell[0], cell[1]);
    OccupantList pieces;
    bool circle = false;
    if (!occupantManager_->GetOccupantsByStandardCityCells(pieces, cell, cell, kModelOccupantTypeNetwork, 0xffffffffu)) return true;
    for (cISC4Occupant* piece : pieces)
        if (cSC4NetworkOccupant* network = piece->AsNetworkOccupant()) circle = circle || network->IsTrafficCircle();
    occupantManager_->ReleaseOccupantList(pieces);
    return !circle;
}

// The piece became a traffic circle or is none any longer (or looks different in another way, which changes nothing here).
void cSC4ModelMaker::SignalsChanged(cISC4Occupant* piece) {
    if (!occupantManager_ || !g_host) return;
    float position[3] = {};
    piece->GetPosition(position);
    int cell[2] = {};
    g_host->PositionToCityCell(position[0], position[2], cell[0], cell[1]);
    OccupantList props;
    if (!occupantManager_->GetOccupantsByStandardCityCells(props, cell, cell, kModelOccupantTypeProp, 0xffffffffu)) return;
    for (cISC4Occupant* prop : props)
        if (IsSignal(prop) && Shown(prop) != prop->IsFlagSet(2)) OccupantFilterIterationFunction(prop);   // others hide for reasons of their own
    occupantManager_->ReleaseOccupantList(props);
}

bool cSC4ModelMaker::OccupantFilterIterationFunction(cISC4Occupant* occupant) {
    if (!occupant) return true;
    const bool included = Shown(occupant);
    // port: an occupant that was hidden and stays hidden has nothing to take back below (0x20: it animates)
    bool changes = included || occupant->IsFlagSet(2) || occupant->IsFlagSet(0x20);
    if (included) {
        occupant->SetFlag(2);
    } else {
        occupant->ClearFlag(2);
    }
    const std::uint32_t type = occupant->GetType();
    if (!inViewIteration_ && terrainHidingFilter_ && terrainHidingFilter_->IsOccupantTypeIncluded(type)) {
        DoTerrainHidingForOccupantCells(occupant, type, included);
    }
    if (cISC43DPlaceableObject* placeable = Placeable(occupant)) {
        placeable->AddRef();
        changes = changes || placeable->IsVisible();
        if (included && placeable->GetModelCount() == 0 && NeedsModelsNow(occupant, placeable, type)) AddModels(occupant, zoom_, rotation_, type, false);
        placeable->SetVisibility(included);
        placeable->Release();
    }
    if (animationCoordinator_ && changes) animationCoordinator_->SetOccupantAnimation(occupant, included);
    return true;
}

// Port: the original tries again, at every change of the view's filter, to make the models of every shown occupant that has none.
// Two kinds need no try. One was tried for this zoom and rotation and has none there (too small to see, or none in its exemplar);
// whatever changes that takes the marks away (RemoveAll). A network piece keeps the marks of every zoom, so it is tried again. The
// other stands outside the view on cells the running load has yet to come to: the load makes its models in its own time.
bool cSC4ModelMaker::NeedsModelsNow(cISC4Occupant* occupant, cISC43DPlaceableObject* placeable, std::uint32_t type) const {
    if (type != kModelOccupantTypeNetwork && (placeable->GetZoomLevelsCreatedFor() >> (zoom_ & 0x1f) & 1) != 0 &&
        (placeable->GetRotationsCreatedFor() >> (rotation_ & 0x1f) & 1) != 0) return false;
    if (wholeCityNow_ || !backgroundLoading_ || !backgroundLoader_ || !loadTaskActive_) return true;
    SC4CellRect cells{};
    occupant->GetBoundingCityCells(cells);
    const bool inView = groundRect_.x0 <= cells.x1 && cells.x0 <= groundRect_.x1 && groundRect_.z0 <= cells.z1 && cells.z0 <= groundRect_.z1;
    return inView || !backgroundLoader_->StillComesTo(cells);
}

bool cSC4ModelMaker::AddModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type, bool visible) {
    if (!occupant) return false;
    static const char* onlyName = std::getenv("SC4_ONLYBUILDING");   // debug: buildings whose exemplar name lacks this get no models
    if (onlyName && type == kModelOccupantTypeBuilding) {
        cRZString name;
        if (cISCPropertyHolder* holder = occupant->AsPropertyHolder()) cSCPropertyHelp::GetPropertyValue(holder, 0x00000020, name);
        bool keep = false;   // a list separated by '|'
        for (std::string rest = onlyName; !keep;) {
            const std::size_t bar = rest.find('|');
            keep = name.str().find(rest.substr(0, bar)) != std::string::npos;
            if (bar == std::string::npos) break;
            rest = rest.substr(bar + 1);
        }
        if (!keep) return false;
    }
    SC4CellRect cells{};
    occupant->GetBoundingCityCells(cells);
    if (cells.x1 < loadRect_.x0 || loadRect_.x1 < cells.x0 || cells.z1 < loadRect_.z0 ||
        loadRect_.z1 < cells.z0) {
        return false;
    }
    int zoomMask = 1 << (zoom & 0x1f);
    int rotationMask = 1 << (rotation & 0x1f);
    cISC43DPlaceableObject* placeable = occupant->GetOrCreatePlaceableObject();
    if (placeable) placeable->AddRef();
    bool result = false;
    switch (type) {
        case kModelOccupantTypeRetainingWall:
            // i386 0x0024aee0: cSC4LotRetainingWallOccupant::AddRetainingWallModels(occupant, true, false)
            result = g_host && g_host->AddRetainingWallModels(occupant, true, false);
            zoomMask = static_cast<int>(zoomMask_);
            rotationMask = static_cast<int>(rotationMask_);
            break;
        case kModelOccupantTypeMiscA:
        case kModelOccupantTypeUnderground:
            result = LoadUndergroundConnectionModels(occupant, zoom, rotation);
            ApplyLotStateEffect(occupant, type, 0);
            break;
        case kModelOccupantTypeProp: {
            LoadPropModels(occupant, zoom, rotation, type);
            std::uint32_t condition = 0;
            if (GetOccupantLotCondition(occupant, condition)) {
                ApplyLotStateEffect(occupant, type, condition);
            }
            if (!g_utility || !g_utility->OccupantUsesBuildingStyleModels(occupant)) {
                zoomMask = static_cast<int>(zoomMask_);
                rotationMask = static_cast<int>(rotationMask_);
            }
            result = true;
            break;
        }
        case kModelOccupantTypeNetwork: {
            result = LoadNetworkModels(occupant, zoom, rotation);
            ApplyLotStateEffect(occupant, type, 0);
            // A piece whose models do not depend on the view (cISC4NetworkOccupant vslot 0x80 false) keeps them for every zoom
            // and rotation; a pre-built model piece is rebuilt when the view changes.
            if (!g_networkViewDependence || !g_networkViewDependence(occupant)) {
                zoomMask = static_cast<int>(zoomMask_);
                rotationMask = static_cast<int>(rotationMask_);
            }
            break;
        }
        case kModelOccupantTypeBuilding:
            result = LoadBuildingModels(occupant, zoom, rotation, type);
            if (result) {
                void* raw = nullptr;
                if (occupant->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw)) {
                    auto* building = static_cast<cISC4BuildingOccupant*>(raw);
                    DoBuildingCompletionChanged(building);
                    building->Release();
                }
                std::uint32_t condition = 0;
                if (GetOccupantLotCondition(occupant, condition)) {
                    ApplyLotStateEffect(occupant, type, condition);
                }
            }
            break;
        case kModelOccupantTypeNetworkShadow:
            result = LoadNetworkModels(occupant, zoom, rotation);
            CreateOccupantShadow(occupant, zoom, rotation);
            ApplyLotStateEffect(occupant, type, 0);
            break;
        case kModelOccupantTypeLotBaseTexture:
            result = LoadLotBaseTextureModels(occupant, zoom, rotation, type);
            zoomMask = static_cast<int>(zoomMask_);
            rotationMask = static_cast<int>(rotationMask_);
            result = true;
            break;
        case kModelOccupantTypeFoundation:
            result = LoadFoundationModels(occupant, zoom, rotation, type);
            if (result) {
                std::uint32_t condition = 0;
                if (GetOccupantLotCondition(occupant, condition)) {
                    ApplyStateEffectToModels(occupant, type, condition);
                }
                if (!g_utility || !g_utility->FoundationOccupantUsesBuildingStyleModels(occupant)) {
                    zoomMask = static_cast<int>(zoomMask_);
                    rotationMask = static_cast<int>(rotationMask_);
                }
            }
            break;
        case kModelOccupantTypeMiscB:
            result = LoadModelsCommon(occupant, zoom, rotation, type);
            break;
        case kModelOccupantTypeFlora:
            result = LoadFloraModels(occupant, zoom, rotation, type);
            break;
        default:
            break;
    }
    if (visible && (occupant->GetFlags() & kOccupantFlagVisible) != 0 && Shown(occupant)) {
        if (!inViewIteration_ && terrainHidingFilter_ && terrainHidingFilter_->IsOccupantTypeIncluded(type)) {
            DoTerrainHidingForOccupantCells(occupant, type, true);
        }
        if (placeable) placeable->SetVisibility(true);
        if (animationCoordinator_) animationCoordinator_->SetOccupantAnimation(occupant, true);
    }
    if (occupant->GetHighlight() != 0) DoOccupantHilighted(occupant, 0, static_cast<int>(occupant->GetHighlight()));
    if (placeable) {
        placeable->SetZoomLevelsCreatedFor(static_cast<std::uint32_t>(zoomMask));
        placeable->SetRotationsCreatedFor(static_cast<std::uint32_t>(rotationMask));
        placeable->Release();
    }
    return result;
}

bool cSC4ModelMaker::GetOccupantLotCondition(cISC4Occupant* occupant, std::uint32_t& condition) {
    condition = 0;
    if (!occupant) return false;
    float position[3] = {};
    occupant->GetPosition(position);
    int cx = 0;
    int cz = 0;
    if (g_host) g_host->PositionToCityCell(position[0], position[2], cx, cz);
    if (cx < cityRect_.x0 || cx > cityRect_.x1 || cz < cityRect_.z0 || cz > cityRect_.z1) return false;
    static const bool traceManager = std::getenv("SC4_STATEDEBUG") != nullptr;
    if (traceManager && !lotManager_) std::fprintf(stderr, "model maker: lot condition asked before the lot manager is set\n");
    cSC4Lot* lot = lotManager_ ? lotManager_->GetLot(cx, cz, false) : nullptr;
    if (!lot) return false;
    condition = lot->GetCondition();
    static const bool trace = std::getenv("SC4_STATEDEBUG") != nullptr;
    if (trace && condition >= 2) std::fprintf(stderr, "model maker: occupant %08x at cell %d,%d on a lot of condition %u\n", occupant->GetType(), cx, cz, condition);
    return true;
}

bool cSC4ModelMaker::LoadBuildingModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    const bool ok = LoadModelsCommon(occupant, zoom, rotation, type);
    if (ok) CreateOccupantShadow(occupant, zoom, rotation);
    return ok;
}

bool cSC4ModelMaker::LoadFloraModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    const bool ok = LoadModelsCommon(occupant, zoom, rotation, type);
    if (ok) CreateOccupantShadow(occupant, zoom, rotation);
    return ok;
}

bool cSC4ModelMaker::LoadPropModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    if (g_utility && g_utility->OccupantUsesBuildingStyleModels(occupant)) {
        if (LoadModelsCommon(occupant, zoom, rotation, type)) CreateOccupantShadow(occupant, zoom, rotation);
    }
    return true;   // the original always reports success here
}

bool cSC4ModelMaker::LoadModelsCommon(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    if (!occupant || !g_utility) return false;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    const bool lit = holder && holder->HasProperty(0xe83a081d);
    float position[3] = {};
    occupant->GetPosition(position);
    if (type == kModelOccupantTypeFoundation) position[1] += 0.2f;
    std::uint32_t orientation = 0;
    int state = 0;
    g_utility->GetOccupantOrientationAndState(occupant, orientation, state);
    std::vector<std::uint32_t> ids;
    std::vector<float> offsets;
    std::uint32_t extraA = 0;
    std::uint32_t extraB = 0;
    g_utility->GetAllModelInstanceIDs(ids, &offsets, occupant, zoom, rotation, state, lit, orientation, &extraA,
                                      &extraB);
    const int modelCount = static_cast<int>(ids.size());
    if (modelCount < 1) return false;
    const cGZPersistResourceKey key{extraA, extraB, 0};   // the pair the utility handed back
    bool result = false;
    for (int i = 0; i < modelCount; ++i) {
        const std::uint32_t instanceId = ids[i];
        if (instanceId == 0) {
            if (i == 0) result = false;
            continue;
        }
        const float* offset = nullptr;
        float offsetStorage[3] = {0, 0, 0};
        if (offsets.size() >= static_cast<std::size_t>(i) * 3 + 3) {
            offsetStorage[0] = offsets[static_cast<std::size_t>(i) * 3 + 0];
            offsetStorage[1] = offsets[static_cast<std::size_t>(i) * 3 + 1];
            offsetStorage[2] = offsets[static_cast<std::size_t>(i) * 3 + 2];
            if (offsetStorage[0] != 0.0f || offsetStorage[1] != 0.0f || offsetStorage[2] != 0.0f) offset = offsetStorage;
        }
        cGZPersistResourceKey modelKey = key;
        modelKey.instance = instanceId;
        s3d::cIS3DModelInstance* instance =
            AddModel(occupant, modelKey, rotation, state, lit, position, offset);
        if (i == 0) result = instance != nullptr;
        if (!instance) continue;
        if (type == kModelOccupantTypeBuilding && i == 0) {
            void* raw = nullptr;
            if (occupant->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw)) {
                auto* building = static_cast<cISC4BuildingOccupant*>(raw);
                if (g_host) g_host->EnsureBuildingFoundation(occupant, building, position[0], position[2]);
                building->Release();
            }
            instance->SetProperties(instance->GetProperties() | 0x40);
        } else if (type == kModelOccupantTypeProp) {
            // 0x100313670: a prop carrying 0x4a70d491 (not animatable) gets 0x22 with bit 0 and bit 1 cleared first;
            // every other prop only gains 0x20.
            const std::uint32_t properties = static_cast<std::uint32_t>(instance->GetProperties());
            const bool notAnimatable = holder && holder->HasProperty(0x4a70d491);
            instance->SetProperties(static_cast<int>(notAnimatable ? ((properties & 0xffffffdcu) | 0x22u) : (properties | 0x20u)));
        } else if (type == kModelOccupantTypeFlora) {
            instance->SetProperties(static_cast<int>(static_cast<std::uint32_t>(instance->GetProperties()) | 0x80u));
        }
        std::uint8_t tint = 0;
        if (holder) cSCPropertyHelp::GetPropertyValue(holder, 0xe9f0fa86, tint);
        if (tint != 0) {
            s3d::SC4DrawAttributes attributes = instance->GetDrawAttributes();
            attributes.flags |= 4u;
            instance->SetDrawAttributes(attributes);
        }
    }
    return result;
}

// i386 0x00249518. A foundation drawn with building-style models goes the common way; any other gets a cSC4FoundationModel: the
// exemplar's side (0x68fcff37) and top (0x68fcff38) texture ids, five per zoom level, and their texture world sizes (0xc911eda0 /
// 0xc911eda1, 16 by default), the occupant's box with its top raised by 0.2, reaching down to the ground; it joins the occupant's
// placeable object. (The original also reads 0x88fcc3e3 into a local it never uses.)
bool cSC4ModelMaker::LoadFoundationModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    if (!occupant) return false;
    if (g_utility && g_utility->FoundationOccupantUsesBuildingStyleModels(occupant)) {
        return LoadModelsCommon(occupant, zoom, rotation, type);
    }
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();   // occupant vslot 0x18
    float sideSize = 16.0f, topSize = 16.0f;
    std::vector<std::uint32_t> sideIds, topIds;
    if (holder) {
        cSCPropertyHelp::GetPropertyValue(holder, 0x68fcff37u, sideIds);
        cSCPropertyHelp::GetPropertyValue(holder, 0xc911eda0u, sideSize);
        cSCPropertyHelp::GetPropertyValue(holder, 0x68fcff38u, topIds);
        cSCPropertyHelp::GetPropertyValue(holder, 0xc911eda1u, topSize);
    }
    if (!sideIds.empty()) sideIds.resize(5, 0u);   // the original reads five entries from the property's array
    if (!topIds.empty()) topIds.resize(5, 0u);
    auto* model = new cSC4FoundationModel();
    model->AddRef();
    model->SetTextureIDs(sideIds.empty() ? nullptr : sideIds.data(), topIds.empty() ? nullptr : topIds.data());
    model->SetTextureWorldSize(sideSize, topSize);
    cS3DBoundingBox box;
    occupant->GetBoundingBox(box.min, box.max);   // occupant vslot 0x28
    box.max[1] += 0.2f;                           // 0x00a707b8
    model->SetWorldBounds(box);
    model->AdjustHeightToTerrain(true);
    model->SetOwner(occupant);
    if (cISC43DPlaceableObject* placeable = occupant->GetPlaceableObject())   // occupant vslot 0x4c
        placeable->AddModel(reinterpret_cast<cIS3DModelInstance*>(static_cast<s3d::cIS3DModelInstance*>(model)));
    model->Release();
    return true;
}

bool cSC4ModelMaker::LoadLotBaseTextureModels(cISC4Occupant* occupant, int zoom, int rotation, std::uint32_t type) {
    // The lot base texture occupant (0x97f6d98) builds its cell models itself: vslot 0x50 LoadModels(false).
    void* raw = nullptr;
    if (occupant && occupant->QueryInterface(kGZIID_cISC4LotBaseTextureOccupant, &raw)) {
        auto* lotTexture = static_cast<cISC4LotBaseTextureOccupant*>(raw);
        lotTexture->LoadModels(false);
        lotTexture->Release();
    }
    (void)zoom;
    (void)rotation;
    (void)type;
    return true;
}

bool cSC4ModelMaker::LoadNetworkModels(cISC4Occupant* occupant, int zoom, int rotation) {
    // The original asks the occupant for cISC4NetworkOccupant (iid 0xa821ef94) and calls its vslot 0x108
    // GetModelInstances(zoom, rotation, out, 10, count): the occupant's own model instance (the port's stand-in is
    // cSC4NetworkOccupantModel, see sc4/NetworkOccupantModel.h) and, for a pre-built model piece, its model and support
    // model; every instance goes into the placeable object. A power pole (0x2890d4de) answers its own GetModelInstances
    // (i386 0x0024995e, vslot 0x60 of its other base): the native factory routes it to cSC4PowerPoleOccupant.
    if (!occupant || !g_networkModelFactory) return false;
    s3d::cIS3DModelInstance* models[10] = {};
    const int count = g_networkModelFactory(occupant, zoom, rotation, models, 10);   // one reference each
    if (count <= 0) return false;
    cISC43DPlaceableObject* placeable = occupant->GetOrCreatePlaceableObject();
    if (placeable) placeable->AddRef();
    for (int i = 0; i < count; ++i) {
        if (!models[i]) continue;
        if (placeable) placeable->AddModel(reinterpret_cast<cIS3DModelInstance*>(models[i]));
        models[i]->Release();
    }
    if (placeable) placeable->Release();
    return placeable != nullptr;
}

// i386 0x00245296: the pipe and subway connections (types 0x2a183167 / 0x8a13918a) hand out their model instances
// (GetModelInstances, up to 10), which go into the occupant's placeable object; true when there was one.
bool cSC4ModelMaker::LoadUndergroundConnectionModels(cISC4Occupant* occupant, int zoom, int rotation) {
    if (!occupant) return false;
    s3d::cIS3DModelInstance* models[10] = {};
    int count = 0;
    const std::uint32_t type = occupant->GetType();
    if ((type == kModelOccupantTypeUnderground || type == kModelOccupantTypeMiscA) && g_connectionModelFactory)
        count = g_connectionModelFactory(occupant, zoom, rotation, models, 10);
    cISC43DPlaceableObject* placeable = occupant->GetPlaceableObject();
    if (placeable) placeable->AddRef();
    for (int i = 0; i < count; ++i) {
        if (!models[i]) continue;
        if (placeable) placeable->AddModel(reinterpret_cast<cIS3DModelInstance*>(models[i]));
        models[i]->Release();
    }
    if (placeable) placeable->Release();
    return count > 0;
}

bool cSC4ModelMaker::ApplyStateEffectToModels(cISC4Occupant* occupant, std::uint32_t type,
                                              std::uint32_t condition) {
    if (type == kModelOccupantTypeMiscA || type == kModelOccupantTypeProp || type == kModelOccupantTypeNetwork) {
        ApplyLotStateEffect(occupant, type, condition);
        return true;
    }
    if (type == kModelOccupantTypeBuilding || type == kModelOccupantTypeUnderground) {
        ApplyLotStateEffect(occupant, type, condition);
        return true;
    }
    if (type == kModelOccupantTypeFoundation) {
        void* raw = nullptr;
        // cISC4FoundationOccupant vslot 0x48 == 2 (the "not a foundation" case) keeps the models as they are
        if (occupant->QueryInterface(0xc8fce101, &raw)) {
            static_cast<cIGZUnknown*>(raw)->Release();
        }
        if (condition == 1) ApplyLotStateEffect(occupant, type, condition);
        return true;
    }
    return true;
}

// Every material record of every model instance of `models` (cS3DMeshAndMaterial, iid 0x26a68448), copied out, changed
// by `edit` and written back when it reports a change. The draw reads the records every frame, so the change shows at once.
namespace {
template <class Edit> bool EditMaterials(cISC43DPlaceableObject* models, Edit edit) {
    PlaceableModels list(models);
    if (!list.Fill()) return false;
    bool changed = false;
    for (std::uint32_t i = 0; i < list.count(); ++i) {
        s3d::cIS3DModelInstance* instance = list.data()[i];
        void* raw = nullptr;
        if (!instance || !instance->QueryInterface(s3d::kGZIID_cIS3DMeshAndMaterial, &raw) || !raw) continue;
        auto* meshes = static_cast<s3d::cS3DMeshAndMaterial*>(raw);
        for (s3d::MaterialRecord& record : meshes->Materials()) {
            s3d::cS3DMaterial material;
            std::memcpy(&material, record.data(), sizeof material);
            if (edit(material)) {
                std::memcpy(record.data(), &material, sizeof material);
                changed = true;
                s3d::LookChanged(instance);
            }
        }
        meshes->Release();
    }
    return changed;
}
// The second texture layer a swap fills (the original's material bytes +0x20..+0x30 on i386).
void SetSwapLayer(s3d::cS3DMaterial& m, std::uint32_t textureId, std::uint64_t binding, bool lit, float scale) {
    s3d::S3DMaterialLayer& layer = m.layers[1];
    m.layerCount = 2;
    layer.textureId = textureId;
    layer.texture = binding;
    layer.used = 2;                                // texture environment: decal
    if (lit) {
        layer.pad15 = 0;                           // the base layer's coordinates
        layer.pad16 = 0;
        layer.sampler[0] = 2; layer.sampler[1] = 2; layer.sampler[2] = 0; layer.sampler[3] = 0;
    } else {
        layer.pad16 = 1;                           // with the inverse-scale texture transform
        layer.sampler[0] = 3; layer.sampler[1] = 3; layer.sampler[2] = 1; layer.sampler[3] = 1;
    }
    layer.scale = scale;
}
}  // namespace

// i386 0x0048F380 (model-maker.md 12.4): a material showing a swapped layer goes back to its static one.
bool cSC4ModelMaker::RestoreStaticTextures(cISC43DPlaceableObject* models) {
    return EditMaterials(models, [](s3d::cS3DMaterial& m) {
        if (m.layerCount <= 1) return false;
        m.layerCount = 1;
        m.layers[1].texture = 0;
        return true;
    });
}

// i386 0x004906B0 as the state effect calls it (a = 2, b = 0): every material shows `binding` on its second layer.
void cSC4ModelMaker::ApplyTextureToModels(cISC43DPlaceableObject* models, std::uint64_t binding, float scale) {
    EditMaterials(models, [&](s3d::cS3DMaterial& m) {
        SetSwapLayer(m, 0, binding, false, scale);
        return true;
    });
}

// i386 0x00490820 (delta 0x8000, a = 2, b = 1): a textured material shows the texture `delta` instances on (the lit windows)
// over its own; one that has none stays static. True when one load succeeded.
bool cSC4ModelMaker::SwapTexturesByOffset(cISC43DPlaceableObject* models, std::uint32_t delta) {
    if (!g_host) return false;
    bool loaded = false;
    EditMaterials(models, [&](s3d::cS3DMaterial& m) {
        if (m.layerCount == 0 || m.layers[0].texture == 0) return false;
        m.layerCount = 1;
        m.layers[1].texture = 0;
        const std::uint64_t swapped = g_host->SwappedTexture(m.layers[0].texture, delta);
        if (swapped) {
            SetSwapLayer(m, m.layers[0].textureId + delta, swapped, true, 1.0f);
            loaded = true;
        }
        return true;
    });
    return loaded;
}

// model-maker.md 9.1, x = 0: a building answers itself; a network piece its lit flag; a prop with the night-light property
// (0x4a9f188b) the lit flag of the building on the lot at its cells' centre.
bool cSC4ModelMaker::IsOccupantLit(cISC4Occupant* occupant) {
    void* raw = nullptr;
    if (occupant->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw) && raw) {   // 0x87dda3a9 slot 0x40
        auto* building = static_cast<cISC4BuildingOccupant*>(raw);
        const bool lit = building->IsLit();
        building->Release();
        return lit;
    }
    std::uint32_t flags = 0;   // a network piece (0xa821ef94) answers its lit flag (slot 0xf0, flag 0x20000000)
    if (g_host && g_host->NetworkPieceFlags(occupant, kNetworkFlagLit, flags)) return (flags & kNetworkFlagLit) != 0;
    if (occupant->QueryInterface(kGZIID_cISC4PropOccupant, &raw) && raw) {        // 0xe9793a65
        static_cast<cIGZUnknown*>(raw)->Release();
        std::vector<std::uint8_t> nightLight;
        cISCPropertyHolder* holder = occupant->AsPropertyHolder();
        if (!holder || !cSCPropertyHelp::GetPropertyValue(holder, 0x4a9f188b, nightLight) || nightLight.empty() || nightLight[0] == 0)
            return false;
        SC4CellRect cells{};
        occupant->GetBoundingCityCells(cells);
        cSC4Lot* lot = lotManager_ ? lotManager_->GetLot((cells.x0 + cells.x1) >> 1, (cells.z0 + cells.z1) >> 1, false) : nullptr;
        cIGZUnknown* building = lot ? lot->GetBuilding() : nullptr;                 // lot slot 0xc0
        if (!building || !building->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw) || !raw) return false;
        auto* lotBuilding = static_cast<cISC4BuildingOccupant*>(raw);
        const bool lit = lotBuilding->IsLit();
        lotBuilding->Release();
        return lit;
    }
    return false;
}

// i386 0x0024a2bc (model-maker.md 9.1): the state an occupant's models show. x = 0 lit (the night textures when lit), 2..6
// the five dynamic textures (abandoned, run down, burnt...), anything else (or a missing texture) the static textures.
// Occupants whose exemplar sets 0x09f00e59 keep their models as they are.
void cSC4ModelMaker::ApplyLotStateEffect(cISC4Occupant* occupant, std::uint32_t type, std::uint32_t condition) {
    (void)type;
    if (!occupant) return;
    bool keep = false;
    if (cISCPropertyHolder* holder = occupant->AsPropertyHolder()) cSCPropertyHelp::GetPropertyValue(holder, 0x09f00e59, keep);
    if (keep) return;
    cISC43DPlaceableObject* models = Placeable(occupant);
    if (!models) return;
    if (condition == 0) {
        // lit and a night texture loaded: done; otherwise (not lit, or no texture had a +0x8000 twin) the static textures
        if (IsOccupantLit(occupant) && SwapTexturesByOffset(models, 0x8000)) {
            ChangeModels(occupant, kModelOccupantTypeBuilding, 2);
            return;
        }
    } else if (condition >= 2 && condition <= 6) {
        static const int kConditionToSlot[7] = {-1, -1, 0, 1, 4, 2, 3};
        const int slot = kConditionToSlot[condition];
        if (!dynamicBinding_[slot]) RebuildDynamicTexture(slot);
        static const bool trace = std::getenv("SC4_STATEDEBUG") != nullptr;
        if (trace) std::fprintf(stderr, "model maker: state %u on occupant %08x: dynamic texture %d binding %llx\n", condition,
                                occupant->GetType(), slot, static_cast<unsigned long long>(dynamicBinding_[slot]));
        if (const std::uint64_t binding = dynamicBinding_[slot]) {
            ApplyTextureToModels(models, binding, g_host ? g_host->DynamicTextureScale() : 1.0f);
            ChangeModels(occupant, kModelOccupantTypeBuilding, 2);
            return;
        }
    }
    if (RestoreStaticTextures(models)) ChangeModels(occupant, kModelOccupantTypeBuilding, 2);
}

// i386 0x002471e4 (model-maker.md 11.2): dynamic texture `slot` is the texture 0x294ecdd0 (slots 0..3) or 0x894fd650 (slot 4)
// at the view's zoom, tinted by the light colour. ColorToColorARGB8 (i386 0x0067fedc): each channel is round(256 f), read from
// the bits of f + 49152 (the float's last mantissa step there is 1/256), 256 giving 255.
void cSC4ModelMaker::RebuildDynamicTexture(int slot) {
    if (slot < 0 || slot > 4 || !g_host) return;
    const auto channel = [](float value) -> std::uint32_t {
        const float shifted = value + 49152.0f;
        std::int32_t bits = 0;
        std::memcpy(&bits, &shifted, sizeof bits);
        const std::int32_t n = bits - 0x47400000;
        return static_cast<std::uint8_t>(n - (n >> 8));
    };
    const std::uint32_t tint = 0xff000000u | (channel(lighting_[0]) << 16) | (channel(lighting_[1]) << 8) | channel(lighting_[2]);
    const std::uint32_t instance = (slot < 4 ? 0x294ecdd0u : 0x894fd650u) + static_cast<std::uint32_t>(g_host->ViewZoom());
    if (const std::uint64_t binding = g_host->DynamicTexture(instance, tint)) dynamicBinding_[slot] = binding;
}

// i386 0x00246820: the occupant's cells, cut to the city; the flags of those cells are worked out again, and the terrain is
// redisplayed where one changed. (A foundation of usage 2 that is being shown hides its cells outright first.)
bool cSC4ModelMaker::DoTerrainHidingForOccupantCells(cISC4Occupant* occupant, std::uint32_t type, bool hide) {
    if (!occupant) return false;
    SC4CellRect cells{};
    occupant->GetBoundingCityCells(cells);
    SC4RectT<int> rect{cells.x0, cells.z0, cells.x1, cells.z1};
    if (rect.x1 < rect.x0 || rect.z1 < rect.z0) return false;
    SC4RectT<int> clipped;
    if (!clipped.IntersectRect(rect, cityRect_)) return false;
    const bool hideAll = type == kModelOccupantTypeFoundation && hide && g_host && g_host->FoundationUsage(occupant) == 2;
    if (!DoTerrainHidingForCells(clipped, hideAll)) return false;
    if (g_host) g_host->TerrainRedisplay(SC4RectT<int>{clipped.x0, clipped.z0, clipped.x1 + 1, clipped.z1 + 1});
    return true;
}

// i386 0x00246020. Each cell of the rectangle gets the flags the occupants standing on it ask for (those the current
// view shows):
//   a network piece hides the cell's triangles unless its flags say otherwise (0x4000 see-through: nothing; 0x8000000
//   neither; 0x2000000 / 0x4000000 keep the first / second; 0x1000000 flips the cell's diagonal), and an underground piece
//   adds the triangles it hides;
//   a foundation of usage 2 on a lot with flag 1 and one of flags 2 / 4 hides both;
//   a pipe or subway connection hides both;
//   a lot's base texture marks the cells an opaque texture covers.
// True when a cell's flags changed. Quirk kept: the base texture is asked about cells counted from the rectangle's corner,
// not city cells, so only the whole-city pass (a rectangle that starts at cell 0, 0) finds its covered cells.
bool cSC4ModelMaker::DoTerrainHidingForCells(const SC4RectT<int>& rect, bool hideAll) {
    if (!g_host) return false;
    if (hideAll) {
        for (int x = rect.x0; x <= rect.x1; ++x) {
            for (int z = rect.z0; z <= rect.z1; ++z) {
                const std::uint32_t flags = g_host->TerrainCellFlags(x, z);
                const std::uint32_t hidden = (flags & 0xfffffff8u) | 3u;
                if (flags != hidden) g_host->TerrainSetCellFlags(x, z, hidden);
            }
        }
    }
    const int sizeX = rect.x1 - rect.x0 + 1;
    const int sizeZ = rect.z1 - rect.z0 + 1;
    if (sizeX <= 0 || sizeZ <= 0) return false;
    std::vector<std::uint32_t> wanted(static_cast<std::size_t>(sizeX) * static_cast<std::size_t>(sizeZ));
    const auto at = [&wanted, sizeZ](int x, int z) -> std::uint32_t& { return wanted[static_cast<std::size_t>(x) * static_cast<std::size_t>(sizeZ) + static_cast<std::size_t>(z)]; };
    g_host->TerrainCellFlagsIn(rect, wanted.data());
    for (std::uint32_t& flags : wanted) flags &= 0xfffffff8u;
    if (occupantManager_) {
        OccupantList occupants;
        const int low[2] = {rect.x0, rect.z0}, high[2] = {rect.x1, rect.z1};
        // the current view's filter (+0x58 on i386): the normal view leaves the underground pieces out, the pipe and
        // subway views let them hide the ground above them
        // port: only the types that hide anything (terrainHidingFilter_) are asked of the view's filter; the loop below skips the rest.
        // Over the whole city the box leaves nothing out, so the type comes first there.
        struct HidingFilter final : cSC4OccupantFilter {
            cISC4OccupantFilter* types = nullptr;
            cISC4OccupantFilter* view = nullptr;
            bool boxFirst = false;
            bool IsOccupantIncluded(cISC4Occupant* occupant) override {
                return (!types || types->IsOccupantTypeIncluded(occupant->GetType())) && (!view || view->IsOccupantIncluded(occupant));
            }
            bool AskAfterBox() const override { return boxFirst; }
            cISC4OccupantFilter* TypesFirst() const override { return boxFirst ? nullptr : types; }   // else the box is asked of every type
        } filter;
        filter.AddRef();
        filter.types = terrainHidingFilter_;
        filter.view = viewFilter_;
        const bool wholeCity = sizeX == citySizeX_ && sizeZ == citySizeZ_;
        filter.boxFirst = !wholeCity && viewFilter_ && viewFilter_->AskAfterBox();
        occupantManager_->GetOccupantsByStandardCityCells(occupants, low, high, &filter, 0xffffffffu);
        for (cISC4Occupant* occupant : occupants) {
            if (!occupant) continue;
            const std::uint32_t type = occupant->GetType();
            SC4CellRect cells{};
            occupant->GetBoundingCityCells(cells);
            // the occupant's cells inside the rectangle, counted from the rectangle's corner
            const int x0 = std::max(cells.x0 - rect.x0, 0), z0 = std::max(cells.z0 - rect.z0, 0);
            const int x1 = std::min(cells.x1 - rect.x0 + 1, sizeX), z1 = std::min(cells.z1 - rect.z0 + 1, sizeZ);
            std::uint32_t keep = 0xffffffffu, bits = 0;
            if (type == kModelOccupantTypeNetwork) {
                std::uint32_t flags = 0;
                if (g_host->NetworkPieceFlags(occupant, 0x4000u | 0x1000000u | 0x2000000u | 0x4000000u | 0x8000000u, flags) && (flags & 0x4000u) == 0) {
                    if (flags & 0x1000000u) bits |= 8;
                    if ((flags & 0x8000000u) == 0) {
                        if ((flags & 0x2000000u) == 0) bits |= 1;
                        if ((flags & 0x4000000u) == 0) bits |= 2;
                    }
                    keep = 0xfffffff7u;
                }
                bool even = false, odd = false;
                if (g_host->UndergroundHiddenTriangles(occupant, even, odd)) {
                    if (even) bits |= 1;
                    if (odd) bits |= 2;
                }
                if (bits == 0 && keep == 0xffffffffu) continue;
            } else if (type == kModelOccupantTypeFoundation) {
                std::uint32_t lotFlags = 0;
                if (g_host->FoundationUsage(occupant) != 2 || !g_host->LotFlagsAt(cells.x0, cells.z0, lotFlags) || (lotFlags & 1) == 0 || (lotFlags & 6) == 0) continue;
                bits = 3;
            } else if (type == kModelOccupantTypeLotBaseTexture) {
                for (int x = x0; x < x1; ++x) {
                    for (int z = z0; z < z1; ++z) {
                        bool covered = false;
                        if (g_host->BaseTextureCellCovered(occupant, x, z, covered) && covered) at(x, z) |= 4;
                    }
                }
                continue;
            } else if (type == kModelOccupantTypeUnderground || type == kModelOccupantTypeMiscA) {
                bits = 3;
            } else {
                continue;
            }
            for (int x = x0; x < x1; ++x)
                for (int z = z0; z < z1; ++z) at(x, z) = (at(x, z) & keep) | bits;
        }
        occupantManager_->ReleaseOccupantList(occupants);
    }
    bool changed = false;
    std::vector<std::uint32_t> now(wanted.size());   // setting a cell's flags changes no other cell's
    g_host->TerrainCellFlagsIn(rect, now.data());
    const std::uint32_t* was = now.data();
    for (int x = 0; x < sizeX; ++x) {
        for (int z = 0; z < sizeZ; ++z) {
            if (*was++ == at(x, z)) continue;
            g_host->TerrainSetCellFlags(rect.x0 + x, rect.z0 + z, at(x, z));
            changed = true;
        }
    }
    return changed;
}

// 0x100313a00. Buildings (unless flagged 0xea3209f9), props (only at shadow quality 3 and up and with property 0x8a5e5db8), flora and
// the occupants of type 0x2890d4de cast shadows; a "no shadow" property (0x29244db) stops all of them. The model of the occupant at the
// highest zoom that has one (counting down from the view's) must be at least as tall on screen as the minimum; its textured meshes
// then become shadow decals on the terrain's land overlay, projected along the light by CalcShadowProjection inside the overlay manager.
bool cSC4ModelMaker::CreateOccupantShadow(cISC4Occupant* occupant, int zoom, int rotation) {
    if (!occupant || !g_host || !resourceManager_) return false;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    if (holder) {
        bool noShadow = false;
        const bool found = cSCPropertyHelp::GetPropertyValue(holder, 0x29244db, noShadow);
        if (noShadow && found) return false;
    }
    std::uint32_t orientation = 0;
    int state = 0;
    if (g_utility) g_utility->GetOccupantOrientationAndState(occupant, orientation, state);
    const int quality = g_host->ShadowRenderQuality();
    void* raw = nullptr;
    if (occupant->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw) && raw) {
        static_cast<cIGZUnknown*>(raw)->Release();
        bool flagged = false;
        const bool found = holder && cSCPropertyHelp::GetPropertyValue(holder, 0xea3209f9, flagged);
        if (flagged && found) return false;
    } else {
        raw = nullptr;
        if (occupant->QueryInterface(0xe9793a65, &raw) && raw) {                     // a prop
            static_cast<cIGZUnknown*>(raw)->Release();
            bool castsShadow = false;
            const bool found = quality >= 3 && holder && cSCPropertyHelp::GetPropertyValue(holder, 0x8a5e5db8, castsShadow);
            if (!(found && castsShadow)) return false;
        } else {
            raw = nullptr;
            if (occupant->QueryInterface(0xa9c05c85, &raw) && raw) {                  // flora
                static_cast<cIGZUnknown*>(raw)->Release();
            } else {
                if (occupant->GetType() != 0x2890d4de) return false;
                state = 0;
            }
        }
    }
    const bool lit = holder && holder->HasProperty(0xe83a081d);
    if (zoom < 0) return false;
    const int nextRotation = (rotation + 1) % 4;
    for (int z = zoom; z >= 0; --z) {
        cGZPersistResourceKey key{0x5ad0e817, 0xbadb57f1, 0};
        key.instance = g_host->GetModelInstanceID(occupant, z, nextRotation, state, lit, &key.type, &key.group);
        if (key.instance == 0) continue;
        void* resourceRaw = nullptr;
        int verdict = 4;                                                  // 4: try a lower zoom, 2: cast the shadow, 1: no shadow at all
        cS3DBoundingBox modelBounds{{1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        std::vector<s3d::ShadowMeshData> meshes;
        if (resourceManager_->GetResource(key, 0x9ad0e7e3, &resourceRaw, 0, nullptr) && resourceRaw) {
            auto* model = static_cast<s3d::cIS3DResModel*>(static_cast<cIGZUnknown*>(resourceRaw));
            const bool haveMeshes = model->GetShadowMeshes(meshes);
            if (haveMeshes && !meshes.empty() && (quality > 3 || meshes.size() == 1)) {
                model->ComputeBounds(modelBounds);
                verdict = 2 - (((modelBounds.max[1] - modelBounds.min[1]) * g_host->ShadowViewScale() < g_host->ShadowMinimumHeight()) ? 1 : 0);
            }
            static_cast<cIGZUnknown*>(resourceRaw)->Release();
        }
        if (verdict == 4) continue;
        if (verdict != 2) return false;

        // the model's transform, turned a quarter (the shadow code's own correction of the model's facing)
        cS3DTransform transform;
        float position[3] = {0.0f, 0.0f, 0.0f};
        occupant->GetPosition(position);
        FindModelTransform(holder, lit, state, position, nullptr, transform);
        constexpr float kQuarterCos = 4.371139e-08f;                      // 0x100a18174 (and its negative at 0x100a18a40)
        float* r = &transform.rotation[0][0];
        for (int row = 0; row < 3; ++row) {
            const float a = r[3 * row], c = r[3 * row + 2];
            r[3 * row + 2] = c * -kQuarterCos - a;
            r[3 * row] = c - a * kQuarterCos;
        }
        transform.flags = static_cast<std::uint8_t>(transform.flags | 4);
        transform.changeCounter = static_cast<std::uint8_t>(transform.changeCounter + 1);
        cS3DBoundingBox worldModelBounds = modelBounds;
        SC4ViewUtilities::TransformBoundingBox(transform, worldModelBounds);

        IShadowOverlay* overlay = g_host->ShadowOverlay(0);
        cS3DBoundingBox occupantBounds{{1.0f, 1.0f, 1.0f}, {0.0f, 0.0f, 0.0f}};
        for (const s3d::ShadowMeshData& mesh : meshes) {
            if (mesh.textureLayers == 0 || mesh.points.size() < 3) continue;
            if (!overlay) continue;
            occupant->GetBoundingBox(occupantBounds.min, occupantBounds.max);
            const std::uint32_t id = overlay->AddShadow(mesh.texture, static_cast<int>(mesh.points.size()), mesh.points.data(), mesh.uvs.data(),
                                                        quality >= 5 ? worldModelBounds : occupantBounds, transform);
            if (id != 0xffffffffu)
                if (cISC43DPlaceableObject* placeable = Placeable(occupant)) placeable->AddOverlay(id);
        }
        return true;
    }
    return false;
}

void cSC4ModelMaker::LoadOccupantModelsForZoomAndRotation(cISC4Occupant* occupant, int zoom, int rotation) {
    if (!occupant || !g_utility) return;
    platform::SimProfileScope profile("model maker: occupant models for zoom and rotation");
    TakeOldModels(occupant);   // port: else they would only be turned below, which a whole removal never leads to
    const std::uint32_t zoomBit = 1u << (zoom & 0x1f);
    const std::uint32_t rotationBit = 1u << (rotation & 0x1f);
    cISC43DPlaceableObject* placeable = Placeable(occupant);
    bool rebuild = false;
    if (placeable) {
        placeable->AddRef();
        const std::uint32_t zooms = placeable->GetZoomLevelsCreatedFor();
        const std::uint32_t rotations = placeable->GetRotationsCreatedFor();
        if ((zooms & zoomBit) == 0 || (rotations & rotationBit) == 0) {
            rebuild = true;
        }
        placeable->Release();
    } else {
        rebuild = true;
    }
    if (!rebuild) return;
    if (placeable && placeable->GetModelCount() != 0) {
        const int modelClass = g_utility->GetOccupantModelClass(occupant);
        if (modelClass == -0x55edc407) return;   // the occupant's model class has no per-view instances
        // The zoom and rotation the existing models were made for: the lowest bit of each mask (5 = none).
        auto lowestBit = [](std::uint32_t mask, int last) {
            for (int i = 0; i <= last; ++i)
                if (mask & (1u << i)) return i;
            return 5;
        };
        const int madeZoom = lowestBit(placeable->GetZoomLevelsCreatedFor(), 4);
        const int madeRotation = lowestBit(placeable->GetRotationsCreatedFor(), 3);
        std::uint32_t orientation = 0;
        int state = 0;
        g_utility->GetOccupantOrientationAndState(occupant, orientation, state);
        cISCPropertyHolder* holder = occupant->AsPropertyHolder();
        const bool lit = holder && holder->HasProperty(0xe83a081d);
        std::vector<std::uint32_t> existing;
        std::vector<std::uint32_t> target;
        g_utility->GetAllModelInstanceIDs(target, nullptr, occupant, zoom, rotation, state, lit, orientation, nullptr, nullptr);
        if (madeZoom != 5 && madeRotation != 5)
            g_utility->GetAllModelInstanceIDs(existing, nullptr, occupant, madeZoom, madeRotation, state, lit, orientation,
                                              nullptr, nullptr);
        if (existing == target) {
            // The same models serve the new view. A rotation only turns them in place (unless the occupant carries
            // property 0x4835c6a6 or is lit), facing the camera's new angle.
            if (madeRotation == rotation) return;
            if (holder && holder->GetProperty(0x4835c6a6)) {
                // falls through to the rebuild below
            } else {
                if (lit) return;
                std::uint32_t count = static_cast<std::uint32_t>(placeable->GetModelCount());
                std::vector<cIS3DModelInstance*> models(count);
                if (count) placeable->GetModels(models.data(), count);
                const float angle = -rotationAngle_;
                const float sine = std::sin(angle), cosine = std::cos(angle);
                for (cIS3DModelInstance* model : models) {
                    auto* instance = reinterpret_cast<s3d::cIS3DModelInstance*>(model);
                    cS3DTransform transform;
                    instance->GetTransform(transform);
                    transform.rotation[0][0] = cosine; transform.rotation[0][1] = 0; transform.rotation[0][2] = sine;
                    transform.rotation[1][0] = 0;      transform.rotation[1][1] = 1; transform.rotation[1][2] = 0;
                    transform.rotation[2][0] = -sine;  transform.rotation[2][1] = 0; transform.rotation[2][2] = cosine;
                    transform.flags |= nS3D::kTransformRotation;
                    instance->SetTransform(transform);
                }
                placeable->SetZoomLevelsCreatedFor(zoomBit);
                placeable->SetRotationsCreatedFor(rotationBit);
                return;
            }
        }
    }
    const std::uint32_t type = occupant->GetType();
    RemoveModels(occupant, type);
    AddModels(occupant, zoom, rotation, type, true);
}

// ---- lighting and the building completion -----------------------------------------------------------------------
// Port: a network piece draws its add-on parts by the water under them (cSC4NetworkOccupantModel). The rectangle is of vertices; a
// part reads the vertex at or before its first corner.
void cSC4ModelMaker::WaterChanged(const cIGZMessage2Standard& message) {
    if (!occupantManager_) return;
    auto& msg = const_cast<cIGZMessage2Standard&>(message);
    const auto x = static_cast<std::uint32_t>(msg.GetData1()), z = static_cast<std::uint32_t>(msg.GetData2());
    const int low[2] = {static_cast<int>(x >> 16) - 1, static_cast<int>(z >> 16) - 1}, high[2] = {static_cast<int>(x & 0xffff) + 1, static_cast<int>(z & 0xffff) + 1};
    const bool everywhere = message.GetType() == kWaterMessages[0];
    // Only a network piece is told below. With a walk under way (the pipe view's: 74,000 of 610,000 occupants) no other is listed. Else all are, as ever:
    // the list asks each for its box, and a plant's first box takes its exemplar.
    const std::uint32_t type = FilterWalkWaiting() ? kModelOccupantTypeNetwork : 0u;
    OccupantList list;
    occupantManager_->GetOccupantsByStandardCityCells(list, everywhere ? nullptr : low, everywhere ? nullptr : high, type, 0xffffffff);
    for (cISC4Occupant* occupant : list) {
        const cSC4NetworkOccupant* piece = occupant->AsNetworkOccupant();
        PlaceableModels models(piece && !piece->AddOnParts().empty() ? occupant->GetPlaceableObject() : nullptr);
        if (!models.Fill()) continue;
        for (std::uint32_t i = 0; i < models.count(); ++i) s3d::LookChanged(models.data()[i]);
    }
    occupantManager_->ReleaseOccupantList(list);
}

// Port: the cell's lot was locked or unlocked, which its ground texture reads only when it is set up or first drawn.
void cSC4ModelMaker::LotCellLocked(int x, int z) {
    if (!occupantManager_ || !s3d::lookListener) return;
    const int cell[2] = {x, z};
    OccupantList list;
    occupantManager_->GetOccupantsByStandardCityCells(list, cell, cell, nullptr, 0xffffffff);
    for (cISC4Occupant* occupant : list) {
        PlaceableModels models(occupant->GetPlaceableObject());
        if (!models.Fill()) continue;
        for (std::uint32_t i = 0; i < models.count(); ++i) {
            ILotCellTextureModel* ground = nullptr;
            if (!models.data()[i]->QueryInterface(kGZIID_cISC4CellTextureModel, reinterpret_cast<void**>(&ground)) || !ground) continue;
            cS3DBoundingBox box;
            models.data()[i]->GetWorldBounds(box);
            if (static_cast<int>(box.min[0] * 0.0625f) == x && static_cast<int>(box.min[2] * 0.0625f) == z) {
                ground->SetupVertices(true, true, nullptr, nullptr);
                cS3DBoundingBox now;
                models.data()[i]->GetWorldBounds(now);   // at another height it may stand in other cells of the renderer's grid
                if ((now.min[1] != box.min[1] || now.max[1] != box.max[1]) && g_host && g_host->RendererHasModelInstance(models.data()[i]))
                    g_host->RendererUpdateModelInstance(models.data()[i]);
            }
            ground->Release();
        }
    }
    occupantManager_->ReleaseOccupantList(list);
}

void cSC4ModelMaker::DoLightingChanged() {
    if (!g_host) return;
    float colour[4] = {};
    g_host->LightingColour(colour);
    const float dr = colour[0] - lighting_[0];
    const float dg = colour[1] - lighting_[1];
    const float db = colour[2] - lighting_[2];
    const auto magnitude = [](float value) -> float { return value < 0.0f ? -value : value; };
    if (magnitude(dr) < 0.0001f && magnitude(dg) < 0.0001f && magnitude(db) < 0.0001f) return;
    lighting_[0] = colour[0];
    lighting_[1] = colour[1];
    lighting_[2] = colour[2];
    for (int slot = 0; slot < 5; ++slot) RebuildDynamicTexture(slot);
    // The original then lists the buildings (a one-type filter, 0x278128a0) and only takes and drops a reference on each
    // one's placeable object (i386 0x00248b50): nothing is rebuilt, so the port stops here.
}

void cSC4ModelMaker::DoBuildingCompletionChanged(cISC4BuildingOccupant* building) {
    if (!building || !g_host) return;
    cISC4Occupant* occupant = building->AsOccupant();
    cISC43DPlaceableObject* placeable = occupant ? occupant->GetPlaceableObject() : nullptr;
    if (!placeable) return;
    placeable->AddRef();
    const float completion = building->GetCompletionPercent();
    placeable->SetOverlaysVisible(completion >= 1.0f);
    PlaceableModels models(placeable);
    if (!models.Fill()) {
        placeable->Release();
        return;
    }
    float position[3] = {};
    occupant->GetPosition(position);
    const float missing = 1.0f - completion;
    for (std::uint32_t i = 0; i < models.count(); ++i) {
        s3d::cIS3DModelInstance* instance = models.data()[i];
        cS3DBoundingBox bounds;
        instance->GetWorldBounds(bounds);
        cS3DTransform transform;
        instance->GetTransform(transform);
        // 0x10030faba: the model rests on the occupant's base; while it is being built it sinks by the unbuilt part of its height
        float top = position[1];
        if (completion < 1.0f) top += (bounds.max[1] - bounds.min[1]) * missing * -1.05f;
        transform.translation[0] = position[0];
        transform.translation[1] = top;
        transform.translation[2] = position[2];
        ++transform.changeCounter;
        transform.flags |= nS3D::kTransformTranslation;
        instance->SetTransform(transform);
        // bit 0 of the instance properties marks an unfinished building; a change of it is a draw-property change (5)
        const std::uint32_t properties = static_cast<std::uint32_t>(instance->GetProperties());
        const bool unfinished = completion < 1.0f;
        if (unfinished != ((properties & 1u) != 0)) {
            instance->SetProperties(static_cast<int>(unfinished ? (properties | 1u) : (properties & ~1u)));
            if (g_host->RendererHasModelInstance(instance)) g_host->RendererChangeModelInstance(instance, 5);
        }
        if (g_host->RendererHasModelInstance(instance)) g_host->RendererUpdateModelInstance(instance);   // the new position
    }
    placeable->Release();
}

// ---- the post-city initialization (0x10030f36c) -----------------------------------------------------------------
void cSC4ModelMaker::DoPostCityInit() {
    if (!g_host) return;
    std::string value;
    if (g_host->ReadConfigOption("backgroundLoad", value)) {
        if (value == "off") {
            backgroundLoading_ = false;
        } else if (value == "on") {
            backgroundLoading_ = true;
        }
    }
    if (g_host->ReadConfigOption("backgroundLoadIgnoreMissingModels", value)) {
        if (value == "off") {
            ignoreMissingModels_ = false;
        } else if (value == "on") {
            ignoreMissingModels_ = true;
        }
    }
    if (backgroundLoading_) {
        backgroundLoader_ = g_host->CreateBackgroundLoader();
        if (backgroundLoader_) {
            backgroundLoader_->AddRef();
            backgroundLoader_->Init(this);
        }
    }
    if (!animationCoordinator_) {
        animationCoordinator_ = g_host->CreateAnimationCoordinator();
        if (animationCoordinator_) {
            animationCoordinator_->AddRef();
            animationCoordinator_->Init();
        }
    }
    if (!occupantManager_) {
        occupantManager_ = g_host->OccupantManager();
        if (occupantManager_) occupantManager_->AddRef();
    }
    if (!lotManager_) {
        lotManager_ = g_host->LotManager();
        if (lotManager_) lotManager_->AddRef();
    }
    if (!lotDeveloper_) {
        lotDeveloper_ = g_host->LotDeveloper();
        if (lotDeveloper_) lotDeveloper_->AddRef();
    }
    if (!terrain_) {
        terrain_ = reinterpret_cast<cIGZUnknown*>(g_host->Terrain());
        if (terrain_) terrain_->AddRef();
        if (g_host) {
            citySizeX_ = g_host->TerrainSizeX();
            citySizeZ_ = g_host->TerrainSizeZ();
            cityRect_ = SC4RectT<int>{0, 0, citySizeX_ - 1, citySizeZ_ - 1};
        }
    }
    if (!animationTimer_) {
        if (cIGZMessageServer2* tick = g_host->AnimationTickManager()) {
            animationTimer_ = reinterpret_cast<cIGZUnknown*>(tick);
            animationTimer_->AddRef();
        }
    }
    currentZoom_ = zoom_ = g_host->ViewZoom();
    currentRotation_ = rotation_ = g_host->ViewRotation();
    UpdateModelLoadRect();
    ReleaseViewFilter();
    g_host->RefreshViewFilter();
    // view vslot 0x90 is the view filter information: the occupants below are shown through its filter, so the
    // model maker takes it again here (with a null filter nothing would ever become visible).
    viewFilter_ = g_host->CurrentViewFilter();
    OccupantList list;
    if (occupantManager_) {
        occupantManager_->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, modelFilter_, 0xffffffff);
        if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "ModelMaker: post city init, %zu model occupants, load rect %d,%d..%d,%d zoom %d rot %d\n", list.size(), loadRect_.x0, loadRect_.z0, loadRect_.x1, loadRect_.z1, zoom_, rotation_);
        for (cISC4Occupant* occupant : list) {
            const bool visible = (occupant->GetFlags() & kOccupantFlagVisible) != 0;
            const std::uint32_t type = occupant->GetType();
            DoOccupantCreated(occupant, false, type);
            DoOccupantShown(occupant, visible, type);
        }
        occupantManager_->ReleaseOccupantList(list);
    }
    if (cIGZMessageServer2* server = g_host->MessageServer()) {
        static const std::uint32_t kLongList[] = {
            0x99ef1140, 0x99ef1141, 0x99ef1145, 0x99ef1146, 0xe99b3d4d, 0xe6e85114, 0x4ab04cbe, 0x4ab04cbf,
            0xa6b79601, 0xa6b79602, 0xa6b79611, 0xa6b79620, 0x99ef1142, 0x99ef1143, 0x99ef1144, 0x6cdb65b,
            0x2977ae2f, 0x9d8e0b6, 0xe9c86ddb, 0x49d968c4, 0xc9da96ea, 0xba44eb51, 0xcad61e00, 0xead61e16,
            0xc9f775bb,
        };
        for (std::uint32_t type : kLongList) server->AddNotification(this, type);
        if (s3d::lookListener)
            for (std::uint32_t type : kWaterMessages) server->AddNotification(this, type);
    }
    // Windows 0x00494da0: the model maker is a tickable object of the animation tick manager at priority 0xc0 (every
    // tick); its tick message 0x86ad10ee runs the background loader's main-thread side.
    if (cIGZMessageServer2* tick = g_host->AnimationTickManager()) tick->AddNotification(this, 0xc0);
    cityInitialized_ = true;
}

void cSC4ModelMaker::UnloadUnnecessaryModels() {
    if (!unloadPending_) return;
    cRZVersion version;
    std::uint32_t total = 0;
    std::uint32_t available = 0;
    if (version.GetSystemMemory(total, available)) {
        if (available > 0x20) unloadPending_ = false;   // GOG 0x00492530: over 32 MB available, the models stay
    }
    if (!unloadPending_) return;
    unloadPending_ = false;
    if (!occupantManager_) return;
    // The original walks the four rectangles around the load rectangle (left, right, top, bottom) and unloads every
    // occupant there; the rectangle table is rebuilt below in that order.
    const int x0 = loadRect_.x0;
    const int z0 = loadRect_.z0;
    const int x1 = loadRect_.x1;
    const int z1 = loadRect_.z1;
    const SC4RectT<int> outside[4] = {
        SC4RectT<int>{0, z0, x0 - 1, z1},
        SC4RectT<int>{x1 + 1, z0, citySizeX_ - 1, z1},
        SC4RectT<int>{0, 0, citySizeX_ - 1, z0 - 1},
        SC4RectT<int>{0, z1 + 1, citySizeX_ - 1, citySizeZ_ - 1},
    };
    for (const SC4RectT<int>& rect : outside) {
        if (rect.x0 > rect.x1 || rect.z0 > rect.z1) continue;
        std::int32_t a[2] = {rect.x0, rect.z0};
        std::int32_t b[2] = {rect.x1, rect.z1};
        OccupantList list;
        occupantManager_->GetOccupantsByStandardCityCells(list, a, b, modelFilter_, 0xffffffff);
        for (cISC4Occupant* occupant : list) {
            cISC43DPlaceableObject* placeable = occupant->GetPlaceableObject();
            if (!placeable) continue;
            placeable->AddRef();
            if (placeable->GetModelCount() != 0) {
                const std::uint32_t zooms = placeable->GetZoomLevelsCreatedFor();
                const std::uint32_t rotations = placeable->GetRotationsCreatedFor();
                if (zooms != zoomMask_ || rotations != rotationMask_) placeable->RemoveAll();
            }
            placeable->Release();
        }
        occupantManager_->ReleaseOccupantList(list);
    }
    // Windows 0x00492706: the resource manager drops what nothing uses any more; a load under way goes on
    if (resourceManager_) resourceManager_->ForceGarbageCollection();
}

s3d::cIS3DModelInstance* cSC4ModelMaker::CreatePlaceHolderModelInstance(cISC4Occupant* occupant, int zoom,
                                                                         int rotation, int facing, bool lit) {
    // Windows 0x0048f920. The footprint's longer side picks the placeholder base instance id: up to 1 uses 0x2a0e0000,
    // 2..4 the table, 5 or more 0x2a0a0000. The instance is then base + zoom * 0x100 + index * 0x10 (0x00496590),
    // index = (rotation * 3 + facing) % 4, the facing left out for a model that turns with its object.
    static const std::uint32_t kBaseInstIDs[5] = {0x2a0e0000, 0x2a0d0000, 0x2a0c0000, 0x2a0b0000, 0x2a0a0000};
    if (!occupant || !resourceManager_) return nullptr;
    SC4CellRect cells{};
    occupant->GetBoundingCityCells(cells);
    const int sizeX = cells.x1 - cells.x0;
    const int sizeZ = cells.z1 - cells.z0;
    const int longer = sizeX < sizeZ ? sizeZ : sizeX;
    std::uint32_t base = 0x2a0e0000;
    if (longer > 1) base = 0x2a0a0000;
    if (longer > 1 && longer < 5) base = kBaseInstIDs[longer];
    const int index = (rotation * 3 + (lit ? 0 : facing)) % 4;
    std::uint32_t instanceId = base;
    if (g_utility) instanceId = g_utility->GetModelProperty1Instance(base, zoom, index);
    const cGZPersistResourceKey key{0x5ad0e817, 0xbadb57f1, instanceId};   // the standard model group
    void* raw = nullptr;
    if (!resourceManager_->GetResource(key, 0x9ad0e7e3, &raw, 0, nullptr) || !raw) return nullptr;
    auto* resource = static_cast<s3d::cIS3DResModel*>(static_cast<cIGZUnknown*>(raw));
    s3d::cIS3DModelInstance* instance = nullptr;
    resource->CreateModelInstance(0, &instance);
    static_cast<cIGZUnknown*>(raw)->Release();
    return instance;
}

s3d::cIS3DModelInstance* cSC4ModelMaker::AddModel(cISC4Occupant* occupant, const cGZPersistResourceKey& key,
                                                  int rotation, int state, bool lit, const float* position,
                                                  const float* offset) {
    // i386 0x00248ce4. Model class 0xea123be1 / 0xaa123bf9 (0xaa123bf9 also turns with the occupant like a lit model)
    // asks for an ANIMATED model first (GetAnimatedModelFromResourceKey): the instance plays at the view's zoom and
    // rotation, auto frame rate 0.01 (frames per millisecond of the prop's tick = 10 per second), play mode from property
    // 0x6a9edd07 when the exemplar has it. Without an animation the key falls back to the standard model group
    // {0x5ad0e817, 0xbadb57f1} and the S3D path below, like any other model.
    if (!occupant) return nullptr;
    (void)rotation;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    const int modelClass = g_utility ? g_utility->GetOccupantModelClass(occupant) : 0;
    bool objectRotation = lit;
    cGZPersistResourceKey modelKey = key;
    s3d::cIS3DModelInstance* instance = nullptr;
    if (modelClass == static_cast<int>(0xea123be1u) || modelClass == static_cast<int>(0xaa123bf9u)) {
        if (modelClass == static_cast<int>(0xaa123bf9u)) objectRotation = true;
        if (s3d::cIS3DModelInstanceAnimated* animated = g_host ? g_host->CreateAnimatedModel(modelKey) : nullptr) {
            instance = animated->AsModelInstance();
            if (instance) instance->AddRef();
            animated->SetZoomAndRotation(currentZoom_, currentRotation_);
            animated->SetAutoFrameRate(0.01f);
            std::uint8_t playMode = 0;
            if (holder && holder->HasProperty(0x6a9edd07) && cSCPropertyHelp::GetPropertyValue(holder, 0x6a9edd07, playMode))
                animated->SetPlayMode(playMode);
            animated->Release();
        }
        if (!instance) {
            modelKey.type = 0x5ad0e817;
            modelKey.group = 0xbadb57f1;
        }
    }
    void* raw = nullptr;
    if (!instance) {
        if (resourceManager_ && resourceManager_->GetResource(modelKey, 0x9ad0e7e3, &raw, 0, nullptr) && raw) {
            // the resource answered
        } else if (resourceManager_ && (modelKey.type != 0x5ad0e817 || modelKey.group != 0xbadb57f1)) {
            // then the same instance as an S3D model of the standard model group {0x5ad0e817, 0xbadb57f1}
            modelKey.type = 0x5ad0e817;
            modelKey.group = 0xbadb57f1;
            if (!resourceManager_->GetResource(modelKey, 0x9ad0e7e3, &raw, 0, nullptr)) raw = nullptr;
        }
    }
    if (raw) {
        auto* resource = static_cast<s3d::cIS3DResModel*>(static_cast<cIGZUnknown*>(raw));
        cS3DBoundingBox bounds;
        resource->ComputeBounds(bounds);
        const float extentX = bounds.max[0] - bounds.min[0];
        const float extentY = bounds.max[1] - bounds.min[1];
        const float extentZ = bounds.max[2] - bounds.min[2];
        float largest = extentX > extentZ ? extentX : extentZ;
        if (largest < extentY) largest = extentY;
        if (g_host && largest * g_host->ViewportUnitsPerWorldUnit() < g_host->ModelSizeThreshold()) {
            static const bool modelDebug = std::getenv("SC4_MODELDEBUG") != nullptr;   // dev: the models too small to make
            static int culled[8] = {};   // per view zoom: the first 8, then every power of two
            const int viewZoom = g_host->ViewZoom();
            int& n = culled[viewZoom & 7];
            if (modelDebug && (++n <= 8 || (n & (n - 1)) == 0))
                std::fprintf(stderr, "ModelMaker: size cull #%d extent %.2f x %.4f < %.2f (view zoom %d)\n", n, largest,
                             g_host->ViewportUnitsPerWorldUnit(), g_host->ModelSizeThreshold(), viewZoom);
            static_cast<cIGZUnknown*>(raw)->Release();
            return nullptr;
        }
        resource->CreateModelInstance(0, &instance);
        static_cast<cIGZUnknown*>(raw)->Release();
    }
    if (!instance && (!ignoreMissingModels_ || (holder && holder->HasProperty(0x6a871b82)))) {
        instance = CreatePlaceHolderModelInstance(occupant, currentZoom_, currentRotation_, state, objectRotation);
    }
    if (!instance) return nullptr;
    cS3DTransform transform;
    FindModelTransform(holder, objectRotation, state, position, offset, transform);
    instance->SetTransform(transform);
    if (occupant->IsFlagSet(0x10)) {
        instance->SetProperties(static_cast<int>(static_cast<std::uint32_t>(instance->GetProperties()) & 1u));
    }
    // Port (built-in mod "moderncamera"): a status icon that faces the camera; the renderer tilts it with the view (OrientIcon).
    if (!objectRotation && occupant->IsOccupantGroup(0x5001) && moderncamera::Upright(transform.rotation))
        instance->SetProperties(instance->GetProperties() | moderncamera::kStatusIconModel);
    instance->SetOwner(occupant);
    if (cISC43DPlaceableObject* placeable = occupant->GetOrCreatePlaceableObject()) {
        placeable->AddRef();
        placeable->AddModel(reinterpret_cast<sc4::cIS3DModelInstance*>(instance));
        placeable->Release();
        instance->Release();
        return instance;   // borrowed, like the original
    }
    instance->Release();
    return nullptr;
}

void cSC4ModelMaker::FindModelTransform(cISCPropertyHolder* holder, bool objectRotation, int rotation,
                                        const float* position, const float* offset, cS3DTransform& transform) {
    // 0x100314822. `rotation` is the occupant's orientation (0..3). Object-rotated models turn with the occupant and
    // take their offset as it is; the others face the camera (minus the view's rotation angle) and the offset turns
    // with the occupant's orientation (y unrotated).
    static const float kOrigin[3] = {0, 0, 0};
    bool followTerrain = false;
    if (holder) cSCPropertyHelp::GetPropertyValue(holder, 0x69f14d33, followTerrain);
    float translation[3] = {position[0], position[1], position[2]};
    float angle = 0;
    if (objectRotation) {
        angle = SC4ViewUtilities::GetObjectYRotationAngle(rotation);
        if (offset) {
            translation[0] = position[0] + offset[0];
            translation[1] = position[1] + offset[1];
            translation[2] = position[2] + offset[2];
        }
    } else {
        angle = -rotationAngle_;
        if (offset) {
            float rotated[3] = {0, 0, 0};
            SC4GeometryUtilities::RotatePoint(kOrigin, offset, -SC4ViewUtilities::GetObjectYRotationAngle(rotation), 1, rotated);
            translation[0] = position[0] + rotated[0];
            translation[1] = position[1] + offset[1];
            translation[2] = position[2] + rotated[2];
        }
    }
    const float sine = std::sin(angle);
    const float cosine = std::cos(angle);
    transform.rotation[0][0] = cosine;
    transform.rotation[0][1] = -(cosine * 0.0f);
    transform.rotation[0][2] = sine;
    transform.rotation[1][0] = sine * 0.0f + 0.0f;
    transform.rotation[1][1] = 1.0f - sine * 0.0f * 0.0f;
    transform.rotation[1][2] = -(cosine * 0.0f);
    transform.rotation[2][0] = 0.0f - sine;
    transform.rotation[2][1] = sine * 0.0f + 0.0f;
    transform.rotation[2][2] = cosine;
    ++transform.changeCounter;
    transform.flags |= nS3D::kTransformRotation;
    if (followTerrain && g_host) {
        // i386 0x00245b2e..0x00245d2a: lay the model on the ground slope: the network piece's normal (normalized) where a
        // surface network piece is, else the terrain's face normal, skipped where the terrain point is hidden.
        // A normal steeper than 30 degrees is pulled back towards a 0.5 horizontal component first.
        float n[3] = {0, 0, 0};
        const bool network = g_host->NetworkNormalAt(position, n);
        const bool hidden = !network && g_host->TerrainPointHidden(position[0], position[2]);
        static const bool modelDebug = std::getenv("SC4_MODELDEBUG") != nullptr;   // dev: the ground the follow-terrain models took
        static int counts[3] = {}, tilted = 0;
        if (!network && !hidden) g_host->TerrainNormalAt(position[0], position[2], n);
        if (modelDebug) {
            ++counts[network ? 0 : hidden ? 1 : 2];
            if (!hidden && n[1] < 0.9999f) ++tilted;
            const int total = counts[0] + counts[1] + counts[2];
            if ((total & (total - 1)) == 0)
                std::fprintf(stderr, "ModelMaker: follows terrain %d: network %d hidden %d terrain %d tilted %d\n", total, counts[0], counts[1], counts[2], tilted);
        }
        if (!hidden) {
            if (network) {
                const float inverse = 1.0f / std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                n[0] *= inverse; n[1] *= inverse; n[2] *= inverse;
            }
            if (n[1] != 1.0f) {
                if (n[1] < 0.866f && 0.5f < n[0]) {
                    const float f = 1.0f / std::sqrt(n[2] * n[2] + n[1] * n[1] + 0.25f);
                    n[0] = f * 0.5f; n[1] *= f; n[2] *= f;
                }
                if (n[1] < 0.866f && 0.5f < n[2]) {
                    const float f = 1.0f / std::sqrt(n[1] * n[1] + n[0] * n[0] + 0.25f);
                    n[0] *= f; n[1] *= f; n[2] = f * 0.5f;
                }
                float forward[3] = {0, 0, 1};
                SC4GeometryUtilities::RotatePoint(kOrigin, forward, -angle, 1, forward);
                float c[3] = {n[1] * forward[2] - n[2] * forward[1], n[2] * forward[0] - forward[2] * n[0],
                              forward[1] * n[0] - forward[0] * n[1]};
                const float inverse = 1.0f / std::sqrt(c[2] * c[2] + c[1] * c[1] + c[0] * c[0]);
                c[0] *= inverse; c[1] *= inverse; c[2] *= inverse;
                transform.rotation[0][0] = c[0];
                transform.rotation[0][1] = n[0];
                transform.rotation[0][2] = n[2] * c[1] - n[1] * c[2];
                transform.rotation[1][0] = c[1];
                transform.rotation[1][1] = n[1];
                transform.rotation[1][2] = n[0] * c[2] - n[2] * c[0];
                transform.rotation[2][0] = c[2];
                transform.rotation[2][1] = n[2];
                transform.rotation[2][2] = n[1] * c[0] - n[0] * c[1];
                transform.flags |= nS3D::kTransformRotation;
                ++transform.changeCounter;
            }
        }
    }
    transform.translation[0] = translation[0];
    transform.translation[1] = translation[1];
    transform.translation[2] = translation[2];
    transform.flags |= nS3D::kTransformTranslation;
    ++transform.changeCounter;
}

}  // namespace sc4
