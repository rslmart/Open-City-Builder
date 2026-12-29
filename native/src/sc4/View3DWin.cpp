// cSC4View3DWin — see View3DWin.h for the layout, the vtable groups, the seams and the quirks.
#include "platform/CityDialog.h"
#include "platform/CityLock.h"
#include "platform/CrashLog.h"
#include "platform/MainSide.h"
#include "sc4/ViewInputControlCitySituations.h"
#include "sc4/View3DWin.h"
#include "sc4/Submenus.h"
#include "sc4/WinMapView.h"
#include "sc4/MySimWinProc.h"
#include "sc4/NamSettings.h"
#include "rz/cRZFile.h"
#include "rz/cRZDirectory.h"
#include "sc4/CoverageRadiusEffectHelper.h"
#include "sc4/OccupantFilters2.h"
#include "platform/Unwired.h"
#include "platform/Painting.h"
#include "platform/PerfLog.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <tuple>
#include <utility>

#include "gz/CommandParameterSet.h"
#include "gz/LowBar.h"
#include "gz/cIGZVariant.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZVariant.h"
#include "sc4/AutoHelpers.h"
#include "sc4/DBSegment.h"
#include "gz/WinBtn.h"
#include "gz/WinGen.h"
#include "gz/WinMgrBase.h"
#include "app/NativeSearch.h"
#include "app/UiPlaces.h"
#include "gz/WinUtils.h"
#include "gz/Font.h"
#include "sc4/WinAuraAlert.h"
#include "sc4/SC4UI.h"
#include "sc4/SLBuffer.h"
#include "sc4/CatalogItem.h"
#include "sc4/WinCatalogView.h"
#include "sc4/WinTertiaryMenuFrame.h"
#include "rz/cRZCmdLine.h"
#include "rz/cRZIniFile.h"
#include "rz/RZStringUtils.h"
#include "sc4/ModernCamera.h"
#include "sc4/SCPropertyHelp.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/SCResParser.h"
#include "s3d/ModelInstance.h"

namespace sc4 {

namespace {

IView3DWinHost* g_host = nullptr;

// cRZMessage2ChangeInputControl (vtable 0x100b18710, 0x58 bytes): a cRZMessage2Standard with one extra
// referenced tool at +0x50. Only the part cSC4View3DWin::SendViewInputControlChangeMessage uses is here.
class cRZMessage2ChangeInputControl : public cRZMessage2Standard {
public:
    cRZMessage2ChangeInputControl() = default;                       // @ 0x10004136a + the vtable store
    ~cRZMessage2ChangeInputControl() override { SetNext(nullptr); }   // @ 0x100041906 releases the tool
    void SetNext(cSC4ViewInputControl* next) {
        if (next == next_) return;
        if (next) next->AddRef();
        cSC4ViewInputControl* old = next_;
        next_ = next;
        if (old) old->Release();
    }

private:
    cSC4ViewInputControl* next_ = nullptr;      // +0x50
};

}  // namespace

const std::uint32_t kView3DMessageTypes[kView3DMessageTypeCount] = {
    // Same table, with external linkage (the header declares it).
    0xa6b79602, 0xa6b79612, 0xa6b79621, 0x06cdb65b, 0xaa7fb7e0, 0x4a7fb7e2, 0x4a7fb7e9, 0xabbbca64, 0x26d31ec0,
    0x26d31ec1, 0x26d31ec4, 0x26d31ec5, 0x0ab99380, 0x26c63341, 0x26c63343, 0x26c63344, 0x0772fad4, 0x08dac3e8,
    0x08dac3e7, 0x66956816, 0x66956814, 0x44778231, 0x44778233, 0x26d31ec2, 0xaa5cf1e3, 0xca1b1e64, 0xaa1b2002,
    0x4a44667f, 0xac083d7d, 0x6a935c34, 0x6a935ca4, 0x6a935ca8, 0x6a935cab, 0x6a935cad, 0x6a935cb0, 0x6a935cb2,
    0x6a935cb5, 0x6a935cb7, 0x6a935cba, 0x6a935cbd, 0x6a935cbf, 0x6a935cc2, 0x6a935cc4, 0x6a935cc7, 0x2bcbd5f1,
    0x6a935cc9, 0x6a935ccc, 0x6a935cd5, 0x6a935cd1, 0x6a935cd8, 0x2a9484da, 0x2a948275, 0x6a935cdd, 0x2a9484f2,
    0x2a948272, 0x6a935ce0, 0x2a9484ff, 0x2a94826e, 0x6a935ce2, 0x2a94850b, 0x2a94826b, 0x6a935ce5, 0x6a935ce8,
    0x6a935cf1, 0x6a935cf3, 0x6a935cf4, 0x6a935cf7, 0x6a935d0b, 0x6a935d0e, 0x6a935d11, 0x6a935d17, 0x6a935d1a,
    0x6a935d1d, 0x6a935d25, 0x6a935d2b, 0x6a935d28, 0x6a935d2e, 0x6a935d36, 0x6a935d39, 0xca935dbd, 0x6a935dc0,
    0x6a935dc2, 0x6a935dc5, 0x6b730f78, 0x6a935dc9, 0x6a935dda, 0x2b79e72b, 0x6a935ddd, 0x6a935ddf, 0x2bfe11c9,
    0x6a935de3, 0x6a935de6, 0x6a935deb, 0x6a935dee, 0x6a935df1, 0x6a935df4, 0x2bfe0bea, 0x6a935df7, 0x6a935dfa,
    0x6a935dfd, 0x6a935e0a, 0x6a935e0d, 0x6a935e14, 0x6a935e11, 0x6a935e17, 0x2bfe1095, 0xec3e82f8, 0x6a935e1e,
    0x6a935e21, 0x6a935e27, 0x6a935e2a, 0x6a935e2d, 0x6a935e34, 0x6a935e45, 0x6a935e4b, 0x6a935e36, 0x6a935e37,
    0x6a935e39, 0x6a935e3c, 0x6a935e3f, 0x2a94a04b, 0x2a94a5b6, 0x6aa9fe51, 0x0b980581, 0x0b980587, 0x6b98058a,
    0x6a9391a0, 0x6a9753ea, 0x6a9753ed, 0x6a9757c2, 0xcab22c64, 0xabcdee11};

// _commandTable (i386 0x00abc800): the 0x68 commands Init registers with the command server (vslot 0x1c, RegisterCommands)
// and Shutdown unregisters (vslot 0x28): their ids and names, no help text.
const cGZCommandInfoEntry kView3DCommandTable[kView3DCommandCount] = {
    {0x6a935c34, "ToggleGodPanel", nullptr}, {0x6a935ca4, "ToggleMayorPanel", nullptr},
    {0x6a935ca8, "ToggleMySimPanel", nullptr}, {0x6a935cab, "ToggleOptionsPanel", nullptr},
    {0x6a935cad, "SimSpeedPause", nullptr}, {0x6a935cb0, "SimSpeedSlow", nullptr}, {0x6a935cb2, "SimSpeedMedium", nullptr},
    {0x6a935cb5, "SimSpeedFast", nullptr}, {0x6a935cb7, "ZoomIn", nullptr}, {0x6a935cba, "ZoomOut", nullptr},
    {0x6a935cbd, "Zoom0", nullptr}, {0x6a935cbf, "Zoom1", nullptr}, {0x6a935cc2, "Zoom2", nullptr},
    {0x6a935cc4, "Zoom3", nullptr}, {0x6a935cc7, "Zoom4", nullptr}, {0x2bcbd5f1, "Zoom5", nullptr},
    {0x6a935cc9, "RotateCW", nullptr}, {0x6a935ccc, "RotateCCW", nullptr}, {0x6a935cd5, "RotateLotCW", nullptr},
    {0x6a935cd1, "RotateLotCCW", nullptr}, {0x6a935cd8, "ScrollLeft", nullptr}, {0x2a9484da, "ScrollLeftOnce", nullptr},
    {0x2a948275, "ScrollLeftStop", nullptr}, {0x6a935cdd, "ScrollUp", nullptr}, {0x2a9484f2, "ScrollUpOnce", nullptr},
    {0x2a948272, "ScrollUpStop", nullptr}, {0x6a935ce0, "ScrollRight", nullptr}, {0x2a9484ff, "ScrollRightOnce", nullptr},
    {0x2a94826e, "ScrollRightStop", nullptr}, {0x6a935ce2, "ScrollDown", nullptr}, {0x2a94850b, "ScrollDownOnce", nullptr},
    {0x2a94826b, "ScrollDownStop", nullptr}, {0x6a935ce5, "CenterOnCursor", nullptr},
    {0x6a935ce8, "ToggleGridVisibility", nullptr}, {0x6a935cf1, "Cancel", nullptr}, {0x6a935cf3, "QueryTool", nullptr},
    {0x6a935cf4, "TrafficQueryTool", nullptr}, {0x6a935cf7, "ZoneLowResidentialTool", nullptr},
    {0x6a935d0b, "ZoneMediumResidentialTool", nullptr}, {0x6a935d0e, "ZoneHighResidentialTool", nullptr},
    {0x6a935d11, "ZoneLowCommercialTool", nullptr}, {0x6a935d17, "ZoneMediumCommercialTool", nullptr},
    {0x6a935d1a, "ZoneHighCommercialTool", nullptr}, {0x6a935d1d, "ZoneAgriculturalTool", nullptr},
    {0x6a935d25, "ZoneMediumIndustrialTool", nullptr}, {0x6a935d2b, "ZoneHighIndustrialTool", nullptr},
    {0x6a935d28, "ZoneLandfillTool", nullptr}, {0x6a935d2e, "DeZoneTool", nullptr}, {0x6a935d36, "DemolishTool", nullptr},
    {0x6a935d39, "DispatchFireTool", nullptr}, {0xca935dbd, "DispatchPoliceTool", nullptr}, {0x6a935dc0, "RoadTool", nullptr},
    {0x6a935dc2, "StreetTool", nullptr}, {0x6a935dc5, "HighwayTool", nullptr}, {0x6b730f78, "AvenueTool", nullptr},
    {0x6a935dc9, "PlaceBusStopTool", nullptr}, {0x6a935dda, "RailTool", nullptr}, {0x2b79e72b, "LightRailTool", nullptr},
    {0x6a935ddd, "PlacePassengerDepotTool", nullptr}, {0x6a935ddf, "PlaceFreightDepotTool", nullptr},
    {0x2bfe11c9, "PlaceLightRailStationTool", nullptr}, {0x6a935de3, "SubwayTool", nullptr},
    {0x6a935de6, "PlaceSubwayStationTool", nullptr}, {0x6a935deb, "PowerLinesTool", nullptr},
    {0x6a935dee, "PipesTool", nullptr}, {0x6a935df1, "PlaceSmallPoliceStationTool", nullptr},
    {0x6a935df4, "PlaceLargePoliceStationTool", nullptr}, {0x2bfe0bea, "PlacePoliceKioskTool", nullptr},
    {0x6a935df7, "PlaceJailTool", nullptr}, {0x6a935dfa, "PlaceSmallFireStationTool", nullptr},
    {0x6a935dfd, "PlaceLargeFireStationTool", nullptr}, {0x6a935e0a, "PlaceClinicTool", nullptr},
    {0x6a935e0d, "PlaceHospitalTool", nullptr}, {0x6a935e14, "PlaceElementarySchoolTool", nullptr},
    {0x6a935e11, "PlaceHighSchoolTool", nullptr}, {0x6a935e17, "PlaceCollegeTool", nullptr},
    {0x2bfe1095, "PlaceFerryTerminalTool", nullptr}, {0xec3e82f8, "PlaceLotTool", nullptr},
    {0x6a935e1e, "EnableDayOnly", nullptr}, {0x6a935e21, "EnableNightOnly", nullptr},
    {0x6a935e27, "EnableDayAndNight", nullptr}, {0x6a935e2a, "OpenPlayOptionsDialog", nullptr},
    {0x6a935e2d, "OpenGraphicOptionsDialog", nullptr}, {0x6a935e34, "OpenAudioOptionsDialog", nullptr},
    {0x6a935e45, "OpenPhotoAlbumDialog", nullptr}, {0x6a935e4b, "OpenSnapshotDialog", nullptr},
    {0x6a935e36, "SaveCity", nullptr}, {0x6a935e37, "SaveCityQuick", nullptr}, {0x6a935e39, "QuitCity", nullptr},
    {0x6a935e3c, "QuitGame", nullptr}, {0x6a935e3f, "ToggleUIVisibility", nullptr},
    {0x2a9496c9, "OpenCheatCodeDialog", nullptr}, {0x2a94a04b, "ToggleTerrainContourDisplay", nullptr},
    {0x2a94a5b6, "OpenObliterateCityDialog", nullptr}, {0x6aa9fe51, "SetExpandedToolTips", nullptr},
    {0x0b980581, "SignTool", nullptr}, {0x0b980587, "LabelTool", nullptr}, {0x6b98058a, "ToggleSignsAndLabels", nullptr},
    {0xabcdee11, "DemolishSignsAndLabels", nullptr}, {0x6a9391a0, "FullScreenRefresh", nullptr},
    {0x6a9753ea, "PauseAnimation", nullptr}, {0x6a9753ed, "StepAnimation", nullptr}, {0x6a9757c2, "RegionBitmapLoad", nullptr},
    {0xcab22c64, "AnimationRecorder", nullptr},
};

IView3DWinHost* View3DWinHost() { return g_host; }
void SetView3DWinHost(IView3DWinHost* host) { g_host = host; }

// ==================================================================================================== lifecycle

constexpr std::uint32_t kPickCommand = 0x0cbc4f06u;          // ours: the "Pick" key, J unless the key table (a key pack's too) has J
constexpr std::uint32_t kPickKey = 0x4au, kPickTextId = 0x0cbc4f07u, kPickNoSound = 0x495a6d86u;   // ... its text at the cursor; the zone tool's "no"
constexpr std::uint32_t kSearchCommand = 0x0cbc4f08u;        // ours: the "Search" key, O unless the key table has O
constexpr std::uint32_t kSearchKey = 0x4f;
constexpr std::uint32_t kFiguresCommand = 0x0cbc4f09u, kFiguresKey = 0x4eu;   // ours: the "Figures" key, N unless the key table has N
// Port (built-in mod "simthread"): the mouse and the keys are handled without the city (native::WhyHeld said so), the tools hear of them from
// the simulation thread.
static bool BesideCity() { return platform::CityWorkerExists() && !platform::OwnsCityLock(); }
// ... and a change of the tool stack has its place among the clicks and keys: like them it stays where a save makes the calls for the city.
static void ChangeStack(std::function<void()> change) { platform::CityCall(std::move(change), !platform::CityCallsAtOnce()); }

cSC4View3DWin::cSC4View3DWin(cIGZWinMgr* mgr) : cGZWin(mgr) {
    host_ = g_host;
    ownedCoverageHelper_ = std::make_unique<cSC4CoverageRadiusEffectHelper>();   // the embedded helper's constructor
    coverageHelper_ = ownedCoverageHelper_.get();
    if (host_) {
        notifications_ = host_->NotificationHelper();
        if (notifications_) notifications_->AddMessageTypes(kView3DMessageTypes, kView3DMessageTypeCount);
    }
    // The remaining constructor stores are the member initialisers above: the original zeroes
    // +0x168..+0x6aa in this same order and leaves the rest of the GUI blocks at +0x270..+0x4d0
    // (bzero 0xb8 at +0x270, the seven panel vectors at +0x298, the five windows at +0x328, the
    // panel ids at +0x3e4..+0x430) for AddGUI, which is not recovered.
    // Windows 0x007f0a70 seeds the item each catalog menu shows selected the first time it opens (the Mac build leaves
    // them 0, so the menus opened with nothing selected): the three zone menus their low-density zone, the lot menus and
    // the five landscape menus one tool each.
    static constexpr std::pair<int, std::uint32_t> kDefaultSelection[] = {
        {0, 1}, {1, 4}, {2, 7}, {13, 0x8c329937u}, {14, 0x31u}, {15, 0x29u}, {16, 0x299237bfu},
        {19, 0x6a33e1bau}, {20, 0x2a33e1a3u}, {21, 0xea353064u}, {22, 0x2a312f97u}, {23, 0x0a5242dfu}};
    for (const auto& [state, item] : kDefaultSelection) catalogStates_[state].selected = item;
    if (host_) host_->OnView3DCreate(this);
}

cSC4View3DWin::~cSC4View3DWin() {
    // The original's destructor (0x10077f6f6) releases only the objects it owns outright: the mission
    // panel (+0x640), the validation window (+0x648), the coverage helper's destructor (+0x5f8) and the
    // cursor-text / cost-indicator windows the port does not model (+0x5c0..+0x5f0). The camera, the
    // renderer, the model maker, the key accelerator and the progress screen are released by Shutdown,
    // and the two tool vectors are freed without releasing their tools.
    if (missionPanel_) { missionPanel_->Release(); missionPanel_ = nullptr; }
    if (validationWindow_) { validationWindow_->Release(); validationWindow_ = nullptr; }
    if (coverageHelper_) { coverageHelper_->Shutdown(); coverageHelper_ = nullptr; }
    persistentTools_.clear();
    tools_.clear();
    deferredMessages_.clear();
}

bool cSC4View3DWin::QueryInterface(std::uint32_t iid, void** out) {
    void* result = nullptr;
    if (static_cast<std::int32_t>(iid) < 1) {                  // 0x10078145c: the id is compared as signed
        if (iid == kGZIID_cIGZWinMessageFilter) {
            result = static_cast<cIGZWinMessageFilter*>(this);
        } else if (iid != kGZIID_cISC4View3DWin) {
            return false;
        } else {
            result = static_cast<cISC4View3DWin*>(this);
        }
    } else if (iid == 1) {
        result = static_cast<cISC4View3DWin*>(this);
    } else if (iid == kGZIID_cIGZWin) {
        result = static_cast<cIGZWin*>(static_cast<cGZWin*>(this));
    } else if (iid == kGZIID_cIGZMessageTarget2) {
        result = static_cast<cIGZMessageTarget2*>(this);
    } else {
        return false;
    }
    *out = result;
    AddRef();
    return true;
}

// ==================================================================================================== Init

bool cSC4View3DWin::Init() {
    if (cGZWin::get_init_flag()) return initialized_;
    if (notifications_) notifications_->AddAllNotifications(static_cast<cIGZMessageTarget2*>(this));
    if (host_) host_->RegisterCommandTable();
    if (host_ && host_->CheatCodeManagerPresent()) {
        host_->AddCheatCodeTarget(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)));
        for (int i = 0; i < 10; ++i) host_->RegisterCheatCode(kView3DCheatCodes[i], kView3DCheatStrings[i]);
        // 0x10077f5a0: the lot / building plop and toll booth cheats only exist when the app allows them.
        if (host_->LotPlopCheatsEnabled())
            for (int i = 10; i < 13; ++i) host_->RegisterCheatCode(kView3DCheatCodes[i], kView3DCheatStrings[i]);
    }
    initialized_ = cGZWin::Init();
    SetCaption(cRZString("cSC4View3DWin"));                                  // vslot 0x250, 0x10077fe0a
    SetID(kView3DWindowId);                                                 // vslot 0x200
    cIGZWin* main = GetMainWindow();
    SetArea(0, 0, main ? main->GetW() : 0, main ? main->GetH() : 0);        // vslot 0x1b0
    if (cIGZWinMgr* manager = GetWindowManager())
        if (cIGZCursorManager* cursors = manager->GetCursorManager())
            SetCursor(cursors->LoadCursor(kView3DCursorId), false);         // vslot 0x2a8(id, false)
    if (coverageHelper_) coverageHelper_->Init();
    paintEnabled_ = false;                                                  // +0x244
    frameTimer_.Start();
    if (host_) {
        keyAccelerator_ = host_->CreateKeyAccelerator();                     // exemplar 0x42e3ea4b + GZCOM
        cIGZWinKeyAccelerator* const keys = keyAccelerator_;
        if (keys && !keys->IsAcceleratorPresent(kPickKey, true, false)) keys->RegisterAccelerator(kPickKey, kPickCommand);   // ours
        if (keys && !keys->IsAcceleratorPresent(kSearchKey, true, false)) keys->RegisterAccelerator(kSearchKey, kSearchCommand);
        if (keys && !keys->IsAcceleratorPresent(kFiguresKey, true, false)) keys->RegisterAccelerator(kFiguresKey, kFiguresCommand);
        CreateProgressScreen(host_->CityBeingObliterated());                 // @ 0x100780910
    }
    return initialized_;
}

bool cSC4View3DWin::Shutdown() {
    if (!initialized_) return true;
    CancelPendingMenu();                                                    // port: first; removing the tools runs the answers that wait
    paintEnabled_ = false;                                                  // +0x244
    if (validationWindow_) {
        if (host_) host_->ShutdownValidationWindow(validationWindow_);
        validationWindow_->Release();
        validationWindow_ = nullptr;
    }
    if (host_ && host_->CheatCodeManagerPresent()) {
        host_->RemoveCheatCodeTarget(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)));
        for (std::uint32_t id : kView3DCheatCodes) host_->UnregisterCheatCode(id);
    }
    RemoveAllViewInputControls(true);   // a pan ends with its mark
    RemoveAllPersistentViewInputControls();
    pickTextTimer_.Stop();
    if (cIGZWinKeyAccelerator* old = keyAccelerator_.exchange(nullptr)) old->Release();
    if (cIGZWin* recorder = GetChildWindowFromID(kView3DAnimationRecorderId)) ChildRemove(recorder);
    if (host_) host_->ShutdownLotConfigurationEditors();                    // +0x270 / +0x278
    if (coverageHelper_) coverageHelper_->Shutdown();
    RemoveGUI();                                                            // @ 0x100780eaa
    if (progressScreen_) {
        if (host_) host_->ShutdownProgressScreen(progressScreen_);
        progressScreen_->Release();
        progressScreen_ = nullptr;
    }
    if (host_) host_->UnregisterCommandTable();
    if (notifications_) notifications_->RemoveAllNotifications(static_cast<cIGZMessageTarget2*>(this));
    if (host_) host_->OnView3DShutdown();
    if (windowService_) { windowService_->Release(); windowService_ = nullptr; }
    if (modelMaker_) {
        if (host_) host_->ShutdownModelMaker(modelMaker_);
        modelMaker_->Release();
        modelMaker_ = nullptr;
    }
    if (host_) host_->StopAnimationTicks();
    if (renderer_) { renderer_->Shutdown(); renderer_->Release(); renderer_ = nullptr; }
    if (filterInfo_) { filterInfo_->Release(); filterInfo_ = nullptr; }
    if (cameraControl_) { cameraControl_->Shutdown(); cameraControl_->Release(); cameraControl_ = nullptr; }
    if (cameraObject_) {
        if (host_) host_->ShutdownCameraObject(cameraObject_);
        cameraObject_->Release();
        cameraObject_ = nullptr;
    }
    if (simulatorToPause_) { simulatorToPause_->Release(); simulatorToPause_ = nullptr; }
    initialized_ = false;
    return cGZWin::Shutdown();
}

// ==================================================================================================== accessors

cIGZWin* cSC4View3DWin::AsIGZWin() {
    // The original answers this+0x18, its cGZWin subobject.
    return static_cast<cIGZWin*>(static_cast<cGZWin*>(this));
}

void cSC4View3DWin::AttachRenderStack(IRenderer3D* renderer, cIGZUnknown* camera, cSC4CameraControl* control) {
    if (renderer) renderer->AddRef();
    if (renderer_) renderer_->Release();
    renderer_ = renderer;
    if (camera) camera->AddRef();
    if (cameraObject_) cameraObject_->Release();
    cameraObject_ = camera;
    if (control) control->AddRef();
    if (cameraControl_) cameraControl_->Release();
    cameraControl_ = control;
}

void* cSC4View3DWin::GetRenderer() { return renderer_; }                    // +0x188
cIGZUnknown* cSC4View3DWin::GetModelMaker() { return modelMaker_; }         // +0x190 (400 decimal)
cIGZUnknown* cSC4View3DWin::GetCoverageHelper() { return coverageHelper_; } // +0x5f8

cISC4ViewManager* cSC4View3DWin::DataViews() const { return dynamic_cast<cISC4ViewManager*>(viewManagerSource_); }

cIGZUnknown* cSC4View3DWin::GetViewManager() {
    if (!viewManagerSource_) return nullptr;
    void* manager = nullptr;
    if (!viewManagerSource_->QueryInterface(kView3DViewManagerIid, &manager)) return nullptr;
    auto* unknown = static_cast<cIGZUnknown*>(manager);
    unknown->AddRef();
    return unknown;
}

void cSC4View3DWin::DisplayTerrainPickDebugString(int, int) {}              // @ 0x100783d74: empty in the original
void cSC4View3DWin::SetErrorReportString(const char*) {}                    // @ 0x100781454: empty in the original
bool cSC4View3DWin::GetTerrainQueryEnabled() { return terrainQueryEnabled_; }   // +0x1ca

std::uint32_t cSC4View3DWin::GetLastSelectedBuilding() {
    return hasLastSelectedBuilding_ ? lastSelectedBuilding_ : 0;            // 0x100793ae0
}
std::uint32_t cSC4View3DWin::GetLastSelectedLot() {
    return hasLastSelectedLot_ ? lastSelectedLot_ : 0;                      // 0x100793afa
}
void cSC4View3DWin::SetLastSelectedBuilding(std::uint32_t building) {
    lastSelectedBuilding_ = building;                                        // 0x100793b14
    hasLastSelectedBuilding_ = true;
}
void cSC4View3DWin::SetLastSelectedLot(std::uint32_t lot) {
    lastSelectedLot_ = lot;                                                  // 0x100793b28
    hasLastSelectedLot_ = true;
}

// ==================================================================================================== camera

bool cSC4View3DWin::SetZoom(int zoom) {
    // 0x100781e1a: clamp to +0x520 / +0x524, then ask the renderer.
    if (platform::OnSimThread() && AskView(zoom, 0, 0)) return true;   // port: the next step makes it, as a zoom of the player's
    int clamped = zoom;
    if (zoomMin_ > zoom) clamped = zoomMin_;
    else if (zoomMax_ <= zoom) clamped = zoomMax_;
    if (!renderer_) return false;
    const bool changed = renderer_->SetZoom(clamped);
    if (changed) DoTemporarySimHiddenPause();
    return changed;
}

bool cSC4View3DWin::SetZoomLimits(int minZoom, int maxZoom) {
    zoomMin_ = minZoom;
    zoomMax_ = maxZoom;
    if (maxZoom > 4) zoomMax_ = host_ ? host_->VirtualZoomLimit() : 5;
    if (!cameraControl_) return true;
    const int virtualZoom = cameraControl_->GetVirtualZoom();
    // Quirk (0x100781e96): the comparison uses the argument, not the stored +0x524.
    int target = maxZoom;
    if (virtualZoom <= maxZoom) target = virtualZoom;
    if (virtualZoom < minZoom) target = minZoom;
    if (target != virtualZoom) SetZoom(target);
    return true;
}

bool cSC4View3DWin::CanZoomIn() {
    return cameraControl_ && NewestZoom() < zoomMax_;    // 0x100781ef2
}
bool cSC4View3DWin::CanZoomOut() {
    return cameraControl_ && zoomMin_ < NewestZoom();    // 0x100781f18
}
int cSC4View3DWin::NewestZoom() const { return host_ && !platform::OwnsCityLock() ? host_->NewestZoom() : cameraControl_->GetVirtualZoom(); }

bool cSC4View3DWin::SetRotation(int rotation) {
    if (!renderer_) return false;                                           // 0x100781f3e
    const bool changed = renderer_->SetRotation(rotation);
    if (changed) DoTemporarySimHiddenPause();
    return changed;
}
bool cSC4View3DWin::RotateLeft() {
    if (!renderer_) return false;                                           // 0x100781f6e
    const bool changed = renderer_->RotateLeft();
    if (changed) DoTemporarySimHiddenPause();
    return changed;
}
bool cSC4View3DWin::RotateRight() {
    if (!renderer_) return false;                                           // 0x100781f9e
    const bool changed = renderer_->RotateRight();
    if (changed) DoTemporarySimHiddenPause();
    return changed;
}
bool cSC4View3DWin::ZoomIn() {
    if (!cameraControl_ || !renderer_) return false;                        // 0x100781fce
    if (cameraControl_->GetVirtualZoom() >= zoomMax_) return false;
    if (!renderer_->ZoomIn()) return false;
    DoTemporarySimHiddenPause();
    return true;
}
bool cSC4View3DWin::ZoomOut() {
    if (!cameraControl_ || !renderer_) return false;                        // 0x100782014
    if (zoomMin_ >= cameraControl_->GetVirtualZoom()) return false;
    if (!renderer_->ZoomOut()) return false;
    DoTemporarySimHiddenPause();
    return true;
}
bool cSC4View3DWin::SetZoomAndRotation(int zoom, int rotation) {
    if (!renderer_) return false;                                           // 0x10078205a
    int clamped = zoom;
    if (zoomMin_ > zoom) clamped = zoomMin_;
    else if (zoomMax_ <= zoom) clamped = zoomMax_;
    const bool changed = renderer_->SetZoomAndRotation(clamped, rotation);   // only the zoom is clamped
    if (changed) DoTemporarySimHiddenPause();
    return changed;
}

// ---------------------------------------------------------------------------------------------------- Modern Camera
// Port: the built-in mod "moderncamera" (sc4/ModernCamera.h has the arithmetic and the credit). None of this runs while
// the mod is off.

// The mod's RunCameraFrame: follows the mod's switch, applies the tilt the frame's mouse moves added up, and settles a
// changed view once (the mod's Refresh and FlushPendingViewUpdates), so a frame costs one camera update and one redraw.
void cSC4View3DWin::UpdateModernCamera() {
    const bool on = host_ && host_->ModernCameraOn();
    if (!on && !moderncamera::On() && !modernCameraRefresh_) return;   // the shipped camera, and settled in it
    if (!cameraControl_) return;
    if (on != moderncamera::On()) {
        const platform::PaintScope city(false);   // port: this paint has the city, and what the camera sends is heard by all at once
        SwitchModernCamera(on);
    }
    float low = 0.0f, high = 0.0f;   // the tilted clip planes cover the terrain (terraforming changes it)
    if (on && host_->TerrainHeightRange(low, high) && moderncamera::SetTerrainHeights(low, high)) modernCameraRefresh_ = true;
    if (modernCameraTilt_ != 0.0f) {
        moderncamera::AddPitch(cameraControl_->PitchAngle(), modernCameraTilt_);
        modernCameraTilt_ = 0.0f;
        modernCameraRefresh_ = true;
    }
    if (!modernCameraRefresh_) return;
    modernCameraRefresh_ = false;
    cameraControl_->SettleModernCamera();
}

// Port (built-in mod "simthread"): the next step tilts and zooms the view. False: not now, the caller does it.
bool cSC4View3DWin::AskCamera(moderncamera::Ask ask) {
    ask.zoomMin = zoomMin_;
    ask.zoomMax = zoomMax_;
    return host_ && host_->AskCamera(ask);
}

void cSC4View3DWin::SwitchModernCamera(bool on) {
    if (on == moderncamera::On() || !cameraControl_) return;
    moderncamera::SetOn(on);
    modernCameraRefresh_ = true;
    if (on) return;
    // back to the shipped view: the table's pitch (EffectivePitch) and the nearest shipped zoom level
    modernCameraTilt_ = 0.0f;
    modernCameraDragging_ = false;
    SetZoom(moderncamera::NearestClassicZoomLevel(
        moderncamera::OnScreenZoomLevel(cameraControl_->Zoom(), cameraControl_->GetCustomMagnification(), kViewportCellPixelWidth),
        kViewportCellPixelWidth));
}

// SC4CameraController::ZoomByNotches, the half that acts: the zoom stage first (the camera control's SetZoom puts the
// magnification back to 1), then the magnification inside it.
void cSC4View3DWin::ModernCameraZoom(float wheelNotches) {
    if (AskCamera({.notches = wheelNotches})) return;
    if (!cameraControl_ || !renderer_) return;
    moderncamera::AddPitch(cameraControl_->PitchAngle(), 0.0f);   // SyncAngles: zooming keeps the pitch the view has
    const int zoom = cameraControl_->Zoom();
    const float magnification = cameraControl_->GetCustomMagnification();
    const moderncamera::ZoomTarget target = moderncamera::ZoomInView(zoom, magnification, wheelNotches, zoomMin_, zoomMax_);
    if (target.zoom == zoom && target.magnification == magnification) return;
    if (target.zoom != zoom) SetZoom(target.zoom);
    if (cameraControl_->Zoom() != target.zoom) return;
    cameraControl_->SetCustomMagnification(target.magnification);
    UpdateZoomButtons();   // the virtual zoom may have changed without a zoom message
    modernCameraRefresh_ = true;
}

bool cSC4View3DWin::ProcessCommand(std::uint32_t command, cIGZCommandParameterSet& in, cIGZCommandParameterSet&) {   // Windows 0x007f1c10
    // The commands that read parameters take them from the first set, the one a shortcut's numbers arrive in: parameter 0 / 1 as
    // bools (save 0x007f2d1d, region 0x007f2d72, quit 0x007f2de7), parameter 0 as the lot of 0xec3e82f8 (0x007f31f8).
    cIGZVariant* first = in.GetParameterCount() > 0 ? in.GetParameter(0) : nullptr;
    cIGZVariant* second = in.GetParameterCount() > 1 ? in.GetParameter(1) : nullptr;
    const bool param0 = first && first->GetValBool();
    const bool param1 = second && second->GetValBool();
    const std::uint32_t item = first ? first->AsUint32() : 0;   // vslot 0x258: the stored word, no conversion
    ScriptCommand(command, param0, param1, item);
    return false;
}

namespace {
// The lots the 0x6a2b245f catalog commands place (InvokeCatalogItemCommand(0x6a2b245f, lot)).
struct PlaceLotCommand { std::uint32_t command, lot; };
constexpr PlaceLotCommand kPlaceLotCommands[] = {
    {0x6a935dfdu, 0x01000007u}, {0x6a935e0au, 0x2a2735a0u}, {0x6a935e0du, 0xea273867u}, {0x6a935e11u, 0x4a2af441u},
    {0x6a935e14u, 0x89dd094eu}, {0x6a935e17u, 0x4a2829d1u}, {0x6a935dc9u, 0x05000001u}, {0x6a935dddu, 0x6a8a358fu},
    {0x6a935ddfu, 0x6a3855d4u}, {0x6a935de6u, 0x05000002u}, {0x6a935df1u, 0x69de426bu}, {0x6a935df4u, 0x01000005u},
    {0x6a935df7u, 0x01000003u}, {0x6a935dfau, 0xa9dd1e4cu}, {0x2bfe0beau, 0x6bb942d7u}, {0x2bfe1095u, 0x0b96ae64u},
    {0x2bfe11c9u, 0x4bafba9fu},
};
// The network tools (new cSC4ViewInputControlNetworkTool(type), stacked with operation 2 when SL::spCity vslot 0xb0 allows it).
struct NetworkCommand { std::uint32_t command; int type; };
constexpr NetworkCommand kNetworkCommands[] = {
    {0x6a935dc0u, 0}, {0x6a935ddau, 1}, {0x6a935dc5u, 2}, {0x6a935dc2u, 3}, {0x6a935deeu, 4}, {0x6a935debu, 5}, {0x6b730f78u, 6},
    {0x6a935de3u, 7}, {0x2b79e72bu, 8}, {0x8be098f4u, 9}, {0x4be098f7u, 10}, {0x6be098fau, 11}, {0x4be098fdu, 12},
};
// The zoning tools (InvokeZoningTool(type)).
struct ZoneCommand { std::uint32_t command, type; };
constexpr ZoneCommand kZoneCommands[] = {
    {0x6a935d0bu, 2}, {0x6a935d0eu, 3}, {0x6a935d11u, 4}, {0x6a935d17u, 5}, {0x6a935d1au, 6}, {0x6a935d1du, 7}, {0x6a935d25u, 8},
    {0x6a935d28u, 0xe}, {0x6a935d2bu, 9}, {0x6a935d2eu, 0}, {0x6a935cf7u, 1},
};
// The panel toggles the keyboard reaches (the button found by id, iid 0x8810, then flipped; its notification does the rest).
struct PanelToggleCommand { std::uint32_t command, button; };
constexpr PanelToggleCommand kPanelToggleCommands[] = {
    {0x6a935c34u, 0x2988bc85u}, {0x6a935ca4u, 0xc988bc79u}, {0x6a935ca8u, 0x4988bc6au}, {0x6a935cabu, 0x8988bc94u},
};
}  // namespace

constexpr std::uint32_t kRemoveToolsCommand = 0x0cbc4f03u;   // ours: what opening a menu does first

// Port (built-in mod "simthread"): the commands that change the tools. Without the city they go behind the mouse's events (platform/ToolEvents.h).
static bool ChangesTools(std::uint32_t command) {
    const auto is = [command](const auto& entry) { return entry.command == command; };
    constexpr std::uint32_t kOthers[] = {0x6a935cf1u, 0x6a935cf3u, 0x6a935cf4u, 0x6a935d36u, 0xca935dbdu, 0x6a935d39u, 0x8c0b0e46u, 0xec0b0e6au,
                                         0x0b980581u, 0x0b980587u, 0xabcdee11u, 0x6b98058au, kRemoveToolsCommand};
    return std::any_of(std::begin(kPlaceLotCommands), std::end(kPlaceLotCommands), is) || std::any_of(std::begin(kNetworkCommands), std::end(kNetworkCommands), is) ||
           std::any_of(std::begin(kZoneCommands), std::end(kZoneCommands), is) || std::find(std::begin(kOthers), std::end(kOthers), command) != std::end(kOthers);
}

// ... and those that only zoom or turn the view (AskView).
static bool ZoomsOrTurns(std::uint32_t command) {
    constexpr std::uint32_t kCommands[] = {0x6a935cb7u, 0x6a935cbau, 0x6a935cbdu, 0x6a935cbfu, 0x6a935cc2u, 0x6a935cc4u, 0x6a935cc7u, 0x2bcbd5f1u,
                                           0x6a935cc9u, 0x6a935cccu};
    return std::find(std::begin(kCommands), std::end(kCommands), command) != std::end(kCommands);
}

constexpr std::uint32_t kCentreOnCursor = 0x6a935ce5u;
constexpr std::uint32_t kBudgetFailed = 0xaa5cf1e3u;   // a message
constexpr std::uint32_t kSave = 0x6a935e36u, kSaveAlternate = 0x6a935e37u;
constexpr std::uint32_t kPlaceLotOfShortcut = 0xec3e82f8u;   // Ctrl+M: the lot is the shortcut's first parameter
static bool OneOf(std::uint32_t command, std::initializer_list<std::uint32_t> list) { return std::find(list.begin(), list.end(), command) != list.end(); }
// ... and what the city's owner makes without a tool: the drawing anew, the grid, the contours, the centre on the cursor.
static bool ForCitysOwner(std::uint32_t command) { return OneOf(command, {0x6a9391a0u, 0x6a935ce8u, 0x2a94a04bu, kCentreOnCursor}); }
static bool OnSimThread(std::uint32_t command) { return ChangesTools(command) || ForCitysOwner(command) || ZoomsOrTurns(command); }   // all three
// ... and the dialogs that take the city themselves: the options, obliterate.
static bool OpensDialog(std::uint32_t command) { return OneOf(command, {0x6a935e2au, 0x6a935e2du, 0x6a935e34u, 0x2a94a5b6u}); }

// The rest is the main thread's. A closed list: a thread-check build stops at a command that is not on it.
platform::CityName cSC4View3DWin::TakesCityAs(std::uint32_t command) {
    const auto in = [command](std::initializer_list<std::uint32_t> list) { return OneOf(command, list); };
    if (OnSimThread(command) || OpensDialog(command)) return {};   // ProcessViewCommand sends them on
    // Without the city, as their buttons: scroll and stop, one step, pause and the speeds, the four panels, the selector's arrows, the tool tips, day and
    // night, the toolbar, the animation, its recorder's window, the photo's frame, the dashboard's, a shortcut's lot. No command here (a tool's key): to
    // turn a lot, the region's bitmap.
    if (in({0x6a935e1eu, 0x6a935e21u, 0x6a935e27u, 0x6a935e3fu, 0x6a9753eau, 0x6a9753edu, 0xcab22c64u, 0xac1f0449u, 0xcc1f0457u, 0xac1f045du,
            0x6a935cd8u, 0x6a935cddu, 0x6a935ce0u, 0x6a935ce2u, 0x2a94826bu, 0x2a94826eu, 0x2a948272u, 0x2a948275u, 0x2a9484dau, 0x2a9484f2u, 0x2a9484ffu,
            0x2a94850bu, 0x6a935cadu, 0x6a935cb0u, 0x6a935cb2u, 0x6a935cb5u, 0x6a935c34u, 0x6a935ca4u, 0x6a935ca8u, 0x6a935cabu, 0x0cbc4f01u, 0x0cbc4f02u,
            0x6aa9fe51u, 0x6a935cd5u, 0x6a935cd1u, kPlaceLotOfShortcut, 0x6a935e4bu, 0x6a9757c2u, kPickCommand})) return {};
    if (in({kSave, kSaveAlternate})) return "save";   // (but HandOn)
    if (command == 0x6a935e39u) return "leave";
    if (command == 0x6a935e3cu) return "quit";
    if (command == 0x2a9496c9u) return "cheat";
#if defined(OCB_THREADCHECK)
    if (platform::CityWorkerExists() && command != 0x6a935e45u) platform::ThreadCheckFail("a key's command that is not on cSC4View3DWin::TakesCityAs' list");
#endif
    return "photo";   // the album: its folder is the city's
}

constexpr std::uint32_t kSignsToggle = 0xeb9541ebu;        // the signs palette's button
constexpr std::uint32_t kDefaultBrushItem = 0x0cbc4f04u;   // ours: the default terrain brush, its id brush * 2 + flag
constexpr std::uint32_t kButtonToolItem = 0x0cbc4f05u;     // ours: the tool of a dispatch or power-line button, its id the button
constexpr std::uint32_t kMissionEscape = 0x4bb92c1fu;      // ... and the mission panel's button that ends the drive

// The catalog items whose tool the simulation thread makes: flora, a zone, a network or an intersection, a lot, a terrain brush, a
// disaster, and the global terrain tool that is a tool (7, level terrain).
static bool CatalogToolOnSimThread(std::uint32_t itemType, std::uint32_t id) {
    constexpr std::uint32_t kTypes[] = {0xea5ad08du, 0x4a2b2466u, 0x4a2b2467u, 0x6a2b245fu, 0x8a313c52u, 0x4a2b2462u, 0x4a2b2464u, kDefaultBrushItem};
    return std::find(std::begin(kTypes), std::end(kTypes), itemType) != std::end(kTypes) || (itemType == 0x6a5ac478u && id == 7);
}

// Port: rare work on the whole city, which the player asks for: this thread takes the city for it, and first makes what waits.
struct TerrainWork {
    const platform::CityExclusive city{"terrain"};
    TerrainWork() { platform::FinishToolEvents(); }
};

// Without the city: behind the mouse's events (platform/ToolEvents.h), with where the mouse is.
void cSC4View3DWin::PushCommand(std::uint32_t id, std::uint32_t item, std::function<void()>&& call) {
    platform::ToolEvent event{.kind = platform::ToolEventKind::Command, .id = id, .call = std::exchange(call, nullptr), .item = item};
    if (host_) host_->CursorOverView(this, event.x, event.y), host_->ViewPlace(event);
    if (item != 0 || ChangesTools(id)) ++toolChoices_;   // the wheel's zoom chooses nothing
    platform::ToolEventQueue().Push(std::move(event));
}

void cSC4View3DWin::ChangeTools(std::function<void()>&& change) { platform::CityCallsAtOnce() ? change() : PushCommand(0, kButtonToolItem, std::move(change)); }

// ProcessCommand's body (0x10078e2e0). The original's binary-search tree of compares is a flat switch here; every command returns 0.
bool cSC4View3DWin::ProcessViewCommand(std::uint32_t command, bool param0, bool param1, std::uint32_t item) {
    if (BesideCity() && (ChangesTools(command) || ForCitysOwner(command))) {
        PushCommand(command, 0);
        return false;
    }
    const auto keyboardIdle = [this] { return keyboardScrollX_ == 0 && keyboardScrollY_ == 0; };   // +0x504 / +0x508. port: the main thread's; asked where one scrolls
    auto stepScroll = [&](float angle) {
        if (keyboardIdle() && cameraControl_) platform::CityCall([camera = cameraControl_, angle] { camera->ScrollByViewportAngle(angle, 1.0f); });   // port: by its owner
        return false;
    };
    auto keyboardScroll = [&](int& axis, int value) {
        if (!keyboardIdle()) return false;   // a held direction blocks the others until it is released
        axis = value;
        RecalcScrollVelocity();
        return false;
    };
    auto cityAllowsTools = [&] { return host_ && host_->CanInvokeZoningTool(); };   // SL::spCity vslot 0xb0
    // new tool, AddRef, SetCurrentViewInputControl(tool, operation), Release
    auto stack = [&](cSC4ViewInputControl* tool, int operation) {
        if (!tool) return false;
        tool->AddRef();
        SetCurrentViewInputControl(tool, operation);
        tool->Release();
        return false;
    };
    auto speed = [&](int value) {                                        // 0x6a935cb0 / cb2 / cb5
        if (!simulatorToPause_) return false;
        simulatorToPause_->SetSpeed(value);                             // vslot 0xe0
        if (simulatorToPause_->IsPaused()) simulatorToPause_->UserResume();   // vslot 0x78 -> 0x60
        UpdateSpeedButtons();
        return false;
    };

    auto options = [&](int which) {
        const platform::CityDialog city("options");
        if (host_) host_->RunPreferencesDialog(which);
    };

    for (const PlaceLotCommand& entry : kPlaceLotCommands)
        if (entry.command == command) { InvokeCatalogItemCommand(0x6a2b245fu, entry.lot, false); return false; }
    for (const NetworkCommand& entry : kNetworkCommands)
        if (entry.command == command) return cityAllowsTools() ? stack(host_->CreateNetworkTool(entry.type), 2) : false;
    for (const ZoneCommand& entry : kZoneCommands)
        if (entry.command == command) { InvokeZoningTool(entry.type); return false; }
    for (const PanelToggleCommand& entry : kPanelToggleCommands) {
        if (entry.command != command) continue;
        void* raw = nullptr;
        if (panelWindow_ && panelWindow_->GetChildAsRecursive(entry.button, gz::kGZIID_cIGZWinBtn, &raw) && raw) {
            auto* button = static_cast<gz::cIGZWinBtn*>(raw);
            if (!button->GetBtnFlag(1)) button->ToggleOn();             // vslot 0x20(1) -> 0x30 / 0x38
            else button->ToggleOff();
            button->Release();
        }
        return false;
    }

    switch (command) {
        // --- scrolling, zoom, rotation
        case 0x6a935cd8: return keyboardScroll(keyboardScrollX_, -1);   // scroll left
        case 0x6a935cdd: return keyboardScroll(keyboardScrollY_, -1);   // scroll up
        case 0x6a935ce0: return keyboardScroll(keyboardScrollX_, 1);    // scroll right
        case 0x6a935ce2: return keyboardScroll(keyboardScrollY_, 1);    // scroll down
        case 0x2a94826b: case 0x2a94826e: case 0x2a948272: case 0x2a948275:   // a scroll key went up
            keyboardScrollX_ = 0;
            keyboardScrollY_ = 0;
            RecalcScrollVelocity();
            return false;
        case 0x2a9484da: return stepScroll(3.1415927f);
        case 0x2a9484f2: return stepScroll(4.712389f);
        case 0x2a9484ff: return stepScroll(0.0f);
        case 0x2a94850b: return stepScroll(1.5707964f);
        case kCentreOnCursor: {                                         // centre the view on the terrain under the cursor
            int x = 0, y = 0;
            if (!host_ || !renderer_ || !cameraControl_ || !SeesCityView()) return false;
            host_->CursorOverView(this, x, y);                          // RZ::WM() vslot 0x110 (screen to window)
            CentreOnGround(x, y);
            return false;
        }
        case 0x6a935ce8:                                                // post 0x277a9364 on SL::spMS2
            if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
                auto* message = new cRZMessage2Standard();
                message->AddRef();
                message->SetType(0x277a9364u);
                server->MessagePost(message, false);
                message->Release();
            }
            return false;
        case 0x6a935cb7: if (!AskView({}, 1, 0)) ZoomIn(); return false;                        // vslot 0x48
        case 0x6a935cba: if (!AskView({}, -1, 0)) ZoomOut(); return false;                       // vslot 0x50
        case 0x6a935cbd: case 0x6a935cbf: case 0x6a935cc2: case 0x6a935cc4: case 0x6a935cc7: case 0x2bcbd5f1: {   // vslot 0x40
            const int zoom = command == 0x6a935cbd ? 0 : command == 0x6a935cbf ? 1 : command == 0x6a935cc2 ? 2 : command == 0x6a935cc4 ? 3 : command == 0x6a935cc7 ? 4 : 5;
            if (!AskView(zoom, 0, 0)) SetZoom(zoom);
            return false;
        }
        case 0x6a935cc9: if (!AskView({}, 0, 1)) RotateLeft(); return false;     // vslot 0x78
        case 0x6a935ccc: if (!AskView({}, 0, -1)) RotateRight(); return false;   // vslot 0x80
        case 0x6a9391a0: if (renderer_) renderer_->ForceFullRedraw(); return false;   // vslot 0xa0

        // --- the simulation speed
        case 0x6a935cad:                                                // pause / resume
            if (simulatorToPause_) {
                if (!simulatorToPause_->IsPaused()) simulatorToPause_->UserPause();   // vslot 0x78 -> 0x48
                else simulatorToPause_->UserResume();                                 // -> 0x60
                if (BesideCity()) UpdateSpeedButtons();   // port: at once; with the city the simulator's message does it
            }
            return false;
        case 0x6a935cb0: return speed(0);
        case 0x6a935cb2: return speed(1);
        case 0x6a935cb5: return speed(2);

        // --- the query and demolish tools (operation 0), after dropping a current tool that does not stack
        case 0x6a935cf3: case 0x6a935cf4: case 0x6a935d36: {
            if (!cityAllowsTools()) return false;
            cSC4ViewInputControl* current = GetCurrentViewInputControl();
            if (current && !current->ShouldStack()) {                   // vslot 0x60
                RemoveCurrentViewInputControl(false);                   // vslot 0xd0
                current = GetCurrentViewInputControl();
            }
            if (command == 0x6a935cf3) {
                if (current && current->GetID() == 0xc7af928eu) return false;   // already running
                return stack(host_->CreateQueryTool(0, 0x32), 0);
            }
            if (command == 0x6a935cf4) {
                if (current && current->GetID() == 0xc7af928fu) return false;
                return stack(host_->CreateQueryTool(1, 0x32), 0);
            }
            if (current && current->GetID() == 0x46ddb5f1u) return false;
            return stack(host_->CreateDemolishTool(), 0);
        }
        case kRemoveToolsCommand:
            RemoveAllViewInputControls(false);
            return false;
        case 0x6a935cf1:                                                // escape: the tool, else the tertiary then the secondary menu
            if (!tools_.empty()) RemoveAllViewInputControls(false);
            else platform::ToolReplyQueue().Make([this] {   // port: the windows are the main thread's
                if (tertiaryMenu_ || menuPending_) CloseTertiaryMenu();
                else if (secondaryMenu_) CloseSecondaryMenu();
            });
            return false;

        // --- dispatch, signs, labels
        case 0xca935dbd: case 0x6a935d39:                               // the emergency dispatch tools 0 / 1
            if (!cityAllowsTools()) return false;
            return stack(host_ ? host_->CreateDispatchTool(command != 0xca935dbdu ? 1 : 0) : nullptr, 2);
        case 0x8c0b0e46: case 0xec0b0e6a:                               // dispatch tools 5 / 6 (no city check)
            return stack(host_ ? host_->CreateDispatchTool(command == 0xec0b0e6au ? 6 : 5) : nullptr, 2);
        case 0x0b980581: return stack(host_ ? host_->CreateSignTool() : nullptr, 2);
        case 0x0b980587: return stack(host_ ? host_->CreateLabelTool() : nullptr, 2);
        case 0xabcdee11: return stack(host_ ? host_->CreateSignLabelDemolishTool() : nullptr, 2);
        case 0x6b98058a: {                                              // signs and labels on / off
            if (!host_) return false;
            if (cSC4ViewInputControl* current = GetCurrentViewInputControl()) {
                const std::uint32_t id = current->GetID();
                if (host_->SignsAndLabelsVisible() && (id == 0x8b3ce416u || id == 0xcbcc987eu || id == 0x8b4ce5a0u))
                    RemoveAllViewInputControls(false);                  // a sign / label tool goes with them
            }
            host_->ToggleSignsAndLabels();
            SendMenuToggle(kSignsToggle);
            return false;
        }

        // --- the city
        case 0x2a94a5b6:                                                // port: from the question on it has the city, as the options below
            if (const platform::CityDialog city("obliterate"); cityAllowsTools()) ObliterateCity();
            return false;
        case 0x2a94a04b: ToggleContourDisplay(); return false;
        case 0xcab22c64: AddWinAnimationRecorder(true); return false;
        case kPlaceLotOfShortcut: if (item != 0) InvokeCatalogItemCommand(0x6a2b245fu, item, false); return false;
        case kPickCommand: Pick(); return false;
        case 0x6a935e1e: DoDayNightMenu(0xca35cb76u); return false;
        case 0x6a935e21: DoDayNightMenu(0xca35cb78u); return false;
        case 0x6a935e27: DoDayNightMenu(0xca35cb74u); return false;
        case 0x6a935e3f: if (panelWindow_) MinimizeUI(panelWindow_->IsVisible()); return false;   // vslot 0x1b8(panel vslot 0x238)
        case 0x6aa9fe51:                                                // SL::spPreferences byte 0xf0a flips
            if (std::uint8_t* preferences = host_ ? host_->Preferences() : nullptr) preferences[0xf0a] = preferences[0xf0a] == 0;
            return false;

        // --- the animation system (only with byte +0x1c8 set)
        case 0x6a9753ea:
            if ((unknown1c8_ & 0xff) && host_) platform::CityCall([host = host_] { host->PauseAnimationSystem(!host->AnimationSystemPaused()); });
            return false;
        case 0x6a9753ed:
            if ((unknown1c8_ & 0xff) && host_) platform::CityCall([host = host_] { host->StepAnimationSystem(); });
            return false;

        // --- dialogs and the app
        case 0x6a935e2a: options(0); return false;   // game
        case 0x6a935e2d: options(1); return false;   // video
        case 0x6a935e34: options(2); return false;   // audio
        case 0x6a935e45: if (host_) host_->ShowSnapshotAlbum(this); return false;
        case 0x6a935e4b: if (host_) host_->CreateSnapshotTaker(this); return false;
        case kSave: case kSaveAlternate:                                // save (0x37: the alternate save without the key)
            if (host_) host_->RequestSaveCity(!param0, command == kSaveAlternate ? true : host_->IsKeyDownNow(0x12));
            return false;
        case 0x6a935e39: if (host_) host_->RequestGoToRegionView(!param0); return false;
        case 0x6a935e3c:
            if (host_ && host_->PopupModalDialogsSafe()) host_->RequestQuit(!param0, param1);
            return false;
        default: return false;
    }
}

// ObliterateCity (0x10078fe78): the confirmation dialog, then the obliterate button goes grey, the budget panel closes and the
// cSC4ObliterateCity tool takes the view.
void cSC4View3DWin::ObliterateCity() {
    if (nSC4UI::DoScriptedModalDialog(0x2a41436cu, 0x27df05beu) != 0x6a41bbb5u) return;
    if (panelWindow_) nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelObliterateButtonId, false);
    if (currentPanel_ == kPanelBudgetIndex) HidePanel(kPanelBudgetIndex);   // +0x350
    if (cSC4ViewInputControl* tool = host_ ? host_->CreateObliterateCityTool() : nullptr) {
        tool->AddRef();
        SetCurrentViewInputControl(tool, 2);
        tool->Release();
    }
}

cIGZWinKeyAccelerator* cSC4View3DWin::GetKeyAccelerator() const { return keyAccelerator_; }   // 0x100781ab2

void cSC4View3DWin::SetKeyAccelerator(cIGZWinKeyAccelerator* accelerator) {   // 0x100781ac0
    cIGZWinKeyAccelerator* old = keyAccelerator_;
    if (old == accelerator) return;
    if (accelerator) accelerator->AddRef();
    keyAccelerator_ = accelerator;
    if (old) old->Release();
}

// ==================================================================================================== scrolling

void cSC4View3DWin::SetScrolling(bool scrolling, float angle, float speed) {   // 0x100781b06
    if (!scrolling_ && scrolling) DoScrollBegin();
    else if (scrolling_ && !scrolling) DoScrollEnd();
    scrolling_ = scrolling;
    scrollAngle_ = angle;
    scrollSpeed_ = speed;
    scrollStopping_ = false;
}

bool cSC4View3DWin::ScrollStop() {                                          // 0x100781cb4
    if (!scrolling_) return true;
    scrollStopping_ = true;
    float speed = scrollStopFactor_;
    if (scrollStopScaled_) speed *= scrollSpeed_;
    scrollStopSpeed_ = speed;
    return true;
}

void cSC4View3DWin::KillKeyboardScrolling() {                               // 0x100781cee
    if (platform::OnSimThread()) return platform::ToolReplyQueue().Make([this] { KillKeyboardScrolling(); });   // before the next event is handled
    keyboardScrollX_ = 0;
    keyboardScrollY_ = 0;
    RecalcScrollVelocity();
}

void cSC4View3DWin::RecalcScrollVelocity() {                                // 0x100781d04
    const int keyboardX = keyboardScrollX_;
    int x = edgeScrollX_;
    int y = edgeScrollY_;
    const bool keyboard = (keyboardX != 0) || (keyboardScrollY_ != 0);
    const int zoom = !cameraControl_ ? 0 : host_ && BesideCity() ? host_->DrawnZoom() : cameraControl_->Zoom();
    float speedScale = 0.0f;
    if (cameraControl_) speedScale = std::pow(kScrollSpeedBase, static_cast<float>(zoom));
    if (host_) {
        if (const std::uint8_t* preferences = host_->Preferences())
            if (preferences[kPrefsEdgeScrollEnabled]) edgeScrollX_ = 0, edgeScrollY_ = 0;
    }
    if (keyboardX != 0) x = keyboardX;
    if (keyboardScrollY_ != 0) y = keyboardScrollY_;
    if (x != 0 || y != 0) {
        const float speed = keyboard ? keyboardScrollSpeed_ : edgeScrollSpeed_;
        const float angle = kScrollDirectionAngle[y + 1][x + 1];
        SetScrolling(true, angle, speedScale * speed);
        return;
    }
    if (!scrollStopping_) ScrollStop();
}

void cSC4View3DWin::DoScrollBegin() {                                       // 0x100781b86
    platform::PerfNote("view: scroll begin");
    if (host_) host_->PostGameMessage(kMsgViewScrollBegin);
    // Port (built-in mod "simthread"): beside the simulation thread a scroll switches no render properties off. The switches spare a graphics card
    // of 1999 (the option is off as shipped); the thread's step draws with these properties, and a player who leaves in mid scroll would leave them off.
    if (platform::CityHasSteps()) return;
    cSC4RenderProperties* global = host_ ? host_->GlobalRenderProperties() : nullptr;
    if (!global || !global->BoolValue(kPropNoPartialBackingStoreCopies)) return;
    cSC4RenderProperties* app = host_ ? host_->AppRenderProperties() : nullptr;
    if (app && app != &renderProperties_) {
        renderProperties_ = *app;   // +0x540 := the live properties (the snapshot DoScrollEnd restores)
        renderPropertiesAux_ = 0;   // the dword at the source's +0x10 is not modelled by the port's class
    }
    // The switches are turned off on the *live* object (0x100781bf4 onwards), not on the snapshot.
    if (app) {
        app->SetBoolValue(kPropRenderShadows, false);
        app->SetBoolValue(kPropRenderDecals, false);
        app->SetBoolValue(kPropRenderAutomata, false);
        app->SetBoolValue(kPropRenderParticleEffects, false);
        app->SetFloatValue(kPropRenderModelThreshold, app->FloatValue(kPropRenderModelThresholdScroll));
    }
    if (host_) host_->SetScrollLightingHighlight();
}

void cSC4View3DWin::DoScrollEnd() {                                         // 0x100781908
    platform::PerfNote("view: scroll end");
    if (host_) host_->PostGameMessage(kMsgViewScrollEnd);
    if (platform::CityHasSteps()) return;
    cSC4RenderProperties* global = host_ ? host_->GlobalRenderProperties() : nullptr;
    if (!global || !global->BoolValue(kPropNoPartialBackingStoreCopies)) return;
    host_->AskCity([this, global] {
        if (global != &renderProperties_) {
            renderPropertiesAux_ = 0;
            *global = renderProperties_;
        }
        host_->RestoreLighting();
        if (renderer_) renderer_->ForceFullRedraw();
    });
}

void cSC4View3DWin::DoTemporarySimHiddenPause() {                           // 0x1007819e0
    // Port (built-in mod "simthread"): beside the simulation thread the city runs on while the view moves. A pause from before still ends in
    // its time.
    if (platform::CityHasSteps()) return;
    if (!simHiddenPaused_ && simulatorToPause_) {
        simHiddenPaused_ = true;
        simulatorToPause_->Pause();
        platform::PerfNote("view: simulator hidden pause");
    }
    simHiddenTimer_.Restart();
}

void cSC4View3DWin::DoTemporarySimHiddenResume() {                          // 0x100781a20
    if (simHiddenPaused_) {
        simHiddenPaused_ = false;
        if (simulatorToPause_) simulatorToPause_->Resume();
        platform::PerfNote("view: simulator hidden resume");
    }
    simHiddenTimer_.Reset();
}

// ==================================================================================================== view information

void cSC4View3DWin::GetCurrentViewFilterInfo(cSC4ViewFilterInformation& out) {   // 0x1007820a4
    out.filter = filterInfo_;
    if (filterInfo_) filterInfo_->AddRef();
}

bool cSC4View3DWin::SetCurrentViewFilterInfo(cSC4ViewFilterInformation& info) {   // 0x1007820ba
    cIGZUnknown* saved = filterInfo_;
    if (saved) saved->AddRef();
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kMsgViewFilterInfo);
        message->SetVoid1(&saved);
        message->SetVoid2(&info);
        server->MessageSend(message);
        message->Release();
    }
    cIGZUnknown* next = info.filter;
    if (filterInfo_ != next) {
        if (next) next->AddRef();
        if (filterInfo_) filterInfo_->Release();
        filterInfo_ = next;
    }
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kMsgViewFilterInfoDone);
        message->SetVoid1(&saved);
        message->SetVoid2(&info);
        server->MessageSend(message);
        message->Release();
    }
    // Port (mod "simthread"): a tool's data view switches the filter on the simulation thread. This window does not wait to hear
    // of it (Needs): the next picture, which the step brings whole, draws all of the view with the new filter.
    if (platform::OnSimThread() && renderer_) renderer_->ForceFullRedraw();
    if (saved) saved->Release();
    return true;
}

void cSC4View3DWin::GetCurrentViewLevelInfo(cSC4ViewLevelInformation& out) {   // 0x100782230
    out.level = viewLevel_;
}

void cSC4View3DWin::SetCurrentViewLevelInfo(cSC4ViewLevelInformation& info) {  // 0x10078223e
    const std::uint32_t previous = viewLevel_;
    if (previous == info.level) return;
    viewLevel_ = info.level;
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        std::uint32_t oldLevel = previous;
        std::uint32_t newLevel = info.level;
        for (std::uint32_t type : {kMsgViewLevelInfo, kMsgViewLevelInfoDone}) {
            auto* message = new cRZMessage2Standard();
            message->AddRef();
            message->SetType(type);
            message->SetVoid1(&oldLevel);
            message->SetVoid2(&newLevel);
            server->MessageSend(message);
            message->Release();
        }
    }
}

std::uint32_t cSC4View3DWin::GetCurrentViewLevel() { return viewLevel_; }   // 0x10078235c

void cSC4View3DWin::SetCurrentViewLevel(std::uint32_t level) {              // 0x100782368
    if (viewLevel_ == level) return;
    cSC4ViewLevelInformation info;
    info.level = level;
    SetCurrentViewLevelInfo(info);
}

// ==================================================================================================== tool stack

cSC4ViewInputControl* cSC4View3DWin::GetCurrentViewInputControl() {         // 0x100782390
    return tools_.empty() ? nullptr : tools_.back();
}

void cSC4View3DWin::DropCapture() {
    if (!platform::OnSimThread()) return pan_ ? void() : (void)GZReleaseCapture();   // a pan's is its own (EndPan)
    platform::ToolReplyQueue().Make([this, press = toolsPress_] {
        if (press == platform::ToolEventQueue().LastPress() && !pan_ && GZAmCapturing()) GZReleaseCapture();
    });
}

void cSC4View3DWin::ShowToolCursor(cSC4ViewInputControl* control) {
    const auto load = [this](std::uint32_t id) {
        cIGZWinMgr* manager = GetWindowManager();
        cIGZCursorManager* cursors = manager ? manager->GetCursorManager() : nullptr;
        if (cIGZCursor* cursor = cursors ? cursors->LoadCursor(id) : nullptr) SetCursor(cursor, true);
    };
    if (platform::OnSimThread())
        return platform::ToolReplyQueue().Make([this, load, id = control ? control->CursorId() : kView3DCursorId] { if (!pan_ && id != 0) load(id); });
    if (control) SetCursor(control->GetCursor(), true);
    else load(kView3DCursorId);
}

// Port (built-in mod "simthread"): a choice made here and now. What the queue makes was counted when it was sent, and a tool that ends itself on
// the simulation thread is no choice.
void cSC4View3DWin::CountToolChoice() {
    if (platform::OnMainThread() && !platform::ToolEventQueue().Handling()) ++toolChoices_;
}

bool cSC4View3DWin::SetCurrentViewInputControl(cSC4ViewInputControl* control, int operation) {   // 0x1007823ae
    if (!platform::ToolEventQueue().Handling()) platform::AssertMainSide("the view's tools");
    platform::FinishToolEvents();   // port (mod "simthread"): what the mouse did before belongs to the tools there are now
    CountToolChoice();
    platform::Breadcrumb("view: set tool %#x (operation %d)", control ? control->GetID() : 0u, operation);
    if (control) control->SetWindow(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)));
    cSC4ViewInputControl* previous = GetCurrentViewInputControl();
    if (previous) previous->AddRef();
    SendViewInputControlChangeMessage(previous, control);
    // port: from one tool's data view to the next one's (subways to pipes) without the normal view between them, which is a change of
    // the view's filter over the whole city that nobody sees.
    if (host_) host_->HoldDataView(true);
    if (operation == 2) RemoveAllViewInputControls(false);
    else if (operation == 1) RemoveCurrentViewInputControl(false);
    cSC4ViewInputControl* current = GetCurrentViewInputControl();
    cSC4ViewInputControl* displaced = previous;
    if (previous != current) {
        if (current) current->AddRef();
        displaced = current;
        if (previous) previous->Release();
    }
    if (displaced) {
        displaced->OnMouseExit();       // 0xb0: the tool that was on top stops seeing the mouse
        displaced->Deactivate();        // 0xc0
    }
    if (control && control->Init()) {
        control->AddRef();
        tools_.push_back(control);
        control->Activate();            // 0xb8
        if (platform::OnSimThread() || control->GetCursor()) ShowToolCursor(control);
    }
    if (host_) host_->HoldDataView(false);
    if (displaced) displaced->Release();
    return true;
}

void cSC4View3DWin::SendViewInputControlChangeMessage(cSC4ViewInputControl* previous,
                                                     cSC4ViewInputControl* next) {   // 0x100782556
    cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr;
    if (!server) return;
    auto* message = new cRZMessage2ChangeInputControl();
    message->AddRef();
    message->SetType(kMsgViewInputControlChanged);
    message->SetVoid1(previous);
    message->SetIGZUnknown(previous);
    message->SetVoid2(next);
    message->SetNext(next);             // the message's own +0x50 reference
    server->MessagePost(message, false);
    message->Release();
}

struct cSC4View3DWin::PanMark final : cSC4ViewInputControl {
    static constexpr std::uint32_t kId = 0x48e2a1f8;   // the scroll control's own: the tools go by it (kMsgViewInputControlChanged)
    PanMark(cSC4View3DWin* view, std::uint32_t press) : view_(view), press_(press) { id_ = kId; }
    bool Init() override {
        platform::ToolEventQueue().SetCaptured(true);   // not SetCapture: the mouse is the main thread's, and may be free again by now
        return cSC4ViewInputControl::Init();
    }
    bool Shutdown() override {
        if (initialized_) platform::ToolReplyQueue().Make([view = view_, press = press_] { if (press == view->panPress_) view->EndPan(); });
        return cSC4ViewInputControl::Shutdown();
    }
    bool IsSelfScrollingView() override { return true; }
    cSC4View3DWin* view_;
    std::uint32_t press_;
};

void cSC4View3DWin::BeginPan(int x, int y) {
    pan_ = host_ ? host_->CreateCityScrollTool() : nullptr;
    if (!pan_) return;
    pan_->AddRef();
    pan_->SetWindow(AsIGZWin());
    pan_->Init();
    host_->CityScrollSetMouseScroll(pan_, x, y);
    dragUnderPan_ = std::exchange(pressCapture_, false);
    panPress_ = platform::ToolEventQueue().NextPress();   // the answer to an earlier press leaves this one's capture alone
    ChangeStack([this, press = panPress_] {
        toolsPress_ = press;
        cRZAutoRefCount<cSC4ViewInputControl> mark(new PanMark(this, press));
        SetCurrentViewInputControl(mark.get(), 0);
    });
}

void cSC4View3DWin::EndPan() {
    cSC4ViewInputControl* const pan = std::exchange(pan_, nullptr);
    if (!pan) return;
    // A drag of the left button's below goes on with the mouse (the network tool takes it again, 0x00662010). Not by GZReleaseCapture: the move
    // that it posts has no button, and the tool would take it for the end.
    const bool drag = dragUnderPan_ && (lastMessageModifiers_ & 0x10) != 0 && GZAmCapturing();
    if (drag) GetWindowManager()->GZSetCapture(nullptr);
    pan->Shutdown();
    pan->Release();
    if (GZAmCapturing()) GZReleaseCapture();
    if ((pressCapture_ = drag)) GZSetCapture();
    ChangeStack([this] { TakePanMark(); });   // the cursor of the tool below comes with it
}

void cSC4View3DWin::TakePanMark() {
    platform::FinishToolEvents();
    const auto mark = std::find_if(tools_.begin(), tools_.end(), [](cSC4ViewInputControl* tool) { return tool && tool->GetID() == PanMark::kId; });
    if (mark == tools_.end()) return;
    cSC4ViewInputControl* const control = *mark;
    if (control == tools_.back()) return (void)RemoveCurrentViewInputControl(false);
    tools_.erase(mark);   // a tool came on top of it
    control->Shutdown();
    control->Release();
    ShowToolCursor(tools_.back());
}

// Port (built-in mod "simthread"): a tool ends in the city's step (a scene is over, a sim has gone). That is made behind the step, in the line of the
// tools' events: what waits there was meant for the tools there are now, and a question of theirs is answered first. If it changes the tool on
// top, nothing is left to take away.
bool cSC4View3DWin::BehindStep(bool (cSC4View3DWin::*remove)(bool), bool keepCursor) {
    if (!platform::OnSimThread() || platform::ToolEventQueue().Handling()) return false;
    platform::CityCall([this, remove, keepCursor, top = cRZAutoRefCount<cSC4ViewInputControl>(GetCurrentViewInputControl())] {
        if (top && top == GetCurrentViewInputControl()) (this->*remove)(keepCursor);
    }, true);
    return true;
}

bool cSC4View3DWin::RemoveCurrentViewInputControl(bool keepCursor) {        // 0x100782660
    if (BehindStep(&cSC4View3DWin::RemoveCurrentViewInputControl, keepCursor)) return false;
    if (!platform::ToolEventQueue().Handling()) platform::AssertMainSide("the view's tools");
    platform::FinishToolEvents();   // port (mod "simthread"): what the mouse did before belongs to the tools there are now
    cSC4ViewInputControl* control = GetCurrentViewInputControl();
    if (!control) return false;
    CountToolChoice();
    platform::Breadcrumb("view: remove tool %#x", control->GetID());
    control->AddRef();
    if (!dynamic_cast<PanMark*>(control)) DropCapture();   // the pan's was given back with the pan (EndPan), and a drag may have it again
    platform::ToolEventQueue().SetCaptured(false);
    tools_.pop_back();                  // the reference the vector held is released by the two Releases below
    control->Deactivate();
    control->Shutdown();
    control->Release();
    if (!keepCursor) {
        cSC4ViewInputControl* next = GetCurrentViewInputControl();
        if (!next) {
            ShowToolCursor(nullptr);
        } else {
            next->AddRef();
            ShowToolCursor(next);
            SendViewInputControlChangeMessage(control, next);
            next->Release();
        }
    }
    control->Release();
    return true;
}

bool cSC4View3DWin::RemoveAllViewInputControls(bool keepCursor) {           // 0x100782790
    if (BehindStep(&cSC4View3DWin::RemoveAllViewInputControls, keepCursor)) return false;
    while (RemoveCurrentViewInputControl(keepCursor)) {}
    return false;                       // the original returns 0
}

// A save takes all tools away (0x26c63343), as in the original. Those that can start again are shut down before it as they are there, so the file and
// the region's picture have nothing of a preview; nobody is told, for the player's choice has not changed.
// Port (simthread): the thread that writes the save calls it, so the mouse and the cursor are not touched here (ShowToolCursor).
void cSC4View3DWin::SuspendViewInputControls() {
    platform::FinishToolEvents();
    if (platform::ToolEventQueue().Captured()) return;   // the city is left under a drag, which goes with the save
    const auto kept = std::stable_partition(tools_.begin(), tools_.end(), [](cSC4ViewInputControl* tool) { return !tool || !tool->CanRestart(); });
    suspendedTools_.assign(kept, tools_.end());
    tools_.erase(kept, tools_.end());   // first: a tool's Shutdown can end the view's current input
    for (cSC4ViewInputControl* control : suspendedTools_) {
        control->OnMouseExit();
        control->Deactivate();
        control->Shutdown();
    }
}

void cSC4View3DWin::ResumeViewInputControls() {
    for (cSC4ViewInputControl* control : std::exchange(suspendedTools_, {})) {
        if (!control->Init()) { control->Release(); continue; }
        tools_.push_back(control);
        control->Activate();
        ShowToolCursor(control);
    }
}

bool cSC4View3DWin::AddPersistentViewInputControl(cSC4ViewInputControl* control) {   // 0x1007827b8
    if (control && control->Init()) {
        control->SetWindow(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)));
        control->AddRef();
        persistentTools_.push_back(control);
        control->Activate();
    }
    return true;
}

bool cSC4View3DWin::RemovePersistentViewInputControl(cSC4ViewInputControl* control) {   // 0x10078283e
    bool removed = false;
    for (std::size_t i = 0; i < persistentTools_.size();) {
        if (persistentTools_[i] != control) {
            ++i;
            continue;
        }
        if (control) {
            control->Deactivate();
            control->Shutdown();
            control->Release();
        }
        persistentTools_.erase(persistentTools_.begin() + static_cast<std::ptrdiff_t>(i));
        removed = true;
    }
    return removed;
}

bool cSC4View3DWin::RemoveAllPersistentViewInputControls() {                // 0x1007828c6
    while (!persistentTools_.empty()) {
        cSC4ViewInputControl* control = persistentTools_.back();
        if (control) {
            control->Deactivate();
            control->Shutdown();
            control->Release();
        }
        persistentTools_.pop_back();
    }
    return true;
}

// ==================================================================================================== dispatch

bool cSC4View3DWin::GZOnCharacter(char c) {                                 // 0x1007829f8
    if (BesideCity()) {
        if (!platform::ToolEventQueue().State().chars) return false;
        platform::ToolEvent event{.kind = platform::ToolEventKind::Char, .id = static_cast<unsigned char>(c)};
        if (host_) host_->CursorOverView(this, event.x, event.y);
        return platform::ToolEventQueue().Push(event);
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnCharacter(c);
        if (control) control->Release();
        if (handled) return true;
        if (i == 0) break;
    }
    const std::size_t count = persistentTools_.size();
    if (count == 0) return false;
    bool result = false;
    for (std::size_t index = count; index-- > 0;) {
        // Quirk (0x100782ab8): the bound is the *current* stack's size.
        if (tools_.size() <= index) return result;
        cSC4ViewInputControl* control = persistentTools_[index];
        if (control) control->AddRef();
        const bool handled = control && control->OnCharacter(c);
        if (control) control->Release();
        if (handled) result = true;
    }
    return result;
}

bool cSC4View3DWin::ProcessKeyDown(std::uint32_t key, std::uint32_t modifiers) {   // 0x100782ba2
    if (!platform::OnSimThread()) lastMessageModifiers_ = modifiers;
    bool result = false;
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnKeyDown(key, modifiers);
        if (control) control->Release();
        if (handled) { result = true; break; }
        if (i == 0) break;
    }
    bool persistentResult = result;
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnKeyDown(key, modifiers);
        if (control) control->Release();
        persistentResult = handled ? true : persistentResult;
        if (i == 0) break;
    }
    return (persistentResult & 0x101) != 0;
}

bool cSC4View3DWin::ProcessKeyUp(std::uint32_t key, std::uint32_t modifiers) {   // 0x100782d20
    if (!platform::OnSimThread()) lastMessageModifiers_ = modifiers;
    bool result = false;
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnKeyUp(key, modifiers);
        if (control) control->Release();
        if (handled) { result = true; break; }
        if (i == 0) break;
    }
    bool persistentResult = result;
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnKeyUp(key, modifiers);
        if (control) control->Release();
        persistentResult = handled ? true : persistentResult;
        if (i == 0) break;
    }
    return (persistentResult & 0x101) != 0;
}

bool cSC4View3DWin::GZOnMouseWheel(int x, int y, std::uint32_t modifiers, int delta) {   // 0x100783ae2
    lastMessageModifiers_ = modifiers;
    // Port (built-in mod "simthread"): without the city (InputFree) the view is asked for at once. The tool stack is the simulation
    // thread's then, and no tool takes the wheel (none overrides OnMouseWheel).
    // (What was sent to the tools before it is done, app/NativeWinMgr.h's InputMayGo: a key that zooms too has zoomed.)
    if (BesideCity()) {
        if (moderncamera::On() && AskCamera({.notches = static_cast<float>(delta) / 120.0f})) return true;
        if (AskView({}, delta < 1 ? -1 : 1, 0)) return true;
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseWheel(x, y, modifiers, delta);
        if (control) control->Release();
        if (handled) return true;
        if (i == 0) break;
    }
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        if (control) control->OnMouseWheel(x, y, modifiers, delta);   // the result is ignored
        if (control) control->Release();
        if (i == 0) break;
    }
    if (moderncamera::On()) {   // port: the built-in mod "moderncamera" zooms by a step of magnification per notch
        ModernCameraZoom(static_cast<float>(delta) / 120.0f);
        return true;
    }
    if (AskView({}, delta < 1 ? -1 : 1, 0)) return true;
    if (delta < 1) ZoomOut();
    else ZoomIn();
    return true;
}

bool cSC4View3DWin::GZOnMouseExit(cIGZWin*) {                               // 0x100783c7a
    edgeScrollX_ = 0;
    edgeScrollY_ = 0;
    RecalcScrollVelocity();
    UpdateCursorTextPositions(-10000, -10000);   // the view's own (i386 0x00529c5e)
    if (BesideCity()) {
        platform::ToolEvent event{.kind = platform::ToolEventKind::Exit};
        if (host_) host_->CursorOverView(this, event.x, event.y);   // ToolsPointer: a tool may ask where the mouse is
        platform::ToolEventQueue().Push(event);
    } else {
        ToolsExit();
    }
    return true;
}

void cSC4View3DWin::ToolsExit() {
    if (!tools_.empty()) {
        cSC4ViewInputControl* control = tools_.back();
        if (control) { control->AddRef(); control->OnMouseExit(); control->Release(); }
    }
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        if (control) control->OnMouseExit();
        if (control) control->Release();
        if (i == 0) break;
    }
}

// ---------------------------------------------------------------------------------------------------- the mouse
// The four button handlers and the move handler route the point through the city's mouse router
// (SL::spCity vslot 0x290) first, then offer it to the persistent tools and the input-tool stack, and
// finally do the window's own work (scrolling, cursor text, camera target).

bool cSC4View3DWin::GZOnMouseDownL(int x, int y, std::uint32_t modifiers) {   // 0x100782e9e
    lastMessageModifiers_ = modifiers;
    const bool givenUp = std::exchange(givenUp_, false);
    if (BesideCity()) {
        platform::ToolEvents& events = platform::ToolEventQueue();
        press_ = !givenUp && PushMouse({platform::ToolEventKind::DownL, x, y, modifiers, events.NextPress()}) ? Press::Heard : Press::Lost;
        if (events.State().captures && press_ == Press::Heard && !GZAmCapturing()) {
            pressCapture_ = true;
            GZSetCapture();
        }
        return true;
    }
    press_ = !givenUp && SeesCityView() ? Press::Heard : Press::Lost;
    if (press_ == Press::Lost) return true;
    if (host_) {
        if (ICityMouseRouter* router = host_->CityMouseRouter()) {
            if (router->IsActive() && !router->ProcessMouse(x, y, 0xffffffffu)) return true;
        }
    }
    const bool had = GZAmCapturing();   // a pan's, or a tool's that has the mouse from its start
    ToolsDownL(x, y, modifiers);
    // This press took the mouse, but the release may come without the city, where the main thread gives it back.
    if (platform::CityHasSteps() && !had && GZAmCapturing()) pressCapture_ = true;
    return true;
}

void cSC4View3DWin::ToolsDownL(int x, int y, std::uint32_t modifiers) {
    pressGone_ = false;
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseDownL(x, y, modifiers);
        if (control) control->Release();
        if (handled) return;
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseDownL(x, y, modifiers);
        if (control) control->Release();
        if (i < 1) return;           // quirk (0x100783022): the bottom tool's answer is ignored
        if (handled) return;
    }
}

bool cSC4View3DWin::GZOnMouseDownR(int x, int y, std::uint32_t modifiers) {   // 0x100783068
    lastMessageModifiers_ = modifiers;
    EndPan();   // of a release that nobody saw
    GZSetCapture();
    if (!BesideCity()) {
        if (ToolsDownR(x, y, modifiers)) return true;
    } else if (platform::ToolEventQueue().State().right) {   // no other tool has a use for it
        return platform::ToolEventQueue().Push({platform::ToolEventKind::DownR, x, y, modifiers});
    }
    mouseDownX_ = x;
    mouseDownY_ = y;
    draggedPastDeadZone_ = false;
    if (platform::CityHasSteps()) {
        BeginPan(x, y);
    } else if (host_) {
        // new cSC4ViewInputControlCityScroll @ 0x1002c13a2, then SetMouseScroll @ 0x1002c1930.
        if (cSC4ViewInputControl* tool = host_->CreateCityScrollTool()) {
            tool->AddRef();
            SetCurrentViewInputControl(tool, 0);
            host_->CityScrollSetMouseScroll(tool, x, y);
            tool->Release();
        }
    }
    return true;
}

bool cSC4View3DWin::ToolsDownR(int x, int y, std::uint32_t modifiers) {
    for (const auto* list : {&persistentTools_, &tools_})
        for (std::size_t i = list->size(); i-- > 0;) {
            cSC4ViewInputControl* control = (*list)[i];
            if (control) control->AddRef();
            const bool handled = control && control->OnMouseDownR(x, y, modifiers);
            if (control) control->Release();
            if (handled) return true;
        }
    return false;
}

bool cSC4View3DWin::GZOnMouseUpL(int x, int y, std::uint32_t modifiers) {   // 0x100783268
    lastMessageModifiers_ = modifiers;
    if (std::exchange(press_, Press::None) == Press::Lost) return true;
    if (BesideCity()) {
        PushRelease({platform::ToolEventKind::UpL, x, y, modifiers});
        cIGZWinMgr* manager = GetWindowManager();
        if (!GZAmCapturing() || !pressCapture_) return true;
        cIGZWin* main = manager->GetMainWindow();
        if (!main || main->GetChildWindowFromCursorPoint(x, y) != AsIGZWin()) {   // over a panel: it hears of the mouse itself
            GZReleaseCapture();
            return true;
        }
        manager->GZSetCapture(nullptr);   // the move that GZReleaseCapture posts would come back here
        return GZOnMouseMove(x, y, modifiers);
    }
    cSC4ViewInputControl* current = GetCurrentViewInputControl();
    if (GZAmCapturing() && current && !current->IsSelfScrollingView() && current->AmCapturing())
        RecalcScrollVelocity();
    if (host_) {
        if (ICityMouseRouter* router = host_->CityMouseRouter()) {
            if (router->IsActive() && !router->ProcessMouse(x, y, 1)) return true;
        }
    }
    ToolsUpL(x, y, modifiers, !SeesCityView());
    return true;
}

// Port: `late`, the picture that the player let go on is of a view that the city has left. The tools that pick at the release (bulldozer, zones,
// level terrain) find nothing there then, and take what they showed last.
void cSC4View3DWin::ToolsUpL(int x, int y, std::uint32_t modifiers, bool late) {
    struct Late {
        bool& on;
        const bool before;
        ~Late() { on = before; }
    } const scope{picksNothing_, std::exchange(picksNothing_, late)};
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseUpL(x, y, modifiers);
        if (control) control->Release();
        if (handled) return;
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseUpL(x, y, modifiers);
        if (control) control->Release();
        if (i < 1) return;           // quirk (0x1007833f8): the bottom tool's answer is ignored
        if (handled) return;
    }
}

// The view is centred on what is under the point (the city's owner).
void cSC4View3DWin::CentreOnGround(int x, int y) {
    cS3DVector3 target;                                         // nS3D::k_zero x3
    if (renderer_ && cameraControl_ && renderer_->PickTerrain(x, y, &target.x, false, true)) cameraControl_->SetViewTargetPosition(target);   // vslot 0x1e8
}

void cSC4View3DWin::CentreOn(int x, int y) {
    cS3DVector3 terrainPoint;                       // nS3D::k_zero, k_zero, k_zero
    s3d::cIS3DModelInstance* model = nullptr;
    if (renderer_ && renderer_->Pick(x, y, nullptr, model)) {
        cS3DBoundingBox box;                        // the original's constant: {1,1,1}, {0,0,0}
        box.min[0] = box.min[1] = box.min[2] = 1.0f;
        box.max[0] = box.max[1] = box.max[2] = 0.0f;
        if (model) model->GetWorldBounds(box);
        const float centreX = (box.min[0] + box.max[0]) * 0.5f;
        const float centreZ = (box.min[2] + box.max[2]) * 0.5f;
        // Quirk (0x100783561 / 0x100783574): both terrain heights are queried and both answers dropped.
        if (ITerrainEditor* terrain = host_ ? host_->TerrainEditor() : nullptr) {
            terrain->TerrainHeight(centreX, centreZ);
            terrain->TerrainHeightAt(centreX, centreZ);
        }
        const cS3DVector3 target{(box.min[0] + box.max[0]) * 0.5f,
                                 (box.min[1] + box.max[1]) * 0.5f,
                                 (box.min[2] + box.max[2]) * 0.5f};
        if (cameraControl_) cameraControl_->SetViewTargetPosition(target);
    } else if (renderer_ && renderer_->PickTerrain(x, y, &terrainPoint.x, false, true)) {
        if (cameraControl_) cameraControl_->SetViewTargetPosition(terrainPoint);
    }
    if (model) model->Release();
}

bool cSC4View3DWin::GZOnMouseUpR(int x, int y, std::uint32_t modifiers) {   // 0x100783474
    lastMessageModifiers_ = modifiers;
    EndPan();
    if (GZAmCapturing() && !(pressCapture_ && (modifiers & 0x10) != 0)) GZReleaseCapture();   // else the left button's drag has it again
    const bool centres = !std::exchange(givenUp_, false) && Centres(modifiers);
    if (BesideCity()) {
        if (centres) PushMouse({platform::ToolEventKind::Centre, x, y, modifiers});
        if (platform::ToolEventQueue().State().right) platform::ToolEventQueue().Push({platform::ToolEventKind::UpR, x, y, modifiers});
        return true;
    }
    if (centres && SeesCityView()) CentreOn(x, y);
    ToolsUpR(x, y, modifiers);
    return true;
}

void cSC4View3DWin::ToolsUpR(int x, int y, std::uint32_t modifiers) {
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseUpR(x, y, modifiers);
        if (control) control->Release();
        if (handled) return;
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseUpR(x, y, modifiers);
        if (control) control->Release();
        if (handled) return;
    }
}

bool cSC4View3DWin::GZOnMouseMove(int x, int y, std::uint32_t modifiers) {   // 0x100783786
    lastMessageModifiers_ = modifiers;
    if (moderncamera::On()) {
        // Port (built-in mod "moderncamera", Main.cpp's canvas filter): a drag with the middle button (0x40 of the modifier
        // word, Windows 0x0098b750) tilts the view. The frame applies the sum (UpdateModernCamera) and the move goes no
        // further, as in the mod.
        if ((modifiers & 0x40) != 0) {
            const float tilt = modernCameraDragging_ ? static_cast<float>(y - modernCameraDragY_) * moderncamera::kMouseRotationSensitivity : 0.0f;
            if (tilt != 0.0f && !AskCamera({.tilt = tilt})) modernCameraTilt_ += tilt;
            modernCameraDragging_ = true;
            modernCameraDragY_ = y;
            return true;
        }
        modernCameraDragging_ = false;
    }
    const bool lost = press_ == Press::Lost && (modifiers & 0x10) != 0;   // port: the drag of a press that no tool heard of
    if (BesideCity()) {
        // a release that nobody saw: no capture is left behind. (The tools find out by the move, on their side.)
        if ((modifiers & 0x10) == 0 && pressCapture_ && GZAmCapturing()) GetWindowManager()->GZSetCapture(nullptr);
        WindowMove(x, y);
        if (pan_ && pan_->OnMouseMove(x, y, modifiers)) EndPan();
        EdgeScrollMove(x, y, true, pan_ || platform::ToolEventQueue().State().selfScrolling);
        if (!lost) PushMouse({.x = x, .y = y, .mods = modifiers, .resting = restingMove_});
        return true;
    }
    bool allowEdgeScroll = true;
    if (host_) {
        if (ICityMouseRouter* router = host_->CityMouseRouter()) {
            if (router->IsActive()) {
                if (!router->ProcessMouse(x, y, 0)) return true;
                allowEdgeScroll = router->AllowsEdgeScroll();
            }
        }
    }
    WindowMove(x, y);
    if (pan_ && pan_->OnMouseMove(x, y, modifiers)) EndPan();
    platform::ToolEventQueue().pointerX = x, platform::ToolEventQueue().pointerY = y;
    if (!lost && SeesCityView()) ToolsMove(x, y, modifiers);
    cSC4ViewInputControl* current = GetCurrentViewInputControl();
    EdgeScrollMove(x, y, allowEdgeScroll, current && current->IsSelfScrollingView());
    return true;
}

bool cSC4View3DWin::AskView(std::optional<int> zoom, int zoomBy, int turnBy) {
    int asked = 0, rotation = 0;
    if (!host_ || !host_->AskedView(asked, rotation)) return BesideCity();   // without the city there is no view to change then
    // With the mod "moderncamera" a key goes behind the wheel's notches that wait, which change the zoom it steps from, in one piece.
    if (moderncamera::On() && AskCamera({.zoomBy = zoomBy, .turnBy = turnBy, .level = zoom.value_or(-1)})) return true;
    host_->AskView(std::max(zoomMin_.load(), std::min(zoom.value_or(asked) + zoomBy, zoomMax_.load())), (rotation + turnBy) & 3);
    return true;
}
// Port (built-in mod "simthread"): from the moment the city has a zoomed or turned view until its picture is there, what the mouse points at on
// the screen is elsewhere in the city: no tool hears it. A release still goes to the tools.
bool cSC4View3DWin::SeesCityView() const { return refreshesView_ || !host_ || host_->ShowsCityView(); }

// A left press after a zoom or a turn was asked for is meant for the new view, as without the thread: it stays in the line of input, and all that
// comes after it, until that is shown (native::WhyHeld). So does the right button's release that centres the view; the end of a pan does not, nor
// what a tool has of that button. Should the picture not come, it goes on after a while, so that the rest does: nobody hears it (givenUp_).
bool cSC4View3DWin::PressWaits(const cGZMessage& message, double waitedMs) {
    constexpr double kLongestMs = 5000.0;
    givenUp_ = false;
    if (waitedMs <= kLongestMs && host_ && host_->AwaitsPicture()) return true;   // after a load all input waits
    const bool centres = message.type == kGZMsgMouseUpR && Centres(static_cast<std::uint32_t>(message.param3 >> 16)) && !platform::ToolEventQueue().State().right;
    if ((message.type != kGZMsgMouseDownL && !centres) || !host_ || !host_->ViewWaits()) return false;
    cIGZWin* target = GetWindowManager()->GZGetCapture();
    if (auto* main = target ? nullptr : dynamic_cast<cGZWin*>(GetWindowManager()->GetMainWindow()))
        target = main->CursorTarget(false, static_cast<int>(message.param1), static_cast<int>(message.param2));
    if (target != AsIGZWin()) return false;   // over a panel
    givenUp_ = waitedMs > kLongestMs;
    return !givenUp_;
}

// A dialog came up while this release waited behind a click that is given up. The tools that heard its press hear it all the same: with the mod off
// it was theirs before the dialog. (A pan has ended with the capture that the dialog took.)
void cSC4View3DWin::EndPress(const cGZMessage& up) {
    const bool left = up.type == kGZMsgMouseUpL;
    if (left ? std::exchange(press_, Press::None) == Press::Heard : up.type == kGZMsgMouseUpR && platform::ToolEventQueue().State().right)
        PushRelease({left ? platform::ToolEventKind::UpL : platform::ToolEventKind::UpR, static_cast<int>(up.param1), static_cast<int>(up.param2),
                     static_cast<std::uint32_t>(up.param3 >> 16)});
}

bool cSC4View3DWin::PushMouse(platform::ToolEvent event) const {
    if (!event.resting && host_) host_->ViewPlace(event);   // (a resting move is made for the picture to come)
    if (host_) host_->DrawnNear(event);
    return platform::ToolEventQueue().Push(std::move(event), [this] { return SeesCityView(); });
}
void cSC4View3DWin::PushRelease(platform::ToolEvent up) const {
    if (PushMouse(up)) return;
    up.late = true;
    platform::ToolEventQueue().Push(std::move(up));
}

// The moves, the left button and the keys go to the tools through the queue. The right button scrolls, which is the view's own while
// no tool takes it (the driving tool does: it goes to that one by the queue); let go where it went down it centres the view, by the queue too. The wheel
// zooms, by the next step. A catalog's click goes to the queue too if its tool is one the simulation thread
// makes, or if it is a vehicle; a global terrain tool takes the city for itself.
bool cSC4View3DWin::InputFree(const cGZMessage& m) const {
    if (m.type != kMsgViewCommand) return IsMouse(m);
    const auto type = static_cast<std::uint32_t>(m.param2);
    return m.param1 == kCmdViewCatalogItem && (type == 0x0bb2e43eu || type == 0x6a5ac478u || CatalogToolOnSimThread(type, static_cast<std::uint32_t>(m.param3)));
}

platform::ToolState cSC4View3DWin::ToolsNow() const {
    platform::ToolState state;
    cSC4ViewInputControl* top = tools_.empty() ? nullptr : tools_.back();
    state.top = top ? top->GetID() : 0;
    state.depth = static_cast<std::uint8_t>(std::min<std::size_t>(tools_.size(), 0xff));
    state.selfScrolling = top && top->IsSelfScrollingView();
    for (const auto* list : {&tools_, &persistentTools_})
        for (cSC4ViewInputControl* tool : *list) {
            if (!tool) continue;
            state.captures = state.captures || tool->CapturesOnPress();
            state.chars = state.chars || tool->HearsCharacters();
            state.right = state.right || tool->TakesRightButton();
        }
    return state;
}

void cSC4View3DWin::ToolsHandle(const platform::ToolEvent& event) {
    using enum platform::ToolEventKind;
    platform::ToolEvents& events = platform::ToolEventQueue();
    events.pointerX = event.x, events.pointerY = event.y;
    // The tools pick what was under the mouse on the picture. If that is not on the city's screen they hear of a release alone, as of a late one.
    int x = event.x, y = event.y;
    bool gone = false;
    if (platform::ToolEvent now; event.view >= 0 && host_) {
        host_->ViewPlace(now);
        const auto at = event.On(now);
        gone = !at;
        if (at) std::tie(x, y) = *at;
    }
    if (event.kind == Centre) return gone ? void() : CentreOn(x, y);
    if (event.kind == DownR) return (void)ToolsDownR(x, y, event.mods);
    if (event.kind == UpR) return ToolsUpR(x, y, event.mods);
    if (event.kind != DownL && event.Pressed() && pressGone_) return;
    if (event.kind == Move) return gone ? void() : ToolsMove(x, y, event.mods);
    if (event.kind == Exit) return ToolsExit();
    if (event.kind == UpL) return ToolsUpL(x, y, event.mods, event.late || gone);
    if (event.kind == Command && event.id == kCentreOnCursor && !event.item) return gone ? void() : CentreOnGround(x, y);
    if (event.kind == Command && event.id == kPickCommand && !event.item) return gone ? void() : PickAt(x, y);
    if (event.kind == Command) return event.call ? event.call() : event.item ? InvokeCatalogItemCommand(event.item, event.id, false) : (void)ProcessViewCommand(event.id, false);
    if (event.Key()) {
        const bool down = event.kind == KeyDown, simThread = platform::OnSimThread();
        if (event.kind == Char) return (void)GZOnCharacter(static_cast<char>(event.id));
        if (down ? ProcessKeyDown(event.id, event.mods) : ProcessKeyUp(event.id, event.mods)) return;
        if (!simThread) return PassKeyOn(event.id, event.mods, down);
        if (event.ModifierKey()) return;   // no command is bound to one
        cGZMessage bound;
        cIGZWinKeyAccelerator* const keys = keyAccelerator_;
        const bool shortcut = keys && keys->TestForAccelerator(event.id, event.mods, down, bound);
        const std::uint32_t command = shortcut ? bound.type : event.above;   // the view's, or that of a window above: made here if it is the city's
        if (command == kCentreOnCursor) return gone ? void() : CentreOnGround(x, y);
        if (command == kPickCommand) return gone ? void() : HandOn(command, [this, event] { Pick(&event); });   // ours: with the key's own place
        if (OnSimThread(command)) return (void)ProcessViewCommand(command, false);
        if (!command) return;   // the windows above have nothing for it either
        return HandOn(command, [this, id = event.id, mods = event.mods, down] { PassKeyOn(id, mods, down); });   // as its button's click
    }
    toolsPress_ = event.press;
    events.SetCaptured(false);
    if (gone) pressGone_ = true;
    else ToolsDownL(x, y, event.mods);
    if (events.Captured()) return;
    // No tool captured the mouse (nothing was picked, or another took the press): the capture that the main thread took for it ends.
    platform::ToolReplyQueue().Make([this, press = event.press] {
        if (press == platform::ToolEventQueue().LastPress() && pressCapture_ && GZAmCapturing()) GZReleaseCapture();
    });
}

// Port: a script's (the Lua plug-in's command call). On the simulation thread it goes behind the step and then as a key's: who makes it is the
// command's to say. Only a dialog, or what is on platform/CityNames.h's list, has the main thread take the city.
void cSC4View3DWin::ScriptCommand(std::uint32_t command, bool param0, bool param1, std::uint32_t item) {
    if (!platform::ToolsMayChange()) return platform::BehindStep([=, this] { ScriptCommand(command, param0, param1, item); });
    const auto make = [=, this] { ProcessViewCommand(command, param0, param1, item); };
    if (!platform::OnSimThread()) return make();
    if (command == kCentreOnCursor) return CentreOnGround(ToolsPointer().x, ToolsPointer().y);
    if (OnSimThread(command)) return make();
    HandOn(command, make);
}

// The simulation thread, in the line of the tools' events: this command is the main thread's, before the next input (native::WinMgr::InputMayGo)
// or with the city.
void cSC4View3DWin::HandOn(std::uint32_t command, std::function<void()> step) {
    platform::ToolEvents& events = platform::ToolEventQueue();
    if (OpensDialog(command)) return events.Ask([step = std::move(step)] { step(); return platform::ToolEvents::Answer(); });
    // A save that this thread will write is only asked for: in a step with the city the main thread's own drain would come to it at once, and write it all.
    const bool asks = OneOf(command, {kSave, kSaveAlternate}) && host_ && host_->SavesBeside();
    if (const platform::CityName city = asks ? platform::CityName{} : TakesCityAs(command)) return events.AwaitMain(std::move(step), city);
    platform::ToolReplyQueue().Make([step = std::move(step), keys = platform::KeysToSend()] {
        const platform::InputScope scope(&keys);
        step();
    }, true);
}

// What the window manager's ProcessKeyboardMessage does with a key, down or up, that no tool took: the view's shortcut, else the windows above.
void cSC4View3DWin::PassKeyOn(std::uint32_t key, std::uint32_t modifiers, bool down) {
    if (Shortcut(key, modifiers, down)) return;
    auto* manager = dynamic_cast<gz::cGZWinMgrBase*>(GetWindowManager());
    if (!manager) return;
    cGZMessage message, unhandled;
    message.type = down ? kGZMsgKeyDown : kGZMsgKeyUp;
    message.param1 = key;
    message.param2 = modifiers;
    unhandled.type = kMsgViewKey;
    unhandled.param1 = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(AsIGZWin()));
    unhandled.param2 = message.type;
    unhandled.param3 = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&message));
    manager->PassUnhandledKey(AsIGZWin(), unhandled);
}

std::uint32_t cSC4View3DWin::CommandAbove(std::uint32_t key, std::uint32_t modifiers, bool down) {
    for (cIGZWin* window = GetParentWin(); window; window = window->GetParentWin())
        if (auto* commands = dynamic_cast<platform::KeyCommands*>(window))
            if (const std::uint32_t command = commands->Command(key, modifiers, down)) return command;
    return 0;
}

bool cSC4View3DWin::Shortcut(std::uint32_t key, std::uint32_t modifiers, bool down) {
    cGZMessage accelerator;   // the command id and its three parameters (Windows: the message overload, vslot 0x24)
    cIGZWinKeyAccelerator* const keys = keyAccelerator_;
    if (!keys || !keys->TestForAccelerator(key, modifiers, down, accelerator)) return false;
    if (accelerator.type == kPickCommand) Pick();   // ours: not in the command server's table
    else if (BesideCity() && accelerator.type == kPlaceLotOfShortcut) ProcessViewCommand(accelerator.type, false, false, static_cast<std::uint32_t>(accelerator.param1));
    else if (host_ && BesideCity()) host_->ExecuteCommand(accelerator.type);   // TakesCityAs: as a button's
    else if (host_) host_->ExecuteAcceleratorCommand(accelerator.type, static_cast<std::uint32_t>(accelerator.param1),
                                                static_cast<std::uint32_t>(accelerator.param2), static_cast<std::uint32_t>(accelerator.param3));
    return true;
}

void cSC4View3DWin::WindowMove(int x, int y) {
    const int dx = mouseDownX_ - x;
    if (std::abs(dx) >= 4) {
        draggedPastDeadZone_ = true;
    } else {
        const int dy = mouseDownY_ - y;
        if (std::abs(dy) >= 4) draggedPastDeadZone_ = true;
    }
    UpdateCursorTextPositions(x, y);
}

void cSC4View3DWin::ToolsMove(int x, int y, std::uint32_t modifiers) {
    for (std::size_t i = persistentTools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = persistentTools_[i];
        if (control) control->AddRef();
        if (control) control->OnMouseMove(x, y, modifiers);       // the result is ignored
        if (control) control->Release();
        if (i < 1) break;
    }
    for (std::size_t i = tools_.size(); i-- > 0;) {
        cSC4ViewInputControl* control = tools_[i];
        if (control) control->AddRef();
        const bool handled = control && control->OnMouseMove(x, y, modifiers);
        if (control) control->Release();
        if (i < 1 || handled) break;
    }
    // Port: the left button is up, so no drag has the mouse: its release was lost outside the window, and not every tool looks for that. (A pan has
    // it by the right button, also under a tool that is chosen meanwhile.)
    if ((modifiers & 0x10) == 0 && !tools_.empty() && std::none_of(tools_.begin(), tools_.end(), [](cSC4ViewInputControl* tool) { return tool && tool->IsSelfScrollingView(); }))
        platform::ToolEventQueue().SetCaptured(false);
}

// Port: the low bar takes the mouse down to the screen's last row, where the city scrolls. The view hears of no move over a window of its
// own, so it looks here.
bool cSC4View3DWin::ProcessCursorMessage(cGZMessage& message) {
    const int x = static_cast<int>(message.param1), y = static_cast<int>(message.param2);
    const bool bar = message.type == kGZMsgMouseMove && gz::g_lowBarShown && y >= GetH() - gz::g_lowBarShown;
    const bool handled = cGZWin::ProcessCursorMessage(message);
    if (bar) EdgeScrollMove(x, y, true, pan_ || (BesideCity() ? platform::ToolEventQueue().State() : ToolsNow()).selfScrolling);   // as over the city
    return handled;
}

void cSC4View3DWin::EdgeScrollMove(int x, int y, bool allowed, bool selfScrolling) {
    if (allowed && host_ && host_->Preferences()[kPrefsEdgeScrollEnabled]) {
        if (!selfScrolling) {
            int edgeX = -1;
            if (x > 1) edgeX = (GetW() - 1 <= x) ? 1 : 0;
            edgeScrollX_ = edgeX;
            int edgeY = -1;
            if (y > 1) edgeY = (GetH() - 1 <= y) ? 1 : 0;
            edgeScrollY_ = edgeY;
            RecalcScrollVelocity();
            return;
        }
        if (host_->GraphicsSystemAllowsSelfScroll()) return;
    }
    // Edge scrolling off (or a self-scrolling control): the edge directions go to 0, and only a change recomputes the velocity.
    // DIVERGENCE: the original recomputes on every move while edge scrolling is off, and with no direction that stops the
    // scroll, so a right-drag pan halted on every mouse move whenever the player had turned edge scrolling off.
    if (edgeScrollX_ == 0 && edgeScrollY_ == 0) return;
    edgeScrollX_ = 0;
    edgeScrollY_ = 0;
    RecalcScrollVelocity();
}

bool cSC4View3DWin::GZOnKeyDown(std::uint32_t, std::uint32_t) { return false; }   // 0x100782b82
bool cSC4View3DWin::GZOnKeyUp(std::uint32_t, std::uint32_t) { return false; }     // 0x100782b92
bool cSC4View3DWin::GZOnCommand(std::uint32_t command, std::uint64_t param) {     // 0x10078abdc
    return cGZWin::GZOnCommand(command, param);
}

// ==================================================================================================== picking

bool cSC4View3DWin::PickTerrain(int x, int y, float* out, bool arg4) {      // 0x10078292c
    if (picksNothing_) return false;
    if (!renderer_) {
        // Quirk (0x100782952): two words, not three.
        out[0] = 0.0f;
        out[1] = 0.0f;
        return false;
    }
    return renderer_->PickTerrain(x, y, out, false, arg4);
}

bool cSC4View3DWin::PickOccupant(int x, int y, cISC4Occupant*& out) {       // 0x100782962
    out = nullptr;
    if (!renderer_) return false;
    s3d::cIS3DModelInstance* model = nullptr;
    if (!renderer_->Pick(x, y, nullptr, model)) return false;
    bool found = false;
    if (model) {
        if (cIGZUnknown* owner = model->GetOwner()) {
            void* occupant = nullptr;
            if (owner->QueryInterface(0x26bb767e, &occupant)) {
                out = reinterpret_cast<cISC4Occupant*>(occupant);
                found = true;
            }
        }
        model->Release();
    }
    return found;
}

// ==================================================================================================== cursor text

void cSC4View3DWin::UpdateCursorTextPositions(int x, int y) {               // 0x100783a60
    if (cursorTextBox_) {
        // The original only repositions the box while it is visible (0x100783a7f..0x100783aaa).
        cIGZWin* boxWindow = cursorTextBox_->AsIGZWin();
        if (boxWindow && boxWindow->IsVisible()) {
            const cRZPoint point{x, y};
            cursorTextBox_->SetPointOfInterest(point);      // vslot 0x78
        }
    }
    cursorTextX_ = x;                       // +0x5b0
    cursorTextY_ = y;                       // +0x5b4
    UpdateCostIndicator(0.0f);              // the cost indicator follows the cursor too
}

// UpdateCostIndicator (0x10078178a): the indicator sits up and to the left of the cursor (its bottom-right corner 15 pixels from
// it); a paid cost instead rises from where it was paid, 200 pixels over its 1.5 s, fading with the time left, and is hidden
// when the time is up.
void cSC4View3DWin::UpdateCostIndicator(float dt) {
    if (!costIndicatorText_ || !costIndicatorBuffer_) return;
    int x = cursorTextX_;
    int y = cursorTextY_;
    if (costState_ == 2) {
        costTimer_ = static_cast<float>(static_cast<double>(costTimer_) + static_cast<double>(dt) * -1000.0);
        if (costTimer_ <= 0.0f) {
            costState_ = 0;
            if (cIGZWin* window = costIndicatorText_->AsIGZWin()) window->HideWindow();
            return;
        }
        x = costTextX_;
        y = static_cast<int>(static_cast<float>(costTextY_) + ((kCostIndicatorFadeMs - costTimer_) * 200.0f) / -kCostIndicatorFadeMs);
        SetCostIndicatorAlpha(static_cast<std::uint8_t>(static_cast<int>((costTimer_ * 255.0f) / kCostIndicatorFadeMs)));
    }
    const int width = static_cast<int>(costIndicatorBuffer_->Width());
    const int height = static_cast<int>(costIndicatorBuffer_->Height());
    const cRZRect area{x - 0xf - width, y - 0xf, x - 0xf, y - 0xf + height};
    if (cIGZWin* window = costIndicatorText_->AsIGZWin()) window->SetArea(area);
    costIndicatorText_->SetImageArea(cRZRect{0, 0, area.right - area.left, area.bottom - area.top});
}

// SetCostIndicator(cost) (0x100825b96 in the i386 build): the cost is also the amount that must be in the treasury.
void cSC4View3DWin::SetCostIndicator(std::uint32_t cost) { SetCostIndicator(cost, cost); }

// SetCostIndicator(cost, required): red when the treasury (SL::spCity's budget simulator, 0 without a city) holds less than
// `required`, yellow otherwise; it is drawn again only when the cost or the colour changed.
void cSC4View3DWin::SetCostIndicator(std::uint32_t cost, std::uint32_t required) {
    const std::int64_t funds = host_ && host_->CityExists() ? host_->CityFunds() : 0;
    const bool affordable = required == 0 || funds > 0xffffffffll || (funds >= 0 && required <= static_cast<std::uint32_t>(funds));
    platform::ToolReplyQueue().Make([this, cost, color = affordable ? 0u : 1u] { ShowCostIndicator(cost, color); });
}

void cSC4View3DWin::ShowCostIndicator(std::uint32_t cost, std::uint32_t color) {
    costTimer_ = 0.0f;
    if (costState_ == 1 && color == costColorState_ && cost == costValue_) return;
    costState_ = 1;
    costColorState_ = color;
    costValue_ = cost;
    RenderCostIndicator();
    SetCostIndicatorAlpha(color != 1 ? 0x96 : 0xff);
    if (costIndicatorText_)
        if (cIGZWin* window = costIndicatorText_->AsIGZWin()) window->ShowWindow();
}

// ClearCostIndicator: a paid cost turns white and starts its 1.5 s rise from the cursor; otherwise the indicator goes away.
void cSC4View3DWin::ClearCostIndicator(bool paid) {
    if (platform::OnSimThread()) return platform::ToolReplyQueue().Make([this, paid] { ClearCostIndicator(paid); });
    costState_ = 1;
    if (paid) {
        costColorState_ = 2;
        costState_ = 2;
        costTextX_ = cursorTextX_;
        costTextY_ = cursorTextY_;
        costTimer_ = kCostIndicatorFadeMs;
        RenderCostIndicator();
        return;
    }
    costTimer_ = 0.0f;
    costState_ = 0;
    if (costIndicatorText_)   // the original calls through the window unchecked
        if (cIGZWin* window = costIndicatorText_->AsIGZWin()) window->HideWindow();
}

// RenderCostIndicator: the money string right-aligned in the buffer, in the indicator font (0xe2b14587, else 0x68963c4c),
// drawn eight times in black one pixel around its place and once on it in the colour of the state.
void cSC4View3DWin::RenderCostIndicator() {
    if (costState_ == 0 || !costIndicatorBuffer_ || !costIndicatorText_ || !host_) return;
    cIGZFont* font = host_->WindowFont(kCostIndicatorFontId);
    cRZString text;
    host_->MakeMoneyString(static_cast<std::int64_t>(costValue_), text);
    if (!font) font = host_->WindowFont(kCostIndicatorFallbackFontId);
    if (!font) return;
    cRZRect area{0, 0, 0, 0};
    font->CalculateTextArea(text.ToChar(), text.Strlen(), area, false, true);
    const int width = area.right - area.left;
    const auto fill = static_cast<cIGZBuffer::eLockFlags>(0x8001);
    if (costIndicatorBuffer_->Lock(fill)) {
        costIndicatorBuffer_->Fill(0, nullptr);
        costIndicatorBuffer_->Unlock(fill);
    }
    if (!font->LockSurfaceForFontUse(costIndicatorBuffer_)) return;
    std::uint32_t colors[2] = {0, host_->MakeNativeColor(0, 0, 0)};
    if (costColorState_ == 0) colors[0] = host_->MakeNativeColor(0xff, 0xff, 0x28);
    else if (costColorState_ == 1) colors[0] = host_->MakeNativeColor(0xff, 0x28, 0x28);
    else if (costColorState_ == 2) colors[0] = host_->MakeNativeColor(0xff, 0xff, 0xff);
    for (const CostIndicatorPass& pass : kCostIndicatorPasses) {
        const int left = (0x7c - width) + pass.dx;
        area.right += left - area.left;
        area.bottom += pass.dy - area.top;
        area.left = left;
        area.top = pass.dy;
        font->DrawTextParagraph(costIndicatorBuffer_, area, text.ToChar(), text.Strlen(), 2, colors[pass.color], kFontDefaultColor, nullptr, nullptr);
    }
    font->UnlockSurfaceForFontUse(costIndicatorBuffer_);
}

// SetCostIndicatorAlpha: the buffer's shade colour (cIGZBufferShade): white with the alpha.
void cSC4View3DWin::SetCostIndicatorAlpha(std::uint8_t alpha) {
    if (!costIndicatorBuffer_) return;
    void* raw = nullptr;
    if (!costIndicatorBuffer_->QueryInterface(kGZIID_cIGZBufferShade, &raw) || !raw) return;
    auto* shade = static_cast<cIGZBufferShade*>(raw);
    shade->SetShadeColor(0xff, 0xff, 0xff, alpha);
    shade->Release();
}

void cSC4View3DWin::CursorTextChanged() {                                   // 0x10079155e
    if (!cursorTextBox_) return;
    if (!cursorText_.empty()) {
        const CursorTextInfo& info = cursorText_.back();   // the original reads the sentinel's back link
        cursorTextBox_->SetTitle(info.line1);              // vslot 0x30
        cursorTextBox_->SetText(info.line2);               // vslot 0x40
        cursorTextBox_->SetIcon(info.icon == 1 ? cursorTextIcon_ : nullptr);   // vslot 0x60
        cIGZWin* boxWindow = cursorTextBox_->AsIGZWin();
        if (boxWindow && !boxWindow->IsVisible()) {
            int x = 0;
            int y = 0;
            if (cIGZWinMgr* manager = GetWindowManager())
                manager->GetCursorPos(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)), x, y);
            const cRZPoint point{x, y};
            cursorTextBox_->SetPointOfInterest(point);     // vslot 0x78
            boxWindow->ShowWindow();                       // vslot 0x228 on the cGZWin subobject
        }
        return;
    }
    if (cIGZWin* boxWindow = cursorTextBox_->AsIGZWin()) {
        boxWindow->HideWindow();                           // vslot 0x230
        boxWindow->InvalidateSelfAndParents();             // vslot 0x2e0
    }
}

void cSC4View3DWin::ClearCursorText(std::uint32_t id) {                     // 0x100791772
    if (platform::OnSimThread()) return platform::ToolReplyQueue().Make([this, id] { ClearCursorText(id); });
    for (auto it = cursorText_.rbegin(); it != cursorText_.rend(); ++it) {
        if (it->key != id) continue;
        cursorText_.erase(std::next(it).base());
        CursorTextChanged();
        return;
    }
    CursorTextChanged();
}

void cSC4View3DWin::SetCursorTextPosition3D(const cS3DVector3& position) {  // 0x100791cc4
    cS3DVector3 projected = position;
    if (!host_ || !host_->ProjectPointToViewport(projected)) return;
    // port (simthread): the mayor's limo asks for it in the simulation's step; the text's window is the main thread's
    platform::ToolReplyQueue().Make([this, x = static_cast<int>(projected.x), y = static_cast<int>(projected.y)] { UpdateCursorTextPositions(x, y); });
}

void cSC4View3DWin::SetCursorText(std::uint32_t id, std::uint32_t order, const cIGZString* line1,
                                  const cIGZString* line2, int icon) {    // 0x10079132c
    if (platform::OnSimThread()) {
        const auto copy = [](const cIGZString* line) { return line ? std::optional<cRZString>(*line) : std::nullopt; };
        return platform::ToolReplyQueue().Make([this, id, order, line1 = copy(line1), line2 = copy(line2), icon] {
            SetCursorText(id, order, line1 ? &*line1 : nullptr, line2 ? &*line2 : nullptr, icon);
        });
    }
    const bool hasLine1 = line1 && line1->Strlen() != 0;
    const bool hasLine2 = line2 && line2->Strlen() != 0;
    if (!hasLine1 && !hasLine2) {
        ClearCursorText(id);
        CursorTextChanged();                // quirk (0x1007913c6): ClearCursorText already called it
        return;
    }
    auto found = cursorText_.end();
    for (auto it = cursorText_.rbegin(); it != cursorText_.rend(); ++it) {
        if (it->key != id) continue;
        found = std::next(it).base();
        break;
    }
    if (found != cursorText_.end()) {
        if (line1) found->line1.AssignFromIGZString(*line1);
        else found->line1.Erase(0, 0xffffffffu);
        // Quirk (0x10079144a): a missing second line erases the *first* string.
        if (line2) found->line2.AssignFromIGZString(*line2);
        else found->line1.Erase(0, 0xffffffffu);
        found->icon = icon;
    } else {
        // The insert scans back from the last node and inserts before the first whose order is <= this
        // one (0x10079140a); when every node has a larger order it appends at the end, which is the
        // original's behaviour (0x100791419 inserts before the sentinel).
        auto position = cursorText_.end();
        for (auto it = cursorText_.end(); it != cursorText_.begin();) {
            --it;
            if (it->order <= order) { position = it; break; }
        }
        CursorTextInfo info;
        info.key = id;
        info.order = order;
        if (line1) info.line1.AssignFromIGZString(*line1);
        if (line2) info.line2.AssignFromIGZString(*line2);
        info.icon = icon;
        cursorText_.insert(position, info);
    }
    CursorTextChanged();
}

// ==================================================================================================== panels

void cSC4View3DWin::HideMissionStatusPanel() {                              // 0x100792e7e
    if (!missionPanel_) return;
    missionToken_.Cancel();
    ChildDelete(missionPanel_);
    cIGZWin* panel = missionPanel_;
    missionPanel_ = nullptr;
    if (panel) panel->Release();
}

namespace {
constexpr std::uint32_t kMissionPanelGroup = 0x96a006b0u;
constexpr std::uint32_t kMissionDetailsId = 0xcc1a6983u, kMissionSummaryId = 0x10000005u, kMissionProgressTextId = 0x0c3cb614u;
constexpr std::uint32_t kMissionTimerTextId = 0x4c081a8eu, kMissionConditionId = 0x8c087e51u, kMissionProgressId = 0x6c3cb626u;
constexpr std::uint32_t kMissionTimerRed = 0xffff0000u, kMissionTimerDefault = 0xffffffffu;

// The summary box fits its progress line: shown, the box ends 8 below the line's bottom; hidden, 8 below its top.
void FitMissionSummary(cIGZWin* summary, cIGZWin* progressText, bool hasProgress) {
    if (!summary || !progressText) return;
    if (hasProgress) {
        summary->SetH(progressText->GetB() + 8);
        progressText->ShowWindow();
    } else {
        summary->SetH(progressText->GetT() + 8);
        progressText->HideWindow();
    }
}
}  // namespace

// i386 0x00528864: the panel 0x10000006 from script (group 0x96a006b0, instance = the mission's panel) at the view's top right,
// its details hidden, the view filtering its messages; the summary box fitted, the countdown drawn, and with no active
// situation the "no mission" condition text.
void cSC4View3DWin::ShowMissionStatusPanel(std::uint32_t id) {
    if (missionPanel_ || id == 0 || !host_) return;
    const cGZPersistResourceKey key{0, kMissionPanelGroup, id};
    missionPanel_ = host_->CreateWindowFromScript(key, static_cast<cIGZWin*>(this), kMissionPanelId);
    if (!missionPanel_) return;
    nsGZWinUtils::SetWindowVisible(missionPanel_, kMissionDetailsId, false, false);
    missionPanel_->GZWinMoveTo(GetW() - missionPanel_->GetW() - 8, 8);
    nsGZWinUtils::SetWindowNotificationTargetRecursive(missionPanel_, missionPanel_);
    missionPanel_->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));    // vslot 0x1d0 (i386)
    cIGZWin* summary = missionPanel_->GetChildWindowFromID(kMissionSummaryId);
    cIGZWin* progressText = summary ? summary->GetChildWindowFromID(kMissionProgressTextId) : nullptr;
    if (summary && progressText) {
        summary->SetH(progressText->GetT() + 8);
        progressText->HideWindow();
    }
    KillKeyboardScrolling();                                                    // view vslot 0x8c (i386)
    UpdateMissionStatusPanel();                                                 // view vslot 0xe8 (i386)
    IView3DWinHost::MissionPanelState state;
    if (host_->MissionPanelStateNow(state) && !state.active) UpdateMissionProgress(nullptr, 1);
}

// i386 0x0051ef18: the countdown "MM:SS" (hours dropped) in text 0x4c081a8e while the active situation has a time limit;
// red in the last minute, then from 20 s down blinking (red on odd seconds). Empty with no limit or no situation.
void cSC4View3DWin::UpdateMissionStatusPanel() {
    IView3DWinHost::MissionPanelState state;
    if (!missionPanel_) return;
    if (host_ && host_->MissionPanelStateNow(state) && state.active)
        ShowMissionClock(true, static_cast<std::int32_t>(state.timeLimitSeconds),
                         static_cast<std::int32_t>(static_cast<std::uint32_t>(static_cast<std::int64_t>(state.timeRemainingSeconds))));
    else ShowMissionClock(false, 0, 0);
}

void cSC4View3DWin::ShowMissionClock(bool active, std::int32_t limit, std::int32_t remaining) {
    if (!missionPanel_) return;
    cRZString text;
    std::uint32_t color = kMissionTimerDefault;
    if (active) {
        if (limit > 0) {
            const std::int32_t clamped = remaining < 0 ? 0 : remaining;
            const std::int32_t inHour = clamped - (clamped / 3600) * 3600;
            text.Sprintf("%02.2d:%02.2d", inHour / 60, inHour % 60);
            if (remaining < 60 && (remaining > 20 || (remaining & 1) != 0)) color = kMissionTimerRed;
        }
    }
    void* out = nullptr;
    if (missionPanel_->GetChildAsRecursive(kMissionTimerTextId, gz::kGZIID_cIGZWinText, &out) && out) {
        auto* timer = static_cast<gz::cIGZWinText*>(out);
        if (cIGZWin* window = timer->AsIGZWin()) window->SetCaption(text);
        timer->SetTextColor(gz::cIGZWinText::kColorText, gz::cRZColor{color});
        timer->Release();
    }
}

void cSC4View3DWin::CancelPendingMenu() {   // port: the palette the city has not answered for yet; nothing of it is made
    menuToken_.Cancel();
    vehicleAsked_ = false;
    if (std::exchange(menuPending_, false)) {
        tertiaryMenuState_ = 0;
        PlaceGroups();
    }
}

// Port, the look "Modern": the groups of a tool (app/UiPlaces.h lowbar::kMark) stand on the bar, or on the shelf while the list of one is
// open or on its way; that one is marked.
void cSC4View3DWin::PlaceGroups() {
    cIGZWin* const mark = gz::g_lowBar && secondaryMenu_ ? secondaryMenu_->GetChildWindowFromID(native::lowbar::kMark) : nullptr;
    if (!mark) return;
    const native::lowbar::Shelf shelf = native::lowbar::ShelfFor(GetW(), GetH());
    cIGZWin* const button = tertiaryMenuState_ != 0 ? secondaryMenu_->GetChildWindowFromID(groupButton_) : nullptr;
    secondaryMenu_->GZWinMoveTo(shelf.left, (button ? shelf.top : shelf.bottom) - secondaryMenu_->GetH());
    if (!button) return mark->HideWindow();
    mark->SetArea(button->GetL() - 3, button->GetT() - 3, button->GetR() + 3, button->GetB() + 3);
    mark->ShowWindow();
}

// Port, the look "Modern": a list from the bar or from a row of groups lies on the shelf. False: it stays beside its button.
bool cSC4View3DWin::LayOnShelf(cSC4WinTertiaryMenuFrame& frame, cISC4WinCatalogView& catalog, cIGZWin& sender) {
    namespace lowbar = native::lowbar;
    const bool groups = sender.GetChildWindowFromID(lowbar::kMark) != nullptr;
    if (!gz::g_lowBar || (!groups && sender.GetB() <= GetH() - gz::g_lowBar)) return false;
    const auto picture = [](lowbar::Picture id) {
        cSLBuffer image(kView3DImageType, lowbar::kPictures, id, 1, false);
        image.Load();
        return cRZAutoRefCount<cIGZBuffer>(image.GetBuffer());
    };
    const int columns = lowbar::ShelfFor(GetW(), GetH()).columns, needed = (catalog.GetItemCount() + columns - 1) / columns;
    // one height for all groups of a tool: their row stays where it is
    const lowbar::Shelf shelf = lowbar::ShelfFor(GetW(), GetH(), groups ? lowbar::kShelfRows : std::clamp(needed, 1, lowbar::kShelfRows));
    frame.LayShelf({shelf.left, shelf.top, shelf.right, shelf.bottom}, lowbar::kEdge, lowbar::kScrollWidth, picture(lowbar::kBox),
                   picture(lowbar::kScrollUp), picture(lowbar::kScrollDown));
    catalog.SetShelf({columns, lowbar::kEntryHeight, lowbar::kEdge + (groups ? sender.GetH() : 0), picture(lowbar::kMarked), picture(lowbar::kPointed)});
    return true;
}

void cSC4View3DWin::CloseSecondaryMenu() {                                  // 0x100791d18
    CancelPendingMenu();
    cIGZWin* menu = secondaryMenu_;
    if (!menu) return;
    secondaryMenu_ = nullptr;
    secondaryMenuState_ = 0;
    CloseTertiaryMenu();
    menu->HideWindow();
    // The original Releases before it ChildDeletes (0x100791d52..0x100791d60); the window manager owns
    // a reference there, while the port has to destroy it first or the pointer dangles.
    ChildDelete(menu);
    menu->Release();
}

void cSC4View3DWin::CloseTertiaryMenu() {                                   // 0x10079280e
    CancelPendingMenu();
    cIGZWin* menu = tertiaryMenu_;
    if (!menu) return;
    if (tertiaryState_) {
        // the catalog inside the frame keeps its scroll position and selection for the next time
        void* catalog = nullptr;
        if (menu->GetChildAs(0x8a2cad8bu, kGZIID_cISC4WinCatalogView, &catalog) && catalog) {
            auto* view = static_cast<cISC4WinCatalogView*>(catalog);
            tertiaryState_->scroll = view->GetScrollPosition();
            tertiaryState_->selected = view->GetSelectedItemID();
            view->Release();
        }
    }
    tertiaryMenu_ = nullptr;
    tertiaryMenuState_ = 0;
    menu->HideWindow();
    ChildDelete(menu);
    menu->Release();
    PlaceGroups();
}

// InvokeTertiaryMenu with a catalog (0x10078d1be): the palette frame to the right of `sender`'s button `alignId`, the
// catalog list inside it. The frame scrolls the catalog; the catalog reports a chosen item to the view.
void cSC4View3DWin::InvokeTertiaryMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId,
                                       cISC4WinCatalogView* catalog, std::uint32_t backgroundImage, CatalogState* state,
                                       const std::uint32_t* late) {
    if (!catalog || !sender || !host_) return;
    const std::uint32_t current = tertiaryMenuState_;
    if (current != 0) {
        CloseTertiaryMenu();
        if (current == menuId) return;                                  // the same button closes its palette
    }
    catalog->SetItemSize(0x2c, 0x2c, 5);                                // vslot 0x60
    cIGZWin* catalogWindow = catalog->AsIGZWin();
    cIGZWin* self = static_cast<cIGZWin*>(static_cast<cGZWin*>(this));
    catalogWindow->SetNotificationTarget(self);                         // vslot 0x2b0
    std::uint32_t rows = static_cast<std::uint32_t>(catalog->GetItemCount());
    if (rows == 0) rows = 1;
    if (rows > 7) rows = 8;
    std::uint32_t shown = rows < 7 ? rows : 6;
    if (GetH() > 600) shown = rows;                                     // a tall window shows the whole list
    const cRZPoint size = catalog->CalcPreferredSize(shown);            // vslot 0x68
    if (cISC4WinCalloutBox* callout = host_->CreateCalloutBox()) {      // the item names' callout
        callout->SetTextFontStyle(0xa85f1a83);
        callout->SetTitleFontStyle(0xe9c86c9d);
        callout->AsIGZWin()->HideWindow();
        if (cursorTextBox_) {
            callout->SetBackgroundImage(cursorTextBox_->GetBackgroundImage(), 8, 5);
            callout->SetConstraintRect(cursorTextBox_->GetConstraintRect());
        }
        catalog->SetCalloutBox(callout);                                // vslot 0xb0
        callout->Release();
    }
    if (!late) ProcessViewCommand(kRemoveToolsCommand, false);   // the tools go; without the city (port) behind the mouse's events
    if (submenus::On()) {   // memo.submenus.dll (Windows 007eb009): the toolbar window and button the palette opens from
        submenus::Current().lastTarget = sender;
        submenus::Current().lastPhysicalButton = alignId;
    }
    cIGZWin* button = sender->GetChildWindowFromID(alignId);
    if (!button) return;
    const int anchorX = button->GetW() / 2 + button->GetL() + sender->GetL();
    const int anchorY = button->GetH() / 2 + button->GetT() + sender->GetT();
    const int toolbarTop = gz::g_lowBar ? GetH() - gz::g_lowBar : panelWindow_ ? panelWindow_->GetT() : GetH();
    cSLBuffer image(kView3DImageType, kView3DImageGroup, backgroundImage, 1, false);
    image.Load();
    auto* frame = new cSC4WinTertiaryMenuFrame(GetWindowManager());
    frame->AddRef();
    cISC4WinTertiaryMenuFrame* frameInterface = frame;
    cIGZWin* frameWindow = frameInterface->AsIGZWin();
    frameWindow->SetID(0x8a6e61e0);
    ChildAdd(frameWindow);
    frameInterface->SetBackgroundImage(image.GetBuffer(), 0x35, 0x19, 0x50, 0x35, 4, 0x1b, 0x1d);   // vslot 0x20
    frameInterface->PositionFrame(size.x, size.y, anchorX, anchorY, 10, toolbarTop - 10);          // vslot 0x28
    LayOnShelf(*frame, *catalog, *sender);
    frameWindow->PullToFront();
    frameWindow->ShowWindow();
    tertiaryMenu_ = frameWindow;
    frameWindow->AddRef();
    tertiaryMenuState_ = menuId;
    cRZRect content;
    frameInterface->GetContentRect(content);                            // vslot 0x30
    catalogWindow->SetArea(content);
    catalogWindow->SetID(0x8a2cad8b);
    frameWindow->ChildAdd(catalogWindow);
    frameWindow->SetNotificationTarget(catalogWindow);
    tertiaryState_ = state;
    // i386 0x0052a5fc: a running tutorial hears about the palette (spCity vslot 0x148 -> IsTutorial / HandleCatalogMenu) before
    // the remembered scroll and selection come back: it flashes and points at its step's item (the water pump, the small park).
    const platform::ShowScope action(false);   // port: what follows acts on the city, also when this shows its answer
    const bool tutorial = !BesideCity() && host_->TutorialCatalogOpened(catalog);   // a tutorial's clicks have the city (native::WhyHeld)
    if (state) {
        catalog->SetScrollPosition(state->scroll);
        catalog->SetSelectedItemByID(state->selected);
        // Windows 0x007eb27f..0x007eb2f5: outside a tutorial the remembered item runs again (its tool comes back) when it is enabled
        // and belongs to the current view level; otherwise the selection is cleared.
        if (!tutorial && state->selected != 0) {
            if (cISC4CatalogItem* item = catalog->GetSelectedItem()) {
                const std::uint32_t type = item->GetItemType(), id = item->GetItemID();
                if (!item->GetEnabled() || IsCatalogItemInAnotherViewLevel(type, id)) catalog->SetSelectedItemByID(0);
                // port: a late palette puts no old tool over a choice made since its click
                else if (!late || *late == toolChoices_) InvokeCatalogItemCommand(type, id, false);
                else catalog->SetSelectedItemByID(0);   // nor does it mark the old one
            }
        }
    }
    frame->Release();
}

// Windows 0x007e5960: the view level a catalog item works in (the subway tool 0x299237bf: 2, the pipe tool 0x2992f72c: 3, every
// other item: 1) differs from the current one.
bool cSC4View3DWin::IsCatalogItemInAnotherViewLevel(std::uint32_t itemType, std::uint32_t id) const {
    std::uint32_t level = 1;
    if (itemType == 0x4a2b2467u) {
        if (id == 0x299237bfu) level = 2;
        else if (id == 0x2992f72cu) level = 3;
    }
    return level != viewLevel_;
}

// InvokeSecondaryMenu with a catalog (0x10078d762): the catalog palette in the secondary slot. The callout and the catalog are set up
// before the open menu is closed; the same button again closes it (the original then keeps the catalog's extra reference).
void cSC4View3DWin::InvokeSecondaryMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, cISC4WinCatalogView* catalog,
                                        std::uint32_t backgroundImage, CatalogState* state) {
    if (!catalog || !sender || !host_) return;
    catalog->AddRef();
    catalog->SetItemSize(0x2c, 0x2c, 5);                                // vslot 0x60
    cIGZWin* catalogWindow = catalog->AsIGZWin();
    cIGZWin* self = static_cast<cIGZWin*>(static_cast<cGZWin*>(this));
    catalogWindow->SetNotificationTarget(self);                         // vslot 0x2b0
    std::uint32_t rows = static_cast<std::uint32_t>(catalog->GetItemCount());
    if (rows == 0) rows = 1;
    if (rows > 5) rows = 6;
    const cRZPoint size = catalog->CalcPreferredSize(rows);             // vslot 0x68
    if (cISC4WinCalloutBox* callout = host_->CreateCalloutBox()) {      // new cSC4WinCalloutBox
        callout->SetTextFontStyle(0xa85f1a83);
        callout->SetTitleFontStyle(0xe9c86c9d);
        callout->AsIGZWin()->HideWindow();
        if (cursorTextBox_) {
            callout->SetBackgroundImage(cursorTextBox_->GetBackgroundImage(), 8, 5);
            callout->SetConstraintRect(cursorTextBox_->GetConstraintRect());
        }
        catalog->SetCalloutBox(callout);                                // vslot 0xb0
        callout->Release();
    }
    ProcessViewCommand(kRemoveToolsCommand, false);
    const std::uint32_t current = secondaryMenuState_;
    if (current != 0) {
        CloseSecondaryMenu();
        if (current == menuId) return;
    }
    cIGZWin* button = sender->GetChildWindowFromID(alignId);
    if (!button) { catalog->Release(); return; }
    const int anchorX = button->GetW() / 2 - 1 + sender->GetL() + button->GetL();
    const int anchorY = button->GetH() / 2 + button->GetT() + sender->GetT();
    const int toolbarTop = gz::g_lowBar ? GetH() - gz::g_lowBar : panelWindow_ ? panelWindow_->GetT() : GetH();
    cSLBuffer image(kView3DImageType, kView3DImageGroup, backgroundImage, 1, false);
    image.Load();
    auto* frame = new cSC4WinTertiaryMenuFrame(GetWindowManager());
    frame->AddRef();
    cISC4WinTertiaryMenuFrame* frameInterface = frame;
    cIGZWin* frameWindow = frameInterface->AsIGZWin();
    ChildAdd(frameWindow);
    frameInterface->SetBackgroundImage(image.GetBuffer(), 0x35, 0x19, 0x5e, 0x3e, 6, 0x28, 0x22);   // vslot 0x20
    frameInterface->PositionFrame(size.x, size.y, anchorX, anchorY, 10, toolbarTop - 10);          // vslot 0x28
    LayOnShelf(*frame, *catalog, *sender);
    frameWindow->PullToFront();
    frameWindow->ShowWindow();
    cRZRect content;
    frameInterface->GetContentRect(content);                            // vslot 0x30
    catalogWindow->SetArea(content);
    frameWindow->ChildAdd(catalogWindow);
    frameWindow->SetNotificationTarget(catalogWindow);
    catalog->Release();
    tertiaryState_ = state;                                             // +0x370 (shared with the tertiary palette)
    if (state) {
        catalog->SetScrollPosition(state->scroll);
        catalog->SetSelectedItemByID(state->selected);
    }
    if (!BesideCity()) host_->TutorialCatalogOpened(catalog);
    secondaryMenu_ = frameWindow;                                       // the frame's creation reference
    secondaryMenuState_ = menuId;
}

// DoZoneCatalogView (0x100790c4a): the zone-type list of a zoning button.
void cSC4View3DWin::DoZoneCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t propertyFilter, std::uint32_t catalogId,
                                      CatalogState* state) {
    if (submenus::On()) submenus::Current().lastVirtualButton = submenus::Current().buttonForCreateMenu = alignId;   // 007ec6e5
    cSC4WinCatalogView* catalog = nSC4UI::CreateCatalogView(0x2a3858e4, catalogId, 0, propertyFilter);
    if (catalog) catalog->AddRef();
    InvokeTertiaryMenu(propertyFilter + 0x8a3f003fu, sender, alignId, catalog, 0x14215ed1u, state);
    if (catalog) catalog->Release();
}

struct NetworkItem { std::uint32_t item; int type; };   // the network items of the catalogs, and their tools
constexpr NetworkItem kNetworkItems[] = {
    {0x8c329937u, 0}, {0x00000029u, 1}, {0x00000031u, 2}, {0xea6e379du, 3}, {0x2992f72cu, 4}, {0x00000032u, 5},
    {0x2b730c5bu, 6}, {0x299237bfu, 7}, {0x2b79e398u, 8}, {0x4be099deu, 9}, {0x0be099c1u, 10}, {0x2be099a9u, 11},
    {0x0be0998fu, 12},
};

Picked PickedOf(std::uint32_t networks, std::uint32_t zone, std::uint32_t lot, int facing) {
    if (networks) return {.kind = Picked::kNetwork, .id = static_cast<std::uint32_t>(std::countr_zero(networks))};
    if (lot) return {.kind = Picked::kLot, .id = lot, .facing = facing & 3};
    if ((1 <= zone && zone <= 9) || zone == 0xe) return {.kind = Picked::kZone, .id = zone};   // R, C, I (7: farms) and the landfill
    return {};
}

// Ours: in Mayor mode, as the "Pick" key. The palettes that the toolbar opened give way to it.
void cSC4View3DWin::Search() {
    if (!host_ || currentPanel_ == 0 || currentPanel_ == 2 || currentPanel_ == 4 || GZAmCapturing()) return;
    CloseSecondaryMenu();
    CloseTertiaryMenu();
    host_->OpenSearch(*this);
}

void cSC4View3DWin::CloseSearch() {
    if (cIGZWin* search = GetChildWindowFromID(native::kSearchWindow)) ChildDelete(search);
}

// Ours: in every mode, unlike the two above; the panel itself waits for a founded city.
void cSC4View3DWin::Figures() {
    if (host_ && !GZAmCapturing()) host_->ToggleFigures(*this);
}

// Ours, the "Pick" key: in Mayor mode (not the god panels 0 and 4, nor My Sim's 2) and with no press or pan under way. The look-up and the
// tool are one step of the tools' line, so a tool chosen or a building pulled down before or after it comes in the player's order.
void cSC4View3DWin::Pick(const platform::ToolEvent* key) {
    if (!host_ || currentPanel_ == 0 || currentPanel_ == 2 || currentPanel_ == 4 || GZAmCapturing()) return;
    if (int x = 0, y = 0; platform::CityCallsAtOnce()) return host_->CursorOverView(this, x, y) ? PickAt(x, y) : void();
    if (!key) return PushCommand(kPickCommand, 0);   // a script's: where the mouse is now
    platform::ToolEvent step = *key;                 // the key's: where the mouse was then, on the view of then (ToolsHandle)
    step.kind = platform::ToolEventKind::Command, step.id = kPickCommand, step.above = 0;
    ++toolChoices_;
    platform::ToolEventQueue().Push(std::move(step));
}

void cSC4View3DWin::PickAt(int x, int y) {
    const Picked seen = host_->CanInvokeZoningTool() ? host_->PickedAt(x, y) : Picked();
    ClearCursorText(kPickTextId);
    if (std::getenv("SC4_PICKDEBUG")) std::printf("pick at %d,%d: kind %d id %08x facing %d; cell %d,%d zone %u lot %08x\n", x, y, seen.kind, seen.id, seen.facing, seen.cellX, seen.cellZ, seen.zone, seen.lot);
    if (seen.kind == Picked::kNone) return host_->PlayUISound(kPickNoSound);   // the tool in hand stays
    if (!seen.enabled) {   // as the menu's greyed item: its name and its text
        const cRZString name(seen.name.c_str()), text(seen.text.c_str());
        SetCursorText(kPickTextId, 0, &name, &text, 1);
        const auto arm = [this] {   // the main thread's timer: the text ends after 4 s, the mouse still or not
            pickTextTimer_.Stop();
            pickTextTimer_.SetCallbackFunction([](void* view) { static_cast<cSC4View3DWin*>(view)->ClearCursorText(kPickTextId); }, this);
            pickTextTimer_.StartOneShot(4000, nullptr);
        };
        return platform::OnSimThread() ? platform::ToolReplyQueue().Make(arm) : arm();
    }
    if (seen.kind == Picked::kLot) return InvokeCatalogItemCommand(0x6a2b245fu, seen.id, false, seen.facing);
    if (seen.kind == Picked::kZone) return InvokeCatalogItemCommand(0x4a2b2466u, seen.id, false);
    for (const NetworkItem& item : kNetworkItems)
        if (item.type == static_cast<int>(seen.id)) InvokeCatalogItemCommand(0x4a2b2467u, item.item, false);
    if (cSC4ViewInputControl* const tool = seen.turningLane ? GetCurrentViewInputControl() : nullptr) tool->OnKeyDown(0x09, 0);   // as the player's Tab
}

// InvokeCatalogItemCommand (0x10078410a): a catalog item of each family starts its tool. closeMenu closes the tertiary menu first
// (the global terrain tools close the secondary one).
void cSC4View3DWin::InvokeCatalogItemCommand(std::uint32_t itemType, std::uint32_t id, bool closeMenu, int facing) {
    auto stack = [&](cSC4ViewInputControl* tool) {
        if (!tool) return;
        tool->AddRef();
        SetCurrentViewInputControl(tool, 2);
        tool->Release();
    };
    if (BesideCity() && CatalogToolOnSimThread(itemType, id)) {   // port: the menu closes here, the tool is made with the city
        if (closeMenu) itemType == 0x6a5ac478u ? CloseSecondaryMenu() : CloseTertiaryMenu();
        PushCommand(id, itemType);   // (a facing comes with the city only: PickAt)
        return;
    }
    if (itemType == kButtonToolItem) return InvokeButtonTool(id);   // before the zoning check, which a button's tool does not ask
    // SL::spCity vslot 0xb0; read only by the cases that ask, which have the city (port: a late palette restores without it)
    const auto cityAllowsTools = [&] { return host_ && host_->CanInvokeZoningTool(); };
    if (getenv("SC4_DEBUG")) fprintf(stderr, "city view: catalog item %#x type %#x\n", id, itemType);
    switch (itemType) {
        case 0x8a313c52u:                                               // a terrain brush without the scrubber's flag
            if (closeMenu) CloseTertiaryMenu();
            InvokeLandscapeTool(id, false);
            break;
        case 0xea5ad08du:                                               // a tree / flora brush
            if (closeMenu) CloseTertiaryMenu();
            if (host_) stack(host_->CreateFloraTool(id));
            break;
        case 0x0bb2e43eu:                                               // an earned vehicle: the city situation indicator follows it
            if (!host_ || std::exchange(vehicleAsked_, true)) break;      // port: one answer closes the menu, whose items are clicked no more
            platform::CityCall(menuToken_, [host = host_, id] { return host->FocusVehicle(id); }, [this](bool found) {
                vehicleAsked_ = false;
                if (found) CloseTertiaryMenu();
            });
            break;
        case 0x4a2b2462u:                                               // a terrain tool
            if (closeMenu) CloseTertiaryMenu();
            InvokeLandscapeTool(id, true);
            break;
        case 0x4a2b2464u:                                               // a disaster
            if (closeMenu) CloseTertiaryMenu();
            if (host_) host_->InvokeDisaster(*this, id);
            break;
        case 0x4a2b2466u:                                               // a zone type
            if (closeMenu) CloseTertiaryMenu();
            if (id < 0x10 && cityAllowsTools()) InvokeZoningTool(id);
            break;
        case 0x4a2b2467u: {                                             // a network, or an intersection (0x6a47xxxx)
            if (closeMenu) CloseTertiaryMenu();
            if (!cityAllowsTools()) break;
            for (const NetworkItem& item : kNetworkItems)
                if (item.item == id) { stack(host_->CreateNetworkTool(item.type)); return; }
            if ((id & 0xffff0000u) == 0x6a470000u) stack(host_->CreateNetworkIntxTool(id & 0xffffu));
            break;
        }
        case kDefaultBrushItem:
            ApplyDefaultTerrainBrush(static_cast<int>(id / 2), (id & 1) != 0);
            break;
        case 0x6a5ac478u:                                               // a global terrain tool
            if (closeMenu) CloseSecondaryMenu();
            RunGlobalTerrainTool(static_cast<int>(id));
            break;
        case 0x6a2b245fu: {                                             // a lot: the place-lot tool, under the cursor at once
            if (closeMenu) CloseTertiaryMenu();
            if (!cityAllowsTools()) break;
            cSC4ViewInputControl* tool = host_->CreatePlaceLotTool(id, facing);   // cSC4ViewInputControlPlaceLot(0, id, 0, false)
            if (!tool) break;
            tool->AddRef();
            SetCurrentViewInputControl(tool, 2);
            int x = 0, y = 0;
            const bool over = platform::OnSimThread() ? (x = ToolsPointer().x, y = ToolsPointer().y, true) : host_->CursorOverView(this, x, y);
            if (over) tool->OnMouseMove(x, y, 0);                         // vslot 0xa0
            tool->Release();
            break;
        }
        default:                                                        // 0x4a2b2463 / 0x4a2b2465 and the rest: nothing
            break;
    }
}

// DoZoningMenu (0x10078cb24): the three density lists and the de-zone / zone buttons of the zoning palette.
void cSC4View3DWin::DoZoningMenu(cIGZWin* sender, std::uint32_t button) {
    switch (button) {
        case 0xa998af42u: DoZoneCatalogView(sender, button, 0x8a3f14dcu, 0x4a2b2466u, &catalogStates_[1]); break;
        case 0xc998af00u: DoZoneCatalogView(sender, button, 0x8a3f1502u, 0x4a2b2466u, &catalogStates_[2]); break;
        case 0x29920899u: DoZoneCatalogView(sender, button, 0x8a3f1505u, 0x4a2b2466u, &catalogStates_[0]); break;
        case 0x30u: ProcessViewCommand(0x6a935d2eu, false); break;   // de-zone: InvokeZoningTool(0), by the command that makes the same tool
        case 0x991ee13u: InvokeSecondaryMenu(0xe9949936u, 0x69923479u, 0x991ee13u); break;
        default: break;
    }
}

// DoDayNightMenu (0x10078ca8c): the three day / night buttons set the 24-hour clock's display mode (0xca35cb74 day-night cycle,
// 0xca35cb76 always day, 0xca35cb78 always night); the clock's answer goes back into the preferences, then the buttons follow.
void cSC4View3DWin::DoDayNightMenu(std::uint32_t button) {
    int mode = -1;
    if (button == 0xca35cb78u) mode = 2;
    else if (button == 0xca35cb76u) mode = 1;
    else if (button == 0xca35cb74u) mode = 0;
    const bool now = platform::CityCallsAtOnce();
    if (host_) platform::CityCall([host = host_, mode] { host->SetDayNightMode(mode); });
    now ? UpdateDayNightButtons() : ShowDayNightMode(mode);   // port: the published mode is still the one of before
}

// DoLandscapeMenu (0x10078c690): the terraform palette. Buttons open the terrain-tool, flora and secondary menus, pick a brush, run a
// global terrain tool (0xaa44502..5 -> 5, 6, 3, 4) or reconcile the edges with the neighbours (0x4a551a6b).
void cSC4View3DWin::DoLandscapeMenu(cIGZWin* sender, std::uint32_t button) {
    switch (button) {
        case 0x8991ee08u: InvokeSecondaryMenu(0x09923283u, 0x49923239u, 0x8991ee08u); return;
        case 0x49e95d2bu: InvokeSecondaryMenu(0xe9923283u, 0x49923239u, 0x49e95d2bu); return;
        case 0x8a32dddbu: InvokeSecondaryMenu(0xaaa44448u, 0xca35cbedu, 0x8a32dddbu); return;
        case 0x36u: InvokeSecondaryMenu(0xaaa44448u, 0xca35cbedu, 0x36u); return;
        case 0x899231e6u: case 0x0a32ddd2u:                              // the two default brushes (raise / the other)
            CloseTertiaryMenu();
            ApplyDefaultTerrainBrush(6, button == 0x899231e6u);
            return;
        case 0xc99231dau: DoLandscapeCatalogView(sender, 0xc99231dau, 0x6a33d682u, 0x4a2b2462u, &catalogStates_[19]); return;
        case 0x152231f3u: DoLandscapeCatalogView(sender, 0x152231f3u, 0xea33d694u, 0x4a2b2462u, &catalogStates_[20]); return;
        case 0x6a3d638cu: DoLandscapeCatalogView(sender, 0x6a3d638cu, 0x8a3f131bu, 0x4a2b2462u, &catalogStates_[21]); return;
        case 0x29923215u: DoLandscapeCatalogView(sender, 0x29923215u, 0x8a3143b7u, 0x4a2b2462u, &catalogStates_[22]); return;
        case 0x4a22ea06u: DoFloraCatalogView(sender, 0x4a22ea06u, 0x8a2602bbu, 0xea5ad08du, &catalogStates_[24]); return;
        case 0xea32ddbbu: CloseTertiaryMenu(); InvokeLandscapeTool(0xea33e2fdu, false); return;
        case 0xea32dde5u: CloseTertiaryMenu(); InvokeLandscapeTool(0x4a524342u, false); return;
        case 0x4a32ddc7u: CloseTertiaryMenu(); InvokeLandscapeTool(0x0a33e37bu, false); return;
        case 0x0aa44502u: RunGlobalTerrainTool(5); return;
        case 0x0aa44503u: RunGlobalTerrainTool(6); return;
        case 0x0aa44504u: RunGlobalTerrainTool(3); return;
        case 0x0aa44505u: RunGlobalTerrainTool(4); return;
        case 0x4a551a6bu:
            CloseSecondaryMenu();
            if (const TerrainWork work; host_) host_->ReconcileTerrainEdges();
            return;
        default: return;
    }
}

// DoDisasterCopingMenu (0x10078dbb0): the emergency palette. 0x1 opens its tertiary menu, 0x992fd36 jumps to the next disaster, the
// others pick a dispatch tool.
void cSC4View3DWin::DoDisasterCopingMenu(cIGZWin* sender, std::uint32_t button) {
    (void)sender;
    switch (button) {
        case 0x1u: InvokeTertiaryMenu(0x09de3002u, 0x09de8798u, 0x1u); return;
        case 0x992fd36u: if (host_) platform::CityCall([host = host_] { host->GoToNextDisaster(); }); return;
        case 0x33u: case 0x69a30679u: case 0x4bfc8c2fu: case 0x6bfc8c55u: InvokeButtonTool(button); return;
        default: return;
    }
}

// The dispatch buttons (0x33 -> type 0, 0x69a30679 -> 1, 0x4bfc8c2f -> 6, 0x6bfc8c55 -> 5) and the power-line one (0x32, network type 5) make
// their tool without asking whether the city allows tools, which the commands for the same tools ask; so does My Street sim's (0xebf9e342).
// The mission panel's button (kMissionEscape) gives the drive's tool Escape, which ends it and its windows: never on the simulation thread
// (StacksOnSimThread), where it does nothing without that tool.
void cSC4View3DWin::InvokeButtonTool(std::uint32_t button) {
    if (BesideCity()) return PushCommand(button, kButtonToolItem);   // port: the tool is made with the city
    if (button == kMissionEscape) {
        cSC4ViewInputControl* tool = GetCurrentViewInputControl();
        if (tool && tool->GetID() == 0x2b709676u) tool->OnKeyDown(0x1b, 0);
        return;
    }
    if (!host_) return;
    if (button == 0xebf9e342u) return host_->ShowMyStreetSim();
    cSC4ViewInputControl* tool = button == 0x32u ? host_->CreateNetworkTool(5)
        : host_->CreateDispatchTool(button == 0x33u ? 0 : button == 0x69a30679u ? 1 : button == 0x4bfc8c2fu ? 6 : 5);
    if (!tool) return;
    tool->AddRef();
    SetCurrentViewInputControl(tool, 2);
    tool->Release();
}

// Port (built-in mod "simthread"): whoever has the city says what a palette's toggle is now, after each change and behind what waited when the
// palette opened. The palette open by then shows it. In the order of the changes, so the last one stands; not inside a save.
void cSC4View3DWin::SendMenuToggle(std::uint32_t button) {
    if (!host_ || !platform::CityWorkerExists() || platform::CitySimThreadMode() != platform::SimThreadMode::Normal) return;
    const bool signs = button == kSignsToggle;
    platform::ToolReplyQueue().Make([this, signs, button, on = signs ? host_->SignsAndLabelsVisible() : host_->CitySituationIndicatorVisible()] {
        if (cIGZWin* menu = signs ? tertiaryMenu_ : secondaryMenu_) nsGZWinUtils::SetButtonToggleState(menu, button, on);
    }, true);
}

void cSC4View3DWin::AskMenuToggle(std::uint32_t button) {   // the palette opens with the published value, which may be an old one
    if (!platform::CityCallsAtOnce()) platform::CityCall([this, button] { SendMenuToggle(button); }, true);
}

// DoVehicleMenu (0x10078e108): the vehicle palette (0xabb27a7a, with the city-situation indicator toggle 0xebfac720 set from the
// manager), the earned-vehicle catalogs (cars / aircraft / boats), the indicator toggle itself, and the My Street sim button.
void cSC4View3DWin::DoVehicleMenu(cIGZWin* sender, std::uint32_t button) {
    switch (button) {
        case 0xebfac717u: DoEarnedVehicleCatalogView(sender, 0xebfac717u, 0, nullptr); return;
        case 0xebfac718u: DoEarnedVehicleCatalogView(sender, 0xebfac718u, 1, nullptr); return;
        case 0xebfac719u: DoEarnedVehicleCatalogView(sender, 0xebfac719u, 2, nullptr); return;
        case 0xebfac720u:
            if (!host_) return;
            if (platform::CityCallsAtOnce()) return host_->SetCitySituationIndicatorVisible(nsGZWinUtils::GetButtonToggleState(secondaryMenu_, 0xebfac720u));
            platform::CityCall([this] {   // port: the button may show an old value
                host_->SetCitySituationIndicatorVisible(!host_->CitySituationIndicatorVisible());
                SendMenuToggle(0xebfac720u);
            });
            return;
        case 0xebf9e342u: InvokeButtonTool(button); return;
        case 0xabb27a7au:
            if (!sender) return;
            InvokeSecondaryMenu(0x6bb27447u, 0x8bb27c12u, 0xabb27a7au);
            if (secondaryMenu_ && host_) nsGZWinUtils::SetButtonToggleState(secondaryMenu_, 0xebfac720u, host_->CitySituationIndicatorVisible());
            AskMenuToggle(0xebfac720u);
            return;
        default: return;
    }
}

// DoTransportMenu (0x10078dd12): the transport building catalogs. Each button picks the lot item type of the catalog and, for some,
// one building occupant group to include; the same button again closes its palette.
void cSC4View3DWin::DoTransportMenu(cIGZWin* sender, std::uint32_t button, std::uint32_t data3) {
    std::set<std::uint32_t> include, exclude;
    std::uint32_t lotItemType = 0;
    CatalogState* state = nullptr;
    namespace sm = submenus;
    const bool submenusOn = sm::On();
    // memo.submenus.dll (Windows 007f3d04): a submenu button (ids 0x9a6c1200..0x9a6c12ff) lists the buildings of its submenu id
    // (the message's third word), no network items; the submenu becomes its toolbar button's newest layer.
    if (submenusOn && button >= sm::kTransportExtraMin && button <= sm::kTransportExtraMax) {
        sm::Current().occupantGroup = data3;
        include.insert(data3);
        sm::StoreMenuLayer(sm::Current().lastPhysicalButton, data3);
        state = &submenuCatalogStates_[data3];
    } else switch (button) {
        case 0x29u: include.insert(0x1300u); lotItemType = 0x4001u; state = &catalogStates_[15]; break;
        case 0x31u: lotItemType = 0x4005u; state = &catalogStates_[14]; break;
        case 0x299237bfu: include.insert(0x130au); lotItemType = 0x4002u; state = &catalogStates_[16]; break;
        case 0x2b730c5bu: lotItemType = 0x4000u; break;
        case 0x6999bf56u: lotItemType = 0x4000u; state = &catalogStates_[13]; break;
        case 0xa99234a6u: include.insert(0x1519u); state = &catalogStates_[18]; break;
        case 0xe99234b3u: include.insert(0x1508u); state = &catalogStates_[17]; break;
        default: break;   // the original falls through with an empty catalog
    }
    // NAM.dll's transport menu patch (Windows 007f3d3b / 007f3d1e): the seaport and airport catalogs also list the network
    // items of groups 0x4006 and 0x4007, so NAM's water and air network pieces can sit in them.
    if (const native::NamSettings* nam = native::NamOn(); nam && nam->transportMenu) {
        if (button == 0xa99234a6u) lotItemType = 0x4006u;
        else if (button == 0xe99234b3u) lotItemType = 0x4007u;
    }
    if (tertiaryMenuState_ == button) {
        CloseTertiaryMenu();
        return;
    }
    if (submenusOn) sm::Current().lastVirtualButton = sm::Current().buttonForCreateMenu = button;   // 007f3d68
    const BuildingList list{.include = include, .exclude = exclude, .lotItemType = lotItemType};
    // 007f3d86: a submenu opens beside its toolbar button, in that menu's frame, and is known by its submenu id (two clicks on
    // submenu buttons would otherwise read as the same menu and close it).
    if (submenusOn && button == sm::kVirtualSubmenuButton)
        OpenBuildingMenu(sm::Current().occupantGroup, sender, sm::Current().lastPhysicalButton, list,
                         sm::FrameImageFor(sm::Current().lastPhysicalButton), state);
    else
        OpenBuildingMenu(button, sender, button, list, 0x14215ed2u, state);
}

// DoUtilitiesMenu (0x10078cbb4): the utility building catalogs (power 0x35, water 0x39, garbage 0x40) and the power-line tool (0x32).
// The power catalog excludes group 0x1402 and, when the ordinance 0xe0d0722e is on, 0x6a650ffe; the garbage catalog shows the
// zone item type 0x2a49d7ca as well.
void cSC4View3DWin::DoUtilitiesMenu(cIGZWin* sender, std::uint32_t button) {
    if (button == 0x32u) {
        CloseTertiaryMenu();
        InvokeButtonTool(button);
        return;
    }
    if (button != 0x35u && button != 0x39u && button != 0x40u) return;
    BuildingList list;
    CatalogState* state = nullptr;
    if (button == 0x40u) {
        list = {.include = {0x1402u}, .exclude = {0x1401u}, .zoneItemType = 0x2a49d7ca};
        state = &catalogStates_[12];
    } else if (button == 0x39u) {
        list = {.include = {0x1401u}, .lotItemType = 0x4004u};
        state = &catalogStates_[11];
    } else {
        list = {.include = {0x1400u}, .exclude = {0x1402u}, .lotItemType = 0x4003u, .ordinance = 0xe0d0722eu, .ordinanceExclude = 0x6a650ffeu};
        state = &catalogStates_[10];
    }
    if (tertiaryMenuState_ == button) {
        CloseTertiaryMenu();
        return;
    }
    if (submenus::On()) submenus::Current().lastVirtualButton = submenus::Current().buttonForCreateMenu = button;   // 007f3b5d
    OpenBuildingMenu(button, sender, button, list, 0x14215ed3u, state);
}

// DoLandscapeCatalogView (0x100790aa0) / DoFloraCatalogView (0x100790b98): a catalog of terrain tools (item type 0x6a01fc2a) or of
// flora (0xe83e0437) in a palette beside the button.
void cSC4View3DWin::DoLandscapeCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t menuId, std::uint32_t catalogId,
                                           CatalogState* state) {
    cSC4WinCatalogView* catalog = nSC4UI::CreateCatalogView(0x6a01fc2au, catalogId, 0, menuId);
    if (catalog) catalog->AddRef();
    InvokeTertiaryMenu(menuId, sender, alignId, catalog, 0x14215ed0u, state);
    if (catalog) catalog->Release();
}

void cSC4View3DWin::DoFloraCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t menuId, std::uint32_t catalogId,
                                       CatalogState* state) {
    cSC4WinCatalogView* catalog = nSC4UI::CreateCatalogView(0xe83e0437u, catalogId, 0, menuId);
    if (catalog) catalog->AddRef();
    InvokeTertiaryMenu(menuId + 0xea5ada53u, sender, alignId, catalog, 0x14215ed0u, state);
    if (catalog) catalog->Release();
}

// DoEarnedVehicleCatalogView (0x100790cfc): the vehicles the city has earned, from one automata manager (`which`); without it nothing opens.
void cSC4View3DWin::DoEarnedVehicleCatalogView(cIGZWin* sender, std::uint32_t button, int which, CatalogState* state) {
    if (!host_) return;
    const auto make = [=, this](const CatalogRows& rows) -> cSC4WinCatalogView* {
        const std::optional<std::vector<BuildingRow>> vehicles = rows();
        if (!vehicles) return nullptr;
        auto* catalog = new cSC4WinCatalogView(GetWindowManager());   // WinCatalogViewConstructThunk: the global window manager
        catalog->AddRef();
        std::multimap<int, cISC4CatalogItem*> items;
        AddRowsToItemList(*vehicles, 0x0bb2e43eu, items);
        for (auto& entry : items) {
            catalog->AddItem(entry.second);
            entry.second->Release();
        }
        if (getenv("SC4_DEBUG"))
            fprintf(stderr, "city view: earned vehicle catalog %#x: %d items, sender %#x holds the button %d\n", button, catalog->GetItemCount(),
                    sender ? sender->GetID() : 0u, sender && sender->GetChildWindowFromID(button) ? 1 : 0);
        return catalog;
    };
    OpenListedMenu(button + 0x6bb2e4bcu, sender, button, 0x14215eddu, state, [host = host_, which] { return host->VehicleRows(which); }, make);
}

// AddBuildingsToItemList (0x100791d86) / AddAutomataToItemList (0x100790e52): the part that makes the items, by the windows' thread.
void cSC4View3DWin::AddRowsToItemList(const std::vector<BuildingRow>& rows, std::uint32_t itemType, std::multimap<int, cISC4CatalogItem*>& items) {
    for (const BuildingRow& row : rows) {
        auto* item = new cSC4CatalogItem();
        item->AddRef();
        cSLBuffer bitmap(cGZPersistResourceKey{0x856ddbac, 0x6a386d26, row.icon}, 1, false);
        if (cIGZBuffer* buffer = bitmap.GetBuffer()) {
            buffer->SetTransparency(AsIGZWin()->MakeFillColor(0xff, 0, 0xff));
            item->SetIcon(buffer);
        }
        cRZString name, description;
        name.AssignFromChars(row.name.data(), static_cast<std::uint32_t>(row.name.size()));
        description.AssignFromChars(row.description.data(), static_cast<std::uint32_t>(row.description.size()));
        item->SetName(name);
        item->SetDescription(description);
        item->SetCost(row.cost);
        item->SetItemID(row.id);
        item->SetItemType(itemType);
        item->SetEnabled(row.enabled);
        items.emplace(row.order, item);
    }
}

// CreateBuildingMenu (0x10078d074): a catalog of the lot (0x4a2b2467) and zone (0x4a2b2466) items of the given types plus the buildings
// AddBuildingsToItemList picks (`rows`, asked after the others); the items are added in the multimap's order and the list's references dropped.
cSC4WinCatalogView* cSC4View3DWin::CreateBuildingMenu(const BuildingList& list, const submenus::Request& request, const CatalogRows& rows) {
    std::multimap<int, cISC4CatalogItem*> items;
    auto* catalog = new cSC4WinCatalogView(GetWindowManager());   // WinCatalogViewConstructThunk: the global window manager
    catalog->AddRef();
    if (list.lotItemType != 0) nSC4UI::CreateCatalogItemList(items, catalog, 0x2a3858e4u, 0x4a2b2467u, 0, list.lotItemType, request.nested);
    if (0 < list.zoneItemType)
        nSC4UI::CreateCatalogItemList(items, catalog, 0x2a3858e4u, 0x4a2b2466u, 0, static_cast<std::uint32_t>(list.zoneItemType), request.nested);
    // memo.submenus.dll (Windows 007f074e): the menu's submenu buttons, then in a submenu its flora and (from a transport toolbar
    // button) its network items.
    namespace sm = submenus;
    if (sm::On()) {
        const auto add = [&](std::uint32_t group, std::uint32_t id, std::uint32_t parent, std::uint32_t filter) {
            nSC4UI::CreateCatalogItemList(items, catalog, group, id, parent, filter, request.nested);
        };
        if (request.parent != 0) add(sm::kMiscCatalogGroup, sm::kSubmenuItemType, request.parent, sm::kClassSubmenu);
        if (request.nested) {
            add(sm::kFloraGroup, sm::kToolPlopFlora, request.group, sm::kItemButtonIdProp);
            if (sm::IsTransportButton(request.button)) add(sm::kMiscCatalogGroup, sm::kToolPlopNetwork, request.group, sm::kClassNetwork);
        }
    }
    AddRowsToItemList(*rows(), 0x6a2b245fu, items);
    for (auto& entry : items) {
        catalog->AddItem(entry.second);
        entry.second->Release();
    }
    return catalog;
}

void cSC4View3DWin::OpenBuildingMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, BuildingList list,
                                     std::uint32_t backgroundImage, CatalogState* state) {
    const submenus::Request request = submenus::TakeRequest();
    if (!host_) return;
    OpenListedMenu(menuId, sender, alignId, backgroundImage, state, [host = host_, list, request, rewards = host_->RewardsUnlocked()] {
        std::set<std::uint32_t> exclude = list.exclude;
        if (list.ordinance != 0 && host->OrdinanceOn(list.ordinance)) exclude.insert(list.ordinanceExclude);
        return std::optional(host->BuildingRows(list.include, exclude, rewards, request));
    }, [=, this](const CatalogRows& rows) { return CreateBuildingMenu(list, request, rows); });
}

// Port: a palette of buildings or vehicles. The city's owner lists them (`work`), this thread makes the items and the palette (`make`, which
// asks for the list in its place): both at once with the city in hand.
// Else (built-in mod "simthread") what the click itself does is done now, tertiaryMenuState_ says which palette is coming (the same button,
// Escape or a close calls it off) and the palette opens with the answer.
void cSC4View3DWin::OpenListedMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, std::uint32_t backgroundImage, CatalogState* state,
                                   const CatalogRows& work, const std::function<cSC4WinCatalogView*(const CatalogRows&)>& make) {
    if (!sender) return;
    const bool later = !platform::CityCallsAtOnce();
    std::uint32_t choices = 0;
    groupButton_ = alignId;
    if (later) {   // InvokeTertiaryMenu's own start
        const std::uint32_t current = tertiaryMenuState_;
        CloseTertiaryMenu();
        if (current == menuId) return;
        ProcessViewCommand(kRemoveToolsCommand, false);
        if (submenus::On()) {
            submenus::Current().lastTarget = sender;
            submenus::Current().lastPhysicalButton = alignId;
        }
        if (!sender->GetChildWindowFromID(alignId)) return;
        tertiaryMenuState_ = menuId;
        menuPending_ = true;
        choices = toolChoices_;
        PlaceGroups();
    }
    const auto show = [=, this](const CatalogRows& rows) {
        cSC4WinCatalogView* catalog = make(rows);
        InvokeTertiaryMenu(menuId, sender, alignId, catalog, backgroundImage, state, later ? &choices : nullptr);
        if (catalog) catalog->Release();
        PlaceGroups();
    };
    if (!later) return show(work);
    platform::CityCall(menuToken_, work, [this, show](const std::optional<std::vector<BuildingRow>>& rows) {
        menuPending_ = false;
        tertiaryMenuState_ = 0;
        show([&rows] { return rows; });
    }, true);
}

// The two menu invokers build a script window (group 0x96a006b0) as a child of the view, route its commands to the
// view, align it to the toolbar button and show it. The tertiary one is the same with the other slot.
void cSC4View3DWin::InvokeSecondaryMenu(std::uint32_t script, std::uint32_t windowId, std::uint32_t alignTo) {
    ProcessViewCommand(kRemoveToolsCommand, false);                     // vslot 0xd8
    const std::uint32_t current = secondaryMenuState_;
    if (current != 0) {
        CloseSecondaryMenu();
        if (current == windowId) return;                                // the same button closes its menu
    }
    if (!host_) return;
    cGZPersistResourceKey key{0, 0x96a006b0u, script};
    cIGZWin* menu = host_->CreateWindowFromScript(key, static_cast<cIGZWin*>(static_cast<cGZWin*>(this)), windowId);
    if (!menu) return;
    void* gen = nullptr;
    if (menu->QueryInterface(kGZIID_cIGZWinGenView, &gen) && gen) {
        auto* view = static_cast<gz::cIGZWinGen*>(gen);
        menu->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));    // vslot 0x3a0
        view->SetWinGenFlag(4, false);                                  // cIGZWinGen vslot 0x30 (4, 0), (1, 0)
        view->SetWinGenFlag(1, false);
        view->Release();
    }
    host_->AlignWindowToWindow(menu->GetID(), 0xaaaau, alignTo);         // the new window's own id (vslot 0x1f8)
    menu->PullToFront();                                                // vslot 0xb8
    menu->ShowWindow();                                                 // vslot 0x228
    secondaryMenu_ = menu;
    secondaryMenuState_ = windowId;
    PlaceGroups();
}

void cSC4View3DWin::InvokeTertiaryMenu(std::uint32_t script, std::uint32_t windowId, std::uint32_t alignTo) {
    ProcessViewCommand(kRemoveToolsCommand, false);
    const std::uint32_t current = tertiaryMenuState_;
    if (current != 0) {
        CloseTertiaryMenu();
        if (current == windowId) return;
    }
    if (!host_) return;
    cGZPersistResourceKey key{0, 0x96a006b0u, script};
    cIGZWin* menu = host_->CreateWindowFromScript(key, static_cast<cIGZWin*>(static_cast<cGZWin*>(this)), windowId);
    if (!menu) return;
    void* gen = nullptr;
    if (menu->QueryInterface(kGZIID_cIGZWinGenView, &gen) && gen) {
        auto* view = static_cast<gz::cIGZWinGen*>(gen);
        menu->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));
        view->SetWinGenFlag(4, false);
        view->SetWinGenFlag(1, false);
        view->Release();
    }
    host_->AlignWindowToWindow(menu->GetID(), 0xaaaau, alignTo);
    menu->PullToFront();                                                // vslot 0xb8
    menu->ShowWindow();                                                 // vslot 0x228
    tertiaryMenu_ = menu;
    tertiaryMenuState_ = windowId;
}

void cSC4View3DWin::CreateProgressScreen(bool flag) {                       // 0x100780910
    if (!host_) return;
    // new cSC4ProgressScreen(GetArea(), flag) @ 0x10032cecc: the host owns the class, the view holds one
    // reference and initialises it (0x10032d23e).
    progressScreen_ = host_->CreateProgressScreen(static_cast<cIGZWin*>(static_cast<cGZWin*>(this)),
                                                 GetArea(), flag);
    if (!progressScreen_) return;
    progressScreen_->AddRef();
    host_->InitProgressScreen(progressScreen_);
}

void cSC4View3DWin::DeleteProgressScreen() {                                // Mac i386 0x0051c8f2
    if (!progressScreen_) return;
    if (host_) host_->ShutdownProgressScreen(progressScreen_);
    progressScreen_->Release();
    progressScreen_ = nullptr;
}

void cSC4View3DWin::UpdateProgressMessage() {                               // 0x100788d98
    if (!progressScreen_ || !host_) return;
    cRZString empty;                        // the original passes a default-constructed string
    host_->SetProgressCaption(progressScreen_, 1, empty);
}

void cSC4View3DWin::AddWinAnimationRecorder(bool enable) {                  // 0x100780d78
    cIGZWin* existing = GetChildWindowFromID(kView3DAnimationRecorderId);
    if (!enable) {
        if (existing) ChildRemove(existing);
        return;
    }
    if (existing || !host_) return;
    cIGZWin* recorder = host_->CreateWinAnimationRecorder();     // new + ctor + AddRef, 0x1003728a4
    if (!recorder) return;
    cRZString directory;
    host_->UserDataDirectory(directory);                        // SL::UserDataDirectory @ 0x100040556
    directory.AppendChars("RecordedAnimations", 18);
    directory.AppendChars("/", 1);
    host_->RecorderSetAnimationOutputDirectory(recorder, directory, true);
    recorder->SetID(kView3DAnimationRecorderId);
    ChildAdd(recorder);
    recorder->Release();
}

// ==================================================================================================== the GUI

// AddGUI (0x1007892fc, 5411 bytes): builds the whole city UI out of nine UI-script windows, three GZCOM
// objects, two image buffers and the five window procedures, in this order:
//  1. the toolbar panel (+0x280) and its cIGZWinGen view (+0x288), placed at (w/3+5, h+0xb-panelH) when the
//     view is at least three times as wide as the panel is tall, else at (5, ...);
//  2. the GZCOM toolbar button (+0x290, a cIGZWinBtn) with its image skin, tip text, id 0x43 and the panel as
//     its notification target;
//  3. the five panel windows (+0x2b0..+0x328 + panelAttach_), each wrapped by nSC4UI's child-set alignment;
//     panel 1 additionally takes the child 0xe9889775 (its own win proc) and panel 2 the MySim child 0xabb26b0e;
//  4. the three text controls of the toolbar (date / budget / population);
//  5. the news ticker window, its control host child 0xaa231508 and its Init;
//  6. the four panel windows are pulled to the front, then the map view (+0x498), the town-hall window (+0x4b0),
//     the graphs window (+0x4a0, + the graphs proc) and the building-select window (+0x4a8, + its proc);
//  7. the budget proc, the cursor-text callout box (+0x5d0) with its two font styles and background image, its
//     cursor icon (+0x5f0), the cost-indicator window (+0x5c8) and its 0x80x0x20 buffer (+0x5c0);
//  8. the advisor popup tracker (+0x4d0, APT-6), the compass window (GZCOM) and its compass win proc;
//  9. finally, when the city does not exist yet, panel 0 is opened and the "new city" / "mayor" buttons are
//     disabled.
// Quirks kept: the panel interface's win proc is detached (SetWinProc(nullptr)) and its user area cleared
// before the panel is sized; every script window is created as a child of the view's cGZWin (+0x18) and gets
// this view as a message filter; the compass window's four flags are set on the *gen* view while the alert
// border's image is attached to the child 0xea8cad14; the advisor popup tracker is stored in the +0x4d0 slot
// the header used to call the tool tip manager.
void cSC4View3DWin::AddGUI() {
    cIGZWin* parent = static_cast<cIGZWin*>(static_cast<cGZWin*>(this));    // this + 0x18
    cIGZWinMgr* mgr = GetWindowManager();
    const int viewW = GetW();
    const int viewH = GetH();
    const bool lowBar = host_ && host_->StartLowBar(viewW, viewH) != 0;   // port: the look "Modern", before the first window
    // guiWindows_ holds one reference per window (the original's vector of cRZAutoRefCount<cIGZWin>).
    auto ownWindow = [this](cIGZWin* window) {
        if (window) guiWindows_.push_back(window);
    };
    auto clearFocus = [this](cIGZWin* window) { if (host_ && window) host_->ClearAcceptFocusFlagRecursive(window); };
    auto alignSet = [this](const std::set<cIGZWin*>& windows) { if (host_) host_->AlignWindowSetToWindow(windows, nullptr); };
    auto childrenSet = [this](cIGZWin* window, std::set<cIGZWin*>& out) {
        if (host_) host_->GetWindowChildrenSet(window, out);
    };
    auto childrenNotInSet = [this](cIGZWin* window, const std::set<cIGZWin*>& excluded, std::set<cIGZWin*>& out) {
        if (host_) host_->GetWindowChildrenNotInSet(window, excluded, out);
    };
    // ---- 1. the toolbar panel
    {
        cGZPersistResourceKey key{0, kView3DGuiGroup, kPanelWindowInstance};
        if (host_) panelWindow_ = host_->CreateWindowFromScript(key, parent, kPanelWindowId);
    }
    if (panelWindow_) {
        void* gen = nullptr;
        if (panelWindow_->QueryInterface(kPanelWindowGenIid, &gen))
            panelInterface_ = static_cast<gz::cIGZWinGen*>(gen);
        panelWindow_->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));   // vslot 0x3a0
        if (panelInterface_) {
            panelInterface_->SetWinProc(nullptr);                       // vslot 0x38
            cRZRect empty;                                              // {0, 0, 0, 0}
            panelInterface_->SetUserArea(empty);                        // vslot 0x58
        }
        const int panelW = panelWindow_->GetW();
        (void)panelW;
        const int panelH = panelWindow_->GetH();
        int x = 5;
        if (static_cast<std::uint32_t>(viewH * 3) < static_cast<std::uint32_t>(viewW)) x = viewW / 3 + 5;
        if (lowBar) panelWindow_->GZWinMoveTo(0, viewH - panelH);
        else panelWindow_->GZWinMoveTo(x, (viewH + 0xb) - panelH);      // vslot 0x1c0
        panelWindow_->ShowWindow();                                     // vslot 0x228
        panelWindow_->SetFlag(kWinFlag800, false);                      // vslot 0x220
        clearFocus(panelWindow_);
    }
    // ---- 2. the GZCOM toolbar button (+0x290)
    if (host_) toolbarWindow_ = host_->CreateToolbarButton();
    if (toolbarWindow_) {
        void* buttonView = nullptr;
        if (toolbarWindow_->QueryInterface(gz::kGZIID_cIGZWinBtn, &buttonView)) {
            auto* button = static_cast<gz::cIGZWinBtn*>(buttonView);
            if (cIGZBuffer* skin = host_->LoadImageBuffer(kView3DImageType, kView3DImageGroup,
                                                          kToolbarButtonSkinInstance)) {
                // Magenta is the button skin's colour key: MakeFillColor(0xff, 0, 0xff) on the view's own
                // cGZWin (0x1007894f6), then the image's transparency (buffer vslot 0xc8).
                cIGZWin* viewWindow = static_cast<cIGZWin*>(static_cast<cGZWin*>(this));
                skin->SetTransparency(viewWindow->MakeFillColor(0xff, 0, 0xff));
                button->SetStyle(static_cast<int>(kToolbarButtonStyle), skin, nullptr);   // vslot 0x60
                skin->Release();
            }
            button->SetBtnFlag(kToolbarButtonFitToContent, true);       // vslot 0x28
            cIGZWin* buttonWindow = button->AsIGZWin();                 // vslot 0x18
            if (buttonWindow) buttonWindow->SetFlag(kWinFlag4, true);   // vslot 0x220
            if (host_) {
                cRZString tip;
                host_->LocalisedString(kToolbarButtonTipGroup, kToolbarButtonTipInstance, tip);
                button->SetTipText(tip);                                // vslot 0x118
            }
            // The button's notification target is the panel, its id 0x43, and it sits 0x1c above the view's
            // bottom edge at x = 0xc.
            buttonWindow->SetNotificationTarget(panelWindow_);          // vslot 0x2b0 (on the cIGZWin)
            buttonWindow->SetID(kToolbarButtonId);                      // vslot 0x200
            buttonWindow->GZWinMoveTo(0xc, viewH - 0x1c);               // vslot 0x1c0
            if (parent) parent->ChildAdd(buttonWindow);                 // vslot 0x70
            buttonWindow->HideWindow();                                 // vslot 0x230
            button->Release();                                          // the QueryInterface reference
        }
        clearFocus(toolbarWindow_);
    }
    // ---- 3. the five panel windows
    if (host_) panelUIWinProc_ = host_->CreatePanelUIWinProc();         // +0x448
    if (host_) newsTickerWinProc_ = host_->CreateNewsTickerWinProc();   // +0x450
    for (int i = 0; i < 5; ++i) {
        std::set<cIGZWin*> children;
        childrenSet(parent, children);
        cGZPersistResourceKey key{0, kView3DGuiGroup, kPanelScriptInstances[i]};
        cIGZWin* window = host_ ? host_->CreateWindowFromScript(key, parent, kPanelScriptIds[i]) : nullptr;
        if (!window) continue;
        ownWindow(window);                                              // the factory's reference becomes the vector's
        panelWindows_[i].push_back(window);                             // borrowed
        void* gen = nullptr;
        if (window->QueryInterface(kGZIID_cIGZWinGenView, &gen)) {
            panelAttach_[i] = static_cast<gz::cIGZWinGen*>(gen);
            panelAttach_[i]->SetWinProc(panelUIWinProc_);               // vslot 0x38
            cRZRect empty;
            panelAttach_[i]->SetUserArea(empty);                        // vslot 0x58
        }
        window->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));   // vslot 0x3a0
        clearFocus(window);
        if (i == 1) {
            // Panel 1's own child window procedure: the child found from the view, 0xe9889775.
            void* childGen = nullptr;
            if (parent->GetChildAsRecursive(kPanel1ChildId, kGZIID_cIGZWinGenView, &childGen)) {
                auto* child = static_cast<gz::cIGZWinGen*>(childGen);
                cIGZWin* childWindow = child->AsIGZWin();               // vslot 0x18
                if (childWindow) {
                    childWindow->AddRef();                              // the reference the vector keeps
                    ownWindow(childWindow);
                    panelWindows_[i].push_back(childWindow);
                    child->SetWinProc(panelUIWinProc_);
                    childWindow->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));
                    childWindow->SetFlag(kWinFlag800, true);
                    childWindow->SendToBack();                          // vslot 0xc0
                    childWindow->SetFlag(kWinFlag800, false);
                    clearFocus(childWindow);
                }
                child->Release();                                       // GetChildAsRecursive's reference
            }
        } else if (i == 2) {
            if (host_) mySimWinProc_ = host_->CreateMySimWinProc(panelAttach_[i]);   // +0x460
            if (mySimWinProc_) {
                mySimWinProc_->Init();
                if (panelAttach_[i]) panelAttach_[i]->SetWinProc(mySimWinProc_);
            }
            void* childGen = nullptr;
            if (parent->GetChildAsRecursive(kPanel2ChildId, kGZIID_cIGZWinGenView, &childGen)) {
                auto* child = static_cast<gz::cIGZWinGen*>(childGen);
                cIGZWin* childWindow = child->AsIGZWin();
                if (childWindow) {
                    childWindow->AddRef();                              // the reference the vector keeps
                    ownWindow(childWindow);
                    panelWindows_[i].push_back(childWindow);
                    child->SetWinProc(panelUIWinProc_);
                    childWindow->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(this));
                    childWindow->SetFlag(kWinFlag800, true);
                    childWindow->SendToBack();
                    childWindow->SetFlag(kWinFlag800, false);
                    clearFocus(childWindow);
                }
                child->Release();
            }
        } else if (i > 3) {
            // Quirk (0x100789a97): panel 4 gets its win proc attached a second time.
            if (panelAttach_[i]) panelAttach_[i]->SetWinProc(panelUIWinProc_);
        }
        std::set<cIGZWin*> added;
        childrenNotInSet(parent, children, added);
        alignSet(added);
        window->HideWindow();                                           // vslot 0x230
    }
    (void)mgr;
    // ---- 4. the three text controls
    if (panelWindow_) {
        void* text = nullptr;
        if (panelWindow_->GetChildAsRecursive(kDateTextId, kGZIID_cIGZWinText, &text))
            dateText_ = static_cast<gz::cIGZWinText*>(text);            // +0x4b8 (one reference)
    }
    if (parent) {
        void* text = nullptr;
        if (parent->GetChildAsRecursive(kBudgetTextId, kGZIID_cIGZWinText, &text))
            budgetText_ = static_cast<gz::cIGZWinText*>(text);          // +0x4c0
        text = nullptr;
        if (parent->GetChildAsRecursive(kPopulationTextId, kGZIID_cIGZWinText, &text))
            populationText_ = static_cast<gz::cIGZWinText*>(text);      // +0x4c8
    }
    // ---- 5. the news ticker
    if (host_) {
        std::set<cIGZWin*> children;
        childrenSet(parent, children);
        gz::cIGZWinGen* gen = nullptr;
        cGZPersistResourceKey key{0, kView3DGuiGroup, kNewsTickerScriptInstance};
        if (host_->CreateWindowFromScript(key, parent, kNewsTickerScriptId, kGZIID_cIGZWinGenView, (void**)&gen)) {
            if (newsTickerWinProc_) newsTickerWinProc_->Init(gen);
            cIGZWin* ticker = gen->AsIGZWin();
            if (ticker) {
                std::set<cIGZWin*> added;
                childrenNotInSet(parent, children, added);
                alignSet(added);
                ticker->HideWindow();
                ticker->AddRef();                                       // the reference the vector keeps
                ownWindow(ticker);
                panelWindows_[1].push_back(ticker);                     // +0x2c8
                panelWindows_[2].push_back(ticker);                     // +0x2e0
                if (cIGZWin* tickerParent = ticker->GetParentWin()) {
                    if (cIGZWin* control = tickerParent->GetChildWindowFromIDRecursive(kNewsTickerControlId)) {
                        control->HideWindow();
                        clearFocus(control);
                        control->AddRef();                              // the reference the vector keeps
                        ownWindow(control);
                    }
                }
            }
            gen->Release();                                             // CreateWindowFromScript's reference
        }
    }
    // ---- 6. the four panel windows to the front
    for (int i = 0; i < 4; ++i) {
        if (panelWindows_[i].empty()) continue;
        cIGZWin* window = panelWindows_[i][0];
        if (!window) continue;
        window->SetFlag(kWinFlag800, true);
        window->PullToFront();                                          // vslot 0xb8
        window->SetFlag(kWinFlag800, false);
    }
    // ---- 7. the map view, the town hall, the graphs and the building-select windows
    // The four "plain" script windows are created with iid 0x22ba0121 (cIGZWin), so the out pointer is the
    // window itself and the view keeps the reference the factory handed over.
    auto createScriptWindow = [&](std::uint32_t instance, std::uint32_t id, cIGZWin*& out) {
        if (!host_ || !parent) return;
        std::set<cIGZWin*> children;
        childrenSet(parent, children);
        if (out) { cIGZWin* old = out; out = nullptr; old->Release(); }
        void* created = nullptr;
        cGZPersistResourceKey key{0, kView3DGuiGroup, instance};
        if (host_->CreateWindowFromScript(key, parent, id, kGZIID_cIGZWin, &created))
            out = static_cast<cIGZWin*>(created);
        std::set<cIGZWin*> added;
        childrenNotInSet(parent, children, added);
        alignSet(added);
    };
    createScriptWindow(kMapViewScriptInstance, kMapViewScriptId, viewManagerSource_);       // +0x498
    if (viewManagerSource_) {
        viewManagerSource_->PullToFront();
        if (host_) host_->InitMapView(viewManagerSource_);               // cSC4WinMapView::InitWindow
        viewManagerSource_->HideWindow();
        clearFocus(viewManagerSource_);
    }
    createScriptWindow(kMayorPanelScriptInstance, kMayorPanelScriptId, window4b0_);         // +0x4b0
    if (window4b0_) {
        clearFocus(window4b0_);
        window4b0_->PullToFront();
        window4b0_->HideWindow();
    }
    createScriptWindow(kGraphsScriptInstance, kGraphsScriptId, window4a0_);                 // +0x4a0
    if (window4a0_) {
        window4a0_->PullToFront();
        window4a0_->HideWindow();
        clearFocus(window4a0_);
        if (host_) {
            IGraphsViewWindow* proc = host_->CreateGraphsViewWinProc(window4a0_);
            if (proc != graphsViewWinProc_) {
                IGraphsViewWindow* old = graphsViewWinProc_;
                graphsViewWinProc_ = proc;
                if (old) old->Release();
            }
            if (graphsViewWinProc_) graphsViewWinProc_->Init();
        }
    }
    createScriptWindow(kBuildingSelectScriptInstance, kBuildingSelectScriptId, window4a8_);  // +0x4a8
    if (window4a8_) {
        window4a8_->PullToFront();
        window4a8_->HideWindow();
        clearFocus(window4a8_);
        if (host_) {
            IBuildingSelectWindow* proc = host_->CreateBuildingSelectWinProc(window4a8_);
            if (proc != buildingSelectWinProc_) {
                IBuildingSelectWindow* old = buildingSelectWinProc_;
                buildingSelectWinProc_ = proc;
                if (old) old->Release();
            }
            if (buildingSelectWinProc_) buildingSelectWinProc_->Init();
        }
    }
    // ---- 8. the budget proc, the cursor-text box and the cost indicator
    if (host_) {
        budgetUIWinProc_ = host_->CreateBudgetUIWinProc();              // +0x468
        if (budgetUIWinProc_) budgetUIWinProc_->Init();
        if (cISC4WinCalloutBox* box = host_->CreateCalloutBox()) {       // +0x5d0
            if (cursorTextBox_) cursorTextBox_->Release();
            cursorTextBox_ = box;
            box->SetTextFontStyle(kCursorTextTextFont);                 // vslot 0x58
            box->SetTitleFontStyle(kCursorTextTitleFont);               // vslot 0x50
            if (cIGZWin* boxWindow = box->AsIGZWin()) boxWindow->HideWindow();   // vslot 0x230 on +8
            if (cIGZBuffer* background = host_->LoadImageBuffer(kView3DImageType, kView3DImageGroup,
                                                                kCursorTextBoxImageInstance)) {
                box->SetBackgroundImage(background, -1, -1);            // vslot 0x20
                background->Release();
            }
            if (cIGZBuffer* icon = host_->LoadImageBuffer(kView3DImageType, kView3DImageGroup,
                                                          kCursorTextIconInstance)) {
                if (cursorTextIcon_ != icon) {
                    icon->AddRef();
                    if (cursorTextIcon_) cursorTextIcon_->Release();
                    cursorTextIcon_ = icon;                             // +0x5f0
                }
                icon->Release();
            }
            if (cIGZWin* boxWindow = box->AsIGZWin()) parent->ChildAdd(boxWindow);   // vslot 0x70
        }
        // The cost indicator's text window (+0x5c8) and its backing buffer (+0x5c0).
        if (gz::cIGZWinBMP* bmp = host_->CreateWinBMP()) {
            if (costIndicatorText_) costIndicatorText_->Release();
            costIndicatorText_ = bmp;
            bmp->SetWinBMPFlag(6, true);                                // vslot 0x58
            if (cIGZWin* bmpWindow = bmp->AsIGZWin()) {
                bmpWindow->SetFlag(kWinIgnoreCursor, true);             // 0x200000
                bmpWindow->SetFlag(kWinFlag4, true);
                bmpWindow->HideWindow();
            }
            if (cIGZBuffer* buffer = host_->CreateImageBuffer()) {
                if (costIndicatorBuffer_) costIndicatorBuffer_->Release();
                costIndicatorBuffer_ = buffer;
                buffer->Init(kCostIndicatorBufferW, kCostIndicatorBufferH,
                             cGZBufferColorType{static_cast<std::int32_t>(kCostIndicatorColorType)});
                const cRZRect* area = buffer->GetBufferArea();          // vslot 0x68
                bmp->SetBMP(buffer);                                    // vslot 0x20
                if (area) {
                    cRZRect image{0, 0, area->right - area->left, area->bottom - area->top};
                    bmp->SetImageArea(image);                           // vslot 0x40
                }
                // +0x5c0 keeps the creator's reference (the original's cRZAutoRefCount out-parameter); the bitmap holds its own
            }
            if (cIGZWin* bmpWindow = bmp->AsIGZWin()) parent->ChildAdd(bmpWindow);
        }
        // ---- the advisor popup queue (+0x4d0)
        advisorPopups_ = host_->CreateAdvisorPopupTracker();
        if (advisorPopups_) advisorPopups_->Init();
        // ---- the compass window and its win proc
        if (cIGZWin* compass = host_->CreateCompassWindow()) {
            if (cIGZWin* compassView = compass) {
                const cRZRect& viewArea = GetArea();
                compassView->SetArea(0, 0, viewArea.right - viewArea.left, viewArea.bottom - viewArea.top);
                compassView->SetID(kCompassWindowId);
                compassView->SetFlag(kWinPrivateBuffer, false);         // 0x10000
                compassView->SetFlag(kWinIgnoreCursor, true);
                compassView->SetFlag(kWinFlag4, true);
                if (parent) parent->ChildAdd(compassView);
            }
            compass->Release();
        }
        {
            void* compassGen = nullptr;
            if (parent && parent->GetChildAsRecursive(kCompassChildId, kGZIID_cIGZWinGenView, &compassGen)) {
                auto* gen = static_cast<gz::cIGZWinGen*>(compassGen);
                host_->AttachCompassWinProc(gen);
                gen->Release();
            }
        }
    }
    // ---- 9. the empty-city start state
    if (host_ && !host_->CanInvokeZoningTool()) {
        currentPanel_ = 0;
        ShowPanel(0);
        if (panelWindow_) {
            nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelNewCityButtonId, false);
            nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelMayorButtonId, false);
        }
    }
}

// ShowPanel (0x10078ac02): show every window of panel `panel`, then run the panel's own
// open/close steps, and hide the news ticker unless one of the three sub-panels is up.
void cSC4View3DWin::ShowPanel(std::uint32_t panel) {
    for (cIGZWin* window : panelWindows_[panel < 5 ? panel : 0]) {
        if (window) window->SetFlag(kWinVisible, true);                 // vslot 0x220
    }
    switch (panel) {
        case 1:
            panelShown_[1] = false;                                     // the word store at 0x441 clears +0x441 / +0x442
            panelShown_[2] = false;
            ShowMayorSubPanel(mayorSubPanel_);                          // +0x52c
            panelShown_[0] = true;                                      // +0x440
            break;
        case 2: {
            if (host_) {
                if (IAdvisorWindow* advisor = host_->AdvisorWindow()) {
                    advisor->HideAdvisorWindow();                       // vslot 0xe0
                    advisor->Release();
                }
            }
            panelShown_[0] = false;
            panelShown_[2] = false;
            if (mySimWinProc_) mySimWinProc_->Show();                   // @ 0x10031b54a
            panelShown_[1] = true;
            break;
        }
        case 4:
            panelShown_[2] = true;                                      // falls through
            [[fallthrough]];
        case 0:
            if (mySimWinProc_) {
                mySimWinProc_->Hide();                                  // @ 0x10031b4d8
                panelShown_[1] = false;
            }
            panelShown_[0] = false;
            break;
        default:
            break;
    }
    if (!panelShown_[1] && !panelShown_[0] && !panelShown_[2]) {
        if (newsTickerWinProc_) newsTickerWinProc_->HideTicker();       // vslot 0x40
    }
}

// HandleAdviceLinkMessage (Mac i386 0x0051e5f0; scratch/s51/ghidra/advlink.c): the window links of advice pages
// (game.window_graph / window_budget / window_map post these to the view). Only while the mayor-mode button exists:
// it is turned on, then
//   0x6a720993  the graphs sub-panel, showing graph type data1;
//   0xea5bdfbc  a balance-sheet button: data1 0x4a5bdfb8 / 0xca5bdfb0 open the budget panel first and press
//               0xaa3ac40e / 0xaa3ac40f, any other data1 is pressed as is (a command posted to the balance sheet);
//   0x6a5bdfcd  the map-view sub-panel, then its buttons 0x4a32ca92 and data1 are pressed (DoMessage on the map view).
void cSC4View3DWin::HandleAdviceLinkMessage(cGZMessage& message) {
    void* raw = nullptr;
    if (!panelWindow_ || !panelWindow_->GetChildAsRecursive(0xc988bc79u, gz::kGZIID_cIGZWinBtn, &raw) || !raw) return;
    auto* mayor = static_cast<gz::cIGZWinBtn*>(raw);
    mayor->SetBtnFlag(gz::kBtnOn, true);
    const std::uint32_t data1 = static_cast<std::uint32_t>(message.param1);
    if (message.type == kMsgViewAdviceLink2) {                          // 0x6a720993: a graph
        ShowMayorSubPanel(0x15200002u);
        if (graphsViewWinProc_) graphsViewWinProc_->ShowGraphType(data1);
    } else if (message.type == kMsgViewAdviceLink) {                   // 0xea5bdfbc: a balance-sheet button
        cIGZWin* sheet = budgetUIWinProc_ ? budgetUIWinProc_->BalanceSheetWindow() : nullptr;
        if (sheet) sheet->AddRef();
        std::uint32_t button = data1;
        if (data1 == 0x4a5bdfb8u) {
            ShowMayorSubPanel(0x41u);
            button = 0xaa3ac40eu;
        } else if (data1 == 0xca5bdfb0u) {
            ShowMayorSubPanel(0x41u);
            button = 0xaa3ac40fu;
        }
        if (sheet) {
            cGZMessage command{kGZMsgCommand, gz::kWinCommandSender, button, 0};
            PostMsg(sheet, command);                                    // cIGZWin vslot [146]
            sheet->Release();
        }
    } else if (message.type == kMsgViewAdviceLink3) {                  // 0x6a5bdfcd: a map view
        ShowMayorSubPanel(0x99887755u);
        if (viewManagerSource_) {
            cGZMessage command{kGZMsgCommand, gz::kWinCommandSender, 0x4a32ca92u, 0};
            viewManagerSource_->DoMessage(command);
            command.param2 = data1;
            viewManagerSource_->DoMessage(command);
        }
    }
    mayor->Release();
}

// Port (built-in mod "simthread"): the script runs with the city, its window is the main thread's: heard in that one's next frame, without the city (a
// tool goes on through the tools' queue, as the menu's), and after a save that waits for the link.
void cSC4View3DWin::HearLink(cGZMessage message) {
    platform::ToolReplyQueue().Make([this, message]() mutable {
        if (message.type == kMsgViewCommand && message.param1 == gz::kBtnCmdActivated) SendViewButtonCommand(AsIGZWin(), static_cast<std::uint32_t>(message.param2));   // game.tool_button
        else DoMessage(message);
    }, true);
}

// HidePanel (0x10078aade): disconnect the current secondary menu, hide every window of the panel that is not
// flagged 0x1000, then run the panel's close step and hide the ticker when no sub-panel is left.
void cSC4View3DWin::HidePanel(std::uint32_t panel) {
    CloseSecondaryMenu();                                               // vslot 0x1d8
    for (cIGZWin* window : panelWindows_[panel < 5 ? panel : 0]) {
        if (!window) continue;
        if (!window->GetFlag(0x1000)) window->SetFlag(kWinVisible, false);   // vslot 0x218 / 0x220
    }
    if (panel == 1) {
        ShowMayorSubPanel(0);
        panelShown_[0] = false;
    } else if (panel == 4) {
        panelShown_[2] = false;
    } else if (panel == 2) {
        if (mySimWinProc_) mySimWinProc_->Hide();
        panelShown_[1] = false;
    }
    if (!panelShown_[1] && !panelShown_[0] && !panelShown_[2]) {
        if (newsTickerWinProc_) newsTickerWinProc_->HideTicker();
    }
}

// ShowMayorSubPanel (0x10078ad68): open / close the mayor's sub-panels. Only the panel `panel` is shown; the
// others (the advisor window, the budget, the map view, the graphs, the town hall, the building select panel)
// are hidden, and the function remembers the last panel in +0x52c / +0x530. Quirk: the state word is only
// written when the panel changes, and panel 0 is a no-op while a sub-panel state is pending.
void cSC4View3DWin::ShowMayorSubPanel(std::uint32_t panel) {
    bool allHidden = true;
    if (mayorSubPanelState_ == 0) {
        if (host_) {
            if (IAdvisorWindow* advisor = host_->AdvisorWindow()) {
                if (panel == 0x49edf9b7u) {
                    advisor->ShowAdvisorWindow();                       // vslot 0xd8
                    panelShown_[0] = true;
                } else if (advisor->IsAdvisorWindowVisible()) {          // vslot 0xe8
                    advisor->HideAdvisorWindow();                        // vslot 0xe0
                    allHidden = false;
                }
                advisor->Release();
            }
        }
        if (budgetUIWinProc_) {
            if (panel == 0x41u) budgetUIWinProc_->ShowWindow();          // vslot 0x38
            else if (budgetUIWinProc_->IsVisible()) {                    // vslot 0x50
                budgetUIWinProc_->HideWindow();                          // vslot 0x40
                allHidden = false;
            }
        }
        if (viewManagerSource_) {                                        // +0x498
            if (panel == 0x99887755u) viewManagerSource_->ShowWindow();  // vslot 0x228
            else { viewManagerSource_->HideWindow(); allHidden = false; }
        }
        if (graphsViewWinProc_) {                                        // +0x488
            if (panel == 0x15200002u) graphsViewWinProc_->ShowWindow();
            else if (graphsViewWinProc_->IsVisible()) { graphsViewWinProc_->HideWindow(); allHidden = false; }
        }
        if (window4b0_) {                                                // +0x4b0
            if (panel == 0x15200003u) window4b0_->ShowWindow();
            else { window4b0_->HideWindow(); allHidden = false; }
        }
        if (buildingSelectWinProc_) {                                    // +0x490
            if (panel == 0xabc54125u) buildingSelectWinProc_->ShowWindow();
            else if (buildingSelectWinProc_->IsVisible()) { buildingSelectWinProc_->HideWindow(); allHidden = false; }
        } else {
            goto stateCheck;                                            // 0x10078aed6 -> 0x10078ad85
        }
    }
    mayorSubPanel_ = panel;
    mayorSubPanelState_ = 0;
    return;
stateCheck:
    if (panel == 0) {
        if (allHidden) mayorSubPanelState_ = 1;
        return;
    }
    mayorSubPanel_ = panel;
    mayorSubPanelState_ = 0;
}

// UpdateSpeedButtons (0x100787896): the three simulation-speed buttons of the toolbar follow the simulator's
// current speed (vslot 0xd8) and its paused flag (vslot 0x78); the pressed button's image area is cut in half
// (the top half when running, the bottom half when paused).
void cSC4View3DWin::UpdateSpeedButtons() {
    int speed = 0;
    bool paused = true;
    if (simulatorToPause_) {
        speed = simulatorToPause_->Speed();                             // vslot 0xd8
        paused = simulatorToPause_->IsPaused();                         // vslot 0x78
    }
    if (!panelWindow_) return;
    for (int i = 0; i < 3; ++i) {
        void* view = nullptr;
        if (!panelWindow_->GetChildAs(kSpeedButtonIds[i], gz::kGZIID_cIGZWinBtn, &view)) continue;
        auto* button = static_cast<gz::cIGZWinBtn*>(view);
        button->SetBtnFlag(gz::kBtnOn, speed == kSpeedButtonModes[i]);   // vslot 0x28
        cRZRect area;
        cIGZBuffer* image = nullptr;
        button->GetImageArea(area);                                     // vslot 0x80
        button->GetBuffer(image);                                       // vslot 0x90 (borrowed: the original releases only the button)
        if (!image) { button->Release(); continue; }
        const int half = static_cast<int>(image->Height()) >> 1;        // vslot 0x60
        const int offset = paused ? half : 0;
        if (area.top != offset || area.bottom != half + offset) {
            cRZRect image2{0, offset, static_cast<int>(image->Width()), half + offset};   // vslot 0x58
            const int style = button->GetStyle();                       // vslot 0x58
            button->SetStyle(style, image, &image2);                    // vslot 0x60
        }
        button->Release();
    }
}

// A part of the message handler (0x100785a5e): the pause button follows the simulator (SetBtnFlag 1, and a flash while paused), then the
// speed buttons and the border.
void cSC4View3DWin::ShowSpeedAndPause() {
    if (simulatorToPause_ && panelWindow_) {
        void* raw = nullptr;
        if (panelWindow_->GetChildAs(0xc998bb81u, gz::kGZIID_cIGZWinBtn, &raw) && raw) {
            auto* button = static_cast<gz::cIGZWinBtn*>(raw);
            const bool paused = simulatorToPause_->IsPaused();
            button->SetBtnFlag(1, paused);
            button->Flash(paused ? 0xfffffff0u : 0u, 1000);
            button->Release();
        }
    }
    UpdateSpeedButtons();
    UpdateAlertBorder();
}

// UpdateAlertBorder (0x100787a1c): the compass window's alert border shows one of three images - the disaster
// layer (0x14315e60), the city situation manager (0x14315e62) or the simulator being paused (0x14315e61) - in
// that order, and no image at all when none applies.
void cSC4View3DWin::UpdateAlertBorder() {
    void* view = nullptr;
    if (!AsIGZWin()->GetChildAsRecursive(kCompassWindowId, kGZIID_cISC4WinAlertBorder, &view)) return;
    auto* border = static_cast<cISC4WinAlertBorder*>(view);
    std::uint32_t image = 0;
    if (host_) {
        if (host_->DisasterAlertActive()) image = kAlertImageDisaster;          // spCity 0x240 -> 0x50
        else if (host_->SituationAlertActive()) image = kAlertImageSituation;   // spCity 0x188 -> 0x30
        else if (host_->SimulatorPaused()) image = kAlertImagePaused;             // spSimulator 0x78 IsPaused
    }
    if (image) {
        if (cIGZBuffer* buffer = host_->LoadImageBuffer(kView3DImageType, kView3DImageGroup, image)) {
            border->SetImage(buffer);                                           // vslot 0x20
            buffer->Release();
        }
    } else {
        border->SetImage(nullptr);
    }
    border->Release();
}

// MinimizeUI (0x100792b4e): hide (or show) the toolbar, the panel that is open, the ticker, the secondary menu,
// the town-hall window and the view's own compass child, and record the state in the compass flag.
void cSC4View3DWin::MinimizeUI(bool minimize) {
    if (!panelWindow_) return;
    const bool visible = panelWindow_->IsVisible();                     // vslot 0x238
    bool showCompass = false;
    if (minimize) {
        if (!visible) return;
        panelWindow_->HideWindow();                                     // vslot 0x230
        gz::g_lowBarShown = 0;                                          // port
        if (currentPanel_ != -1) HidePanel(static_cast<std::uint32_t>(currentPanel_));
        if (newsTickerWinProc_) newsTickerWinProc_->HideTicker();
        CloseSecondaryMenu();                                           // vslot 0x1d8
        if (window470_) window470_->HideWindow();
        if (toolbarWindow_) toolbarWindow_->ShowWindow();               // vslot 0x228
        showCompass = false;
    } else {
        if (visible) return;
        panelWindow_->ShowWindow();
        gz::g_lowBarShown = gz::g_lowBar.load();                        // port
        if (currentPanel_ != -1) ShowPanel(static_cast<std::uint32_t>(currentPanel_));
        if (window470_) window470_->ShowWindow();
        if (panelShown_[1] || panelShown_[0] || panelShown_[2]) {
            if (newsTickerWinProc_) newsTickerWinProc_->ShowTicker();   // vslot 0x38
        }
        if (toolbarWindow_) toolbarWindow_->HideWindow();
        showCompass = true;
    }
    nsGZWinUtils::SetWindowVisible(AsIGZWin(), kCompassChildId, showCompass, false);
}

// DoCityObliterated (0x100786fbe): the city is gone, so the obliterate button is disabled, the budget panel
// closes and the obliterate toggle comes up.
void cSC4View3DWin::DoCityObliterated() {
    if (panelWindow_) {
        nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelObliterateButtonId, false);
        if (currentPanel_ == kPanelBudgetIndex) HidePanel(kPanelBudgetIndex);
        nsGZWinUtils::SetButtonToggleState(panelWindow_, kPanelObliterateToggleId, false);
    }
}

void cSC4View3DWin::UpdateZoomButtons() {                                   // 0x1007872e8
    if (!panelWindow_) return;
    nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelZoomInButtonId, CanZoomIn());     // vslot 0x60
    nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelZoomOutButtonId, CanZoomOut());   // vslot 0x68
}

void cSC4View3DWin::DoCityEstablished() {                                   // 0x100786f3e
    if (panelWindow_) {
        nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelNewCityButtonId, true);
        nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelMayorButtonId, true);
        nsGZWinUtils::SetWindowEnabled(panelWindow_, kPanelObliterateButtonId, true);
    }
    // The original only drops the tool that is active when the city is established (vslot 0xc0 / 0xd0).
    if (GetCurrentViewInputControl()) RemoveCurrentViewInputControl(false);
    UpdateBudget();
    UpdateCityName();
}

void cSC4View3DWin::UpdateCityName() {                                      // 0x10078700a
    cRZString name;
    if (host_) host_->GetCityName(name);                     // SL::spCity vslot 0x60
    if (panelWindow_) nsGZWinUtils::SetWindowCaption(panelWindow_, kPanelCityNameId, name);
}

// Of UpdateSimulationClock: the year since the simulation started (wrapped to four digits).
int cSC4View3DWin::ClockYear(int year, int startYear) {
    int clamp = startYear - 1 - year;
    if (clamp < -10001) clamp = -10001;
    return static_cast<int>(static_cast<unsigned>(year + 10000 + clamp - startYear) / 10000u) * -10000 + (year - startYear);
}

void cSC4View3DWin::UpdateSimulationClock() {                               // 0x100787e12
    if (!dateText_ || !host_) return;
    int day = 0, month = 0, year = 0, startYear = 0;
    const bool ok = host_->SimulationDate(day, month, year, startYear);
    if (!ok) return;
    cRZString text;
    host_->FormatDate(day, month, ClockYear(year, startYear), text);
    dateText_->SetCaption(text);                             // vslot 0x20
}

void cSC4View3DWin::UpdateDayNightButtons() {                               // 0x10078aa58
    ShowDayNightMode(host_ ? host_->VisualTimeMode() : 0);   // SL::sp24HourClock vslot 0x30: 0 real, 1 noon, 2 midnight
}

void cSC4View3DWin::ShowDayNightMode(int mode) {
    if (!secondaryMenu_) return;
    nsGZWinUtils::SetButtonToggleState(secondaryMenu_, kPanelRealTimeButtonId, mode == 0);
    for (int i = 0; i < 2; ++i)
        nsGZWinUtils::SetButtonToggleState(secondaryMenu_, kPanelVisualModeButtonIds[i],
                                           mode == kPanelVisualModeButtonModes[i]);
}

void cSC4View3DWin::UpdatePopulation() {                                    // 0x100787fb6
    if (!populationText_) return;
    const std::int64_t population = host_ ? host_->CityPopulation() : 0;   // SL::spResidentialSim vslot 0x80
    cRZString text;
    if (host_) host_->FormatNumber(population, text);        // RZ::LM() string 0 -> vslot 0x90
    populationText_->SetCaption(text);                       // vslot 0x20
}

void cSC4View3DWin::UpdateBudget() {                                        // 0x1007887bc
    if (budgetText_) {
        if (!host_ || !host_->CityExists()) return;          // the original returns when SL::spCity is null
        const std::int64_t funds = host_->CityFunds();      // SL::spCity vslot 0x1a0 -> vslot 0x30
        cRZString money;
        host_->MakeMoneyString(funds, money);               // SC4MakeMoneyString @ 0x1000392b0
        budgetText_->SetCaption(money);                     // vslot 0x20
        // Red when the treasury is negative, blue-grey otherwise (0x77,0,0 / 0x44,0x55,0x66).
        budgetText_->SetTextColor(gz::cIGZWinText::kColorText,
                                  funds < 0 ? host_->MakeNativeColor(0x77, 0, 0)
                                            : host_->MakeNativeColor(0x44, 0x55, 0x66));
        // An affordable cost indicator is re-rendered against the new treasury (vslot 0x150).
        if (costState_ == 1 && costColorState_ == 1) SetCostIndicator(costValue_);
    }
    if (budgetUIWinProc_ && host_ && host_->BudgetDialogOpen(budgetUIWinProc_))
        host_->RefreshBudgetDialog(budgetUIWinProc_);
}

// The "RenderProp" / "Render Properties" cheat's single property setter (0x10079064e). The name is looked up
// in the bool, int and float tables in that order; a bool with an empty value is toggled, and every accepted
// property posts 0xc9f775bb so the renderer picks the change up. Returns false when no table knows the name.
bool cSC4View3DWin::SetRenderProperties(const cIGZString& name, const cIGZString& value) {
    if (!host_) return false;
    cSC4RenderProperties* properties = host_->GlobalRenderProperties();   // SL::spRenderProperties
    if (!properties) return false;
    const char* key = name.ToChar();
    const std::string text = value.ToChar();
    std::uint32_t index = properties->BoolPropertyIDFromName(key);        // vslot 0x60
    if (static_cast<std::int32_t>(index) >= 0) {
        if (!text.empty()) properties->SetBoolValue(index, nSCRes::ParseBool(text));      // vslot 0x48
        else properties->SetBoolValue(index, !properties->BoolValue(index));              // vslot 0x30
    } else if (static_cast<std::int32_t>(index = properties->IntPropertyIDFromName(key)) >= 0) {   // vslot 0x68
        properties->SetIntValue(index, nSCRes::ParseInt(text));                          // vslot 0x50
    } else if (static_cast<std::int32_t>(index = properties->FloatPropertyIDFromName(key)) >= 0) { // vslot 0x70
        properties->SetFloatValue(index, nSCRes::ParseFloat(text));                      // vslot 0x58
    } else {
        return false;
    }
    host_->PostGameMessage(kMsgRenderPropertiesChanged);
    return true;
}

// The scroll tunables of exemplar {0x6534284a, 0x690f693f, 0xe90f6c84} (the stop factor, whether the stop scales with the
// speed, the edge and keyboard scroll speeds), then every [Render Properties] entry of the application's ini and every
// -RenderProp:name,value (or "name value") switch, each switch erased from a copy of the command line once applied.
void cSC4View3DWin::ReadTunableValues() {
    if (!host_) return;
    host_->ReadExemplarProperties(cGZPersistResourceKey{0x6534284a, 0x690f693f, 0xe90f6c84}, [this](const cISCPropertyHolder* holder) {
        cSCPropertyHelp::GetPropertyValue(holder, 0x4975dd20, scrollStopFactor_);
        cSCPropertyHelp::GetPropertyValue(holder, 0x4975dd25, scrollStopScaled_);
        cSCPropertyHelp::GetPropertyValue(holder, 0x49e5522f, edgeScrollSpeed_);
        cSCPropertyHelp::GetPropertyValue(holder, 0xa9e581fb, keyboardScrollSpeed_);
    });
    cRZString path;
    host_->AppIniFilePath(path);
    cRZIniFile ini(path);
    ini.EnumEntries(cRZString("Render Properties"), SetRenderPropertiesStatic, this);
    cIGZCmdLine* original = host_->CommandLine();
    if (!original) return;
    cRZCmdLine commandLine(*original);
    const cRZString name("RenderProp");
    cRZString value;
    while (commandLine.IsSwitchPresent(name, value, true)) {
        cRZString parts[2];
        unsigned count = 2;
        bool ok = RZParseDelimitedText(value.ToChar(), value.Strlen(), ',', parts, count) && count == 2;
        if (!ok) {
            count = 2;
            ok = RZParseDelimitedText(value.ToChar(), value.Strlen(), ' ', parts, count) && count == 2;
        }
        if (ok) SetRenderProperties(parts[0], parts[1]);
        for (int i = 0; i < commandLine.argc(); ++i) {
            if (commandLine[i].FindChars(name.ToChar(), 0, false) == 1) {   // "-RenderProp...": the name right after the dash
                commandLine.EraseArgument(i);
                break;
            }
        }
    }
}

void cSC4View3DWin::SetRenderPropertiesStatic(const cRZString& name, const cRZString& value, void* context) {
    // cRZIniFile::EnumEntries callback with the view as its context (0x100792b3a).
    if (auto* view = static_cast<cSC4View3DWin*>(context)) view->SetRenderProperties(name, value);
}

// The whole GUI teardown (0x100780eaa, 1404 bytes): the toolbar panel and the GZCOM button are destroyed
// through the window manager and shut down, the guiWindows_ vector removes this view's message filter from
// every window, destroys and shuts it down, and then releases its references in reverse; the five panel
// interface references and the four window procedures get their Shutdown / Release; the three text controls,
// the cursor-text box, the cost-indicator buffer / window and the cursor icon are released; and the advisor
// popup queue (the +0x4d0 object, APT-6) is shut down and released last.
void cSC4View3DWin::RemoveGUI() {
    cIGZWinMgr* mgr = GetWindowManager();
    auto destroyWindow = [mgr](cIGZWin*& window) {
        if (!window) return;
        cIGZWin* released = window;
        window = nullptr;
        if (mgr) mgr->DestroyWindow(released);
        released->Shutdown();
        released->Release();
    };
    destroyWindow(panelWindow_);                                            // +0x280
    if (panelInterface_) { panelInterface_->Release(); panelInterface_ = nullptr; }   // +0x288
    destroyWindow(toolbarWindow_);                                          // +0x290
    for (cIGZWin* window : guiWindows_) {                                   // +0x298
        if (!window) continue;
        window->RemoveMessageFilter(static_cast<cIGZWinMessageFilter*>(this));   // vslot 0x3a8
        if (mgr) mgr->DestroyWindow(window);
        window->Shutdown();                                                 // vslot 0x28
    }
    for (auto it = guiWindows_.rbegin(); it != guiWindows_.rend(); ++it) {
        if (*it) (*it)->Release();                                          // the vector's own references
    }
    guiWindows_.clear();
    gz::g_lowBar = gz::g_lowBarShown = 0;   // port: the region has none
    for (gz::cIGZWinGen*& attach : panelAttach_) {                           // +0x328..+0x350
        if (attach) { attach->Release(); attach = nullptr; }
    }
    if (newsTickerWinProc_) {                                               // +0x450
        if (host_) host_->ShutdownNewsTickerWinProc(newsTickerWinProc_);
        newsTickerWinProc_->Release();
        newsTickerWinProc_ = nullptr;
    }
    if (mySimWinProc_) {                                                    // +0x460
        if (host_) host_->ShutdownMySimWinProc(mySimWinProc_);
        mySimWinProc_->Release();
        mySimWinProc_ = nullptr;
    }
    if (panelUIWinProc_) { panelUIWinProc_->Release(); panelUIWinProc_ = nullptr; }   // +0x448
    if (window470_) { window470_->Shutdown(); window470_->Release(); window470_ = nullptr; }   // +0x470
    if (window478_) { window478_->Release(); window478_ = nullptr; }        // +0x478
    destroyWindow(window4b0_);                                              // +0x4b0
    destroyWindow(viewManagerSource_);                                      // +0x498
    destroyWindow(window4a0_);                                              // +0x4a0
    destroyWindow(window4a8_);                                              // +0x4a8
    if (graphsViewWinProc_) {                                               // +0x488
        if (host_) host_->ShutdownGraphsViewWinProc(graphsViewWinProc_);
        IGraphsViewWindow* proc = graphsViewWinProc_;
        graphsViewWinProc_ = nullptr;
        proc->Release();
    }
    if (buildingSelectWinProc_) {                                           // +0x490
        if (host_) host_->ShutdownBuildingSelectWinProc(buildingSelectWinProc_);
        IBuildingSelectWindow* proc = buildingSelectWinProc_;
        buildingSelectWinProc_ = nullptr;
        proc->Release();
    }
    if (budgetUIWinProc_) {                                                 // +0x468
        if (host_) host_->ShutdownBudgetUIWinProc(budgetUIWinProc_);
        budgetUIWinProc_->Release();
        budgetUIWinProc_ = nullptr;
    }
    for (gz::cIGZWinText** text : {&dateText_, &budgetText_, &populationText_}) {   // +0x4b8 / +0x4c0 / +0x4c8
        if (!*text) continue;
        cIGZWin* window = (*text)->AsIGZWin();                              // vslot 0x18
        if (window) {
            if (mgr) mgr->DestroyWindow(window);
            window->Shutdown();                                             // vslot 0x28 on the cIGZWin
        }
        gz::cIGZWinText* released = *text;
        *text = nullptr;
        released->Release();
    }
    if (cursorTextBox_) {                                                   // +0x5d0
        if (cIGZWin* boxWindow = cursorTextBox_->AsIGZWin()) ChildDelete(boxWindow);   // vslot 0x80
        cISC4WinCalloutBox* box = cursorTextBox_;
        cursorTextBox_ = nullptr;
        box->Release();
    }
    if (costIndicatorBuffer_) { costIndicatorBuffer_->Release(); costIndicatorBuffer_ = nullptr; }   // +0x5c0
    if (costIndicatorText_) { costIndicatorText_->Release(); costIndicatorText_ = nullptr; }         // +0x5c8
    cursorText_.clear();                                                    // +0x5d8
    if (cursorTextIcon_) { cursorTextIcon_->Release(); cursorTextIcon_ = nullptr; }                  // +0x5f0
    if (advisorPopups_) {                                                   // +0x4d0
        advisorPopups_->Shutdown();
        advisorPopups_->Release();
        advisorPopups_ = nullptr;
    }
}

// The panel commands (0x10078af10 DoMessage(cIGZWin*, cGZMessage&), 206 bytes): the tutorial system filters the
// message, a command from the button sender 0x287259f6 goes to HandleButtonActivated, a command from
// 0x287259f7 is the same button's "changed" notification (handled here), and the parent receives nothing else.
bool cSC4View3DWin::DoMessage(cIGZWin* window, cGZMessage& message) {
    if (host_ && !host_->FilterUiCommandMessage(message)) return true;
    if (window && window->GetFlag(0x1000)) return false;
    if (message.type == 0x12) return true;                              // the size-limit notification
    if (message.type != kGZMsgCommand) return false;
    if (message.param1 == 0x287259f7u) {
        // The button changed its state: the four panel toggles open or close their panel, the rest is ignored.
        switch (message.param2) {
            case 0x2988bc85u: DoPanelCommandGUI(0x6a935c34u); break;
            case 0x4988bc6au: DoPanelCommandGUI(0x6a935ca8u); break;
            case 0xc988bc79u: DoPanelCommandGUI(0x6a935ca4u); break;
            case 0x8988bc94u: DoPanelCommandGUI(0x6a935cabu); break;
            default: break;
        }
        return true;
    }
    if (message.param1 == 0x287259f6u) HandleButtonActivated(window, message);
    return true;
}

// DoPanelCommandGUI (0x10078c2dc, 837 bytes): the four panel toggles. The "establish city" dialog
// (cSC4View3DWin::DoEstablishCityDialog, 0x10078ff30) is the host's (ShowEstablishCityDialog).
void cSC4View3DWin::DoPanelCommandGUI(std::uint32_t command) {
    // The panel's own toggle button (GetChildAsRecursive(id, cIGZWinBtn); the caller releases it).
    auto panelButton = [this](std::uint32_t id) -> gz::cIGZWinBtn* {
        void* view = nullptr;
        if (!panelWindow_ || !panelWindow_->GetChildAsRecursive(id, gz::kGZIID_cIGZWinBtn, &view)) return nullptr;
        return static_cast<gz::cIGZWinBtn*>(view);
    };
    auto buttonState = [&panelButton](std::uint32_t id) {
        gz::cIGZWinBtn* button = panelButton(id);
        if (!button) return false;
        const bool on = button->GetBtnFlag(gz::kBtnOn);
        button->Release();
        return on;
    };
    bool toggle = false;
    std::uint32_t panel = 0;
    switch (command) {
        case 0x6a935c34u: {                                             // the mayor / panel-0 button
            toggle = buttonState(0x2988bc85u);
            // Quirk (0x10078c3b8): shift + control + alt *and* the byte at +0x1c9 open panel 0, otherwise the
            // panel the city allows (4 = the disappearance panel when zoning is allowed, else 0).
            const bool alt = host_ && host_->IsKeyDownNow(0x10) && host_->IsKeyDownNow(0x11) &&
                             host_->IsKeyDownNow(0x12) && (unknown1c8_ >> 8) != 0;
            if (alt || (host_ && host_->MayorModeTerraforming())) panel = 0;
            else panel = (host_ && host_->CanInvokeZoningTool()) ? 4u : 0u;
            break;
        }
        case 0x6a935ca4u:                                               // the "new city" button (panel 1)
            toggle = buttonState(0xc988bc79u);
            panel = 1;
            // Turning mayor mode on in a city not yet established asks for its names first (0x10078c4a0).
            if (toggle && host_ && !host_->CanInvokeZoningTool() && !host_->ShowEstablishCityDialog()) {
                // The dialog was refused: the button's toggle is put back and nothing opens (0x10078c4b6).
                if (gz::cIGZWinBtn* button = panelButton(0xc988bc79u)) {
                    button->SetBtnFlag(gz::kBtnOn, false);
                    button->Release();
                }
                return;
            }
            break;
        case 0x6a935ca8u:                                               // panel 2
            toggle = buttonState(0x4988bc6au);
            panel = 2;
            break;
        case 0x6a935cabu:                                               // panel 3
            toggle = buttonState(0x8988bc94u);
            panel = 3;
            break;
        default:
            return;
    }
    CloseSecondaryMenu();                                               // vslot 0x1d8
    CloseSearch();
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "panel command %08x: panel %u, %s\n", command, panel, toggle ? "show" : "hide");
    if (!toggle) {
        if (currentPanel_ == static_cast<int>(panel)) {
            currentPanel_ = -1;
            HidePanel(panel);
        }
    } else {
        if (currentPanel_ != -1) {
            HidePanel(static_cast<std::uint32_t>(currentPanel_));
            std::uint32_t button = 0;
            if (static_cast<std::uint32_t>(currentPanel_) < 5u) button = kPanelToggleButtonIds[currentPanel_];
            if (panelWindow_ && button) nsGZWinUtils::SetButtonToggleState(panelWindow_, button, false);
        }
        currentPanel_ = static_cast<int>(panel);
        ShowPanel(panel);
    }
    if (panelShown_[1] || panelShown_[0] || panelShown_[2]) {
        if (newsTickerWinProc_) newsTickerWinProc_->ShowTicker();
    }
}

// HandleButtonActivated (0x10078afde, 4659 bytes): the toolbar and menu buttons. A nested binary search (and a jump table for the ids
// 0x29..0x44) picks: a command-server command, one of the menus, the inlined civic-building catalogs, the mayor sub-panels, the
// mission panel toggles, the signs palette, the network tool's escape, the earned-items catalog; every path ends with the tutorial hook.
namespace {
struct ButtonCommand { std::uint32_t button, command; };
constexpr ButtonCommand kButtonCommands[] = {   // SL::spCommandServer vslot 0x98(command, 0, 0)
    {0x8998bbdfu, 0x6a935cb5u}, {0x8a4fbaeau, 0x6a935cccu}, {0xa98f4f88u, 0x6a935e34u}, {0x8b96b73eu, 0x6a935cf4u},
    {0x99887766u, 0x6a935cf3u}, {0xaba7ed0au, 0xabcdee11u}, {0xaa5543a1u, 0x2a94a5b6u}, {0xca58ebb7u, 0x6a935e2au},
    {0xcb95412cu, 0x0b980587u}, {0xe999c820u, 0x6a935d36u}, {0xe9920494u, 0x6a935cbau}, {0xe99237b4u, 0x6a935dc9u},
    {0xeb9541ebu, 0x6b98058au}, {0x2a4fbb08u, 0x6a935cc9u}, {0x4992046au, 0x6a935cb7u}, {0x6a4fbb31u, 0x6a935cb0u},
    {0x4a4fbb60u, 0x6a935cb2u}, {0x098f4f6cu, 0x6a935e2du}, {0x0b954123u, 0x0b980581u}, {0xc998bb81u, 0x6a935cadu},
    {0x00000044u, 0x6a935e3fu},
    {0x0cbc4f11u, 0x0cbc4f02u}, {0x0cbc4f13u, 0x0cbc4f01u},   // ours: the speed selector's arrows (app/NativeCheetahSpeed.h)
};
struct SecondaryMenu { std::uint32_t button, script, window; };   // InvokeSecondaryMenu(script, window, sender, button)
constexpr SecondaryMenu kSecondaryMenus[] = {
    {0xa994824du, 0xe99237ffu, 0xc99237a0u}, {0xe991ee2fu, 0x4992f764u, 0xe992f711u}, {0x6991ee42u, 0x899302fcu, 0x0992fd17u},
    {0x0991ee13u, 0xe9949936u, 0x69923479u}, {0x0991ee39u, 0xc9930681u, 0x699306edu},
};
struct CivicCatalog { std::uint32_t button; std::uint32_t groups[4]; int count; int state; };   // the inlined building catalogs
constexpr CivicCatalog kCivicCatalogs[] = {
    {0x00000003u, {0x1006u}, 1, 7},                 {0x00000034u, {0x150bu}, 1, -1},
    {0x00000037u, {0x1500u, 0x1501u}, 2, 3},        {0x00000038u, {0x1502u}, 1, 4},
    {0x00000042u, {0x1503u, 0x1504u, 0x1505u, 0x1506u}, 4, 6},
    {0x89dd5405u, {0x1507u}, 1, 5},                 {0x09930709u, {0x150au}, 1, 8},
};
bool In(std::uint32_t value, std::initializer_list<std::uint32_t> list) {
    for (std::uint32_t v : list) if (v == value) return true;
    return false;
}
}  // namespace

// The windows whose messages the view filters (the toolbar, the panels, the menus): their buttons' clicks need the city, but for the panels'
// own (what they show the city's owner reads, and the establish city dialog takes the city itself: platform/CityDialog.h), the options and the
// obliterate button, whose dialogs do so too, those that zoom
// or turn the view where a step can make it (as the wheel: InputFree), the speed
// and the pause, which the simulation thread is asked for (ISimulatorPauseSink, the host for the speed selector's arrows), the buttons that
// choose a tool (their command goes to the simulation thread), the mission panel's that show and hide its parts or end the drive, the
// buttons that open a menu made of a script alone or a catalog made of resources alone (nothing in either is read from the city; catalog
// exemplars do not change while the game runs), the buildings' catalogs, which open when the city's owner has listed them (CityCall), the
// landscape palette's brushes, those listed below, and the buttons that nothing here acts on. With memo.submenus on, a toolbar button may
// reopen a submenu's catalog instead, which is one of these.
bool cSC4View3DWin::HearsFree(const cGZMessage& m) const {
    if (gz::IsNoClick(m)) return true;
    const auto button = static_cast<std::uint32_t>(m.param2);
    if (m.param1 == gz::kBtnCmdOnChanged || m.param1 == gz::kBtnCmdRightClicked) return true;
    if (m.param1 == gz::kBtnCmdActivated && In(button, {0x4bb92c20u, 0x4bb92c21u, kMissionEscape})) return true;   // the mission panel
    const bool menu = std::any_of(std::begin(kSecondaryMenus), std::end(kSecondaryMenus), [&](const SecondaryMenu& e) { return e.button == button; }) ||
                      std::any_of(std::begin(kCivicCatalogs), std::end(kCivicCatalogs), [&](const CivicCatalog& e) { return e.button == button; }) ||
                      // the transport and utility catalogs (the city's owner lists their buildings) and, with the mod, the submenus'
                      In(button, {0xe99234b3u, 0x299237bfu, 0xa99234a6u, 0x2b730c5bu, 0x2b79e398u, 0xea6e379du, 0x6999bf56u, 0x29u, 0x31u,
                                  0x35u, 0x39u, 0x40u}) ||
                      (submenus::On() && button >= submenus::kTransportExtraMin && button <= submenus::kTransportExtraMax) ||
                      // the landscape palette's menus and brushes
                      In(button, {0x8991ee08u, 0x49e95d2bu, 0x8a32dddbu, 0x36u, 0xea32ddbbu, 0xea32dde5u, 0x4a32ddc7u, 0x899231e6u, 0x0a32ddd2u}) ||
                      // ... and its work on the whole terrain (TerrainWork)
                      In(button, {0x0aa44502u, 0x0aa44503u, 0x0aa44504u, 0x0aa44505u, 0x4a551a6bu}) ||
                      // the catalog menus that read nothing from the city: zones, landscape, flora, disasters
                      In(button, {0x29920899u, 0xa998af42u, 0xc998af00u, 0xc99231dau, 0x152231f3u, 0x6a3d638cu, 0x29923215u, 0x4a22ea06u, 0x69b9324au}) ||
                      // the vehicle palette and its indicator toggle, day / night, signs (what they show is published), a tertiary menu's close
                      // button, the dispatch and power-line tools' buttons; the vehicles' lists, which the city's owner makes
                      In(button, {0xebfac717u, 0xebfac718u, 0xebfac719u, 0xabb27a7au, 0xebfac720u, 0xa9ed5617u, 0xab9537b7u, 0x2992f72cu, 0x32u, 0x33u,
                                  0x69a30679u, 0x4bfc8c2fu, 0x6bfc8c55u}) ||
                      // the de-zone button (a tool's command), the emergency palette's menu of a script alone, three buttons without any work
                      In(button, {0x30u, 0x1u, 0x09de87aeu, 0xe9de87a7u, 0xabb27b91u}) ||
                      // day / night's choices, the next disaster, My Street sim, the toolbar's restore button, the date (nothing hears it)
                      In(button, {0xca35cb74u, 0xca35cb76u, 0xca35cb78u, 0x0992fd36u, 0xebf9e342u, 0x43u, 0xaa75ca06u}) ||
                      // the four panel toggles (at work in OnChanged), the mayor's sub-panels, the graphs' other buttons, the mayor panel's close
                      In(button, {0x2988bc85u, 0x4988bc6au, 0xc988bc79u, 0x8988bc94u, 0x99887755u, 0xabc54125u, 0x49edf9b7u, 0x41u, 0x15200002u,
                                  0x15200003u, 0x29d27ec0u, 0x49d27ed0u, 0x09d27eb0u, 0xaa9211b3u, 0xea6fa936u}) ||
                      // save, quit, the photo, the album and leave: nothing here acts on them, the panel's procedure does and takes the city by
                      // their names (cSC4PanelUIWinProc)
                      In(button, {0x26c10a3du, 0x26c10a3eu, 0x8a1da655u, 0xca1da670u, 0xc98f4f48u});
    if (menu) return m.param1 == gz::kBtnCmdActivated;
    for (const ButtonCommand& entry : kButtonCommands)
        if (entry.button == button)
            return m.param1 == gz::kBtnCmdActivated && (ChangesTools(entry.command) || ZoomsOrTurns(entry.command) ||
                       In(entry.command, {0x6a935cadu, 0x6a935cb0u, 0x6a935cb2u, 0x6a935cb5u, 0x0cbc4f01u, 0x0cbc4f02u, 0x6a935e3fu,
                                          0x6a935e2au, 0x6a935e2du, 0x6a935e34u, 0x2a94a5b6u}));
    return m.param1 == gz::kBtnCmdActivated && (MySimSlotOf(button) >= 0 || MySimTransportCommand(button) || MySimPageCommand(button));   // the My Sims panel's own: it says which
}

void cSC4View3DWin::HandleButtonActivated(cIGZWin* sender, cGZMessage& message) {
    auto button = static_cast<std::uint32_t>(message.param2);
    AddRef();
    auto command = [this](std::uint32_t id) { if (host_) host_->ExecuteCommand(id); };
    bool done = false;
    namespace sm = submenus;
    if (sm::On()) {
        // memo.submenus.dll (Windows 007f46a3): a toolbar button whose menu tree has a submenu layer reopens that layer (or,
        // while that layer is open, its parent) as a submenu click.
        if (button != sm::kVirtualSubmenuButton) {
            const std::uint32_t layer = sm::ReopenLayer(tertiaryMenuState_, button);
            if (layer != 0 && layer != button) {
                sm::Current().lastPhysicalButton = button;
                sm::Current().occupantGroup = layer;
                sm::Current().lastVirtualButton = sm::kVirtualSubmenuButton;
                message.param3 = layer;
                message.param2 = sm::kVirtualSubmenuButton;
                button = sm::kVirtualSubmenuButton;
            }
        }
        // 007f46aa: the submenu button range goes to DoTransportMenu
        if (button >= sm::kTransportExtraMin && button <= sm::kTransportExtraMax) {
            if (sender) DoTransportMenu(sender, button, static_cast<std::uint32_t>(message.param3));
            done = true;
        }
    }
    if (!done) for (const ButtonCommand& entry : kButtonCommands)
        if (entry.button == button) { command(entry.command); done = true; break; }
    if (!done) for (const SecondaryMenu& menu : kSecondaryMenus)
        if (menu.button == button) { if (sender) InvokeSecondaryMenu(menu.script, menu.window, button); done = true; break; }
    if (!done) for (const CivicCatalog& civic : kCivicCatalogs) {
        if (civic.button != button) continue;
        done = true;
        if (!sender) break;
        std::set<std::uint32_t> include(civic.groups, civic.groups + civic.count), exclude;
        CatalogState* state = civic.state >= 0 ? &catalogStates_[civic.state] : nullptr;
        if (sm::On() && button == sm::kRewardButton) state = &submenuCatalogStates_[button];   // 007f4dbe: the reward menu's memory
        if (tertiaryMenuState_ == button) {
            CloseTertiaryMenu();
        } else {
            if (sm::On()) sm::Current().lastVirtualButton = sm::Current().buttonForCreateMenu = button;   // 007f4eb5
            OpenBuildingMenu(button, sender, button, {.include = include, .exclude = exclude}, 0x14215ed4u, state);
        }
        break;
    }
    if (!done) {
        done = true;
        if (In(button, {0x8991ee08u, 0x899231e6u, 0x152231f3u, 0x4a551a6bu, 0x29923215u, 0x6a3d638cu, 0xea32ddbbu, 0x8a32dddbu,
                        0xc99231dau, 0x4a22ea06u, 0x4a32ddc7u, 0x0a32ddd2u, 0xea32dde5u, 0x49e95d2bu, 0x36u, 0x0aa44502u, 0x0aa44503u,
                        0x0aa44504u, 0x0aa44505u})) {
            if (sender) DoLandscapeMenu(sender, button);
        } else if (In(button, {0xabb27a7au, 0xabb27b91u, 0xebf9e342u, 0xebfac717u, 0xebfac718u, 0xebfac719u, 0xebfac720u})) {
            DoVehicleMenu(sender, button);
        } else if (In(button, {0x29920899u, 0xa998af42u, 0xc998af00u, 0x30u})) {
            if (sender) DoZoningMenu(sender, button);
        } else if (In(button, {0x99887755u, 0xabc54125u, 0x49edf9b7u, 0x41u, 0x15200002u, 0x15200003u})) {
            ShowMayorSubPanel(button);
        } else if (In(button, {0xe99234b3u, 0x299237bfu, 0xa99234a6u, 0x2b730c5bu, 0x2b79e398u, 0xea6e379du, 0x6999bf56u, 0x29u, 0x31u})) {
            if (sender) DoTransportMenu(sender, button);
        } else if (In(button, {0x29d27ec0u, 0x49d27ed0u, 0x09d27eb0u, 0xaa9211b3u})) {   // the graph buttons
            ShowMayorSubPanel(0x15200002u);
            if (graphsViewWinProc_) graphsViewWinProc_->ShowGraphType(0xe);
        } else if (In(button, {0x4bfc8c2fu, 0x0992fd36u, 0x1u, 0x09de87aeu, 0xe9de87a7u, 0x69a30679u, 0x6bfc8c55u, 0x33u})) {
            DoDisasterCopingMenu(sender, button);
        } else if (In(button, {0x32u, 0x35u, 0x39u, 0x40u})) {
            if (sender) DoUtilitiesMenu(sender, button);
        } else {
            switch (button) {
                case 0x2992f72cu:                                       // a tertiary menu's own close button
                    CloseTertiaryMenu();
                    command(0x6a935deeu);
                    break;
                case 0xa9ed5617u:                                       // the day / night menu
                    InvokeSecondaryMenu(0xaa356502u, 0xca35cbedu, 0xa9ed5617u);
                    UpdateDayNightButtons();
                    break;
                case 0xca35cb74u: case 0xca35cb76u: case 0xca35cb78u:   // its three choices (Windows 0x007f5160)
                    DoDayNightMenu(button);
                    break;
                case 0xab9537b7u:                                       // the signs palette, its toggle following the prop developer
                    if (!sender) break;
                    InvokeTertiaryMenu(0xcb95403eu, 0xab954023u, 0xab9537b7u);
                    if (tertiaryMenu_ && host_) nsGZWinUtils::SetButtonToggleState(tertiaryMenu_, kSignsToggle, host_->SignsAndLabelsVisible());
                    AskMenuToggle(kSignsToggle);
                    break;
                case 0x69b9324au:                                       // the earned-items catalog
                    if (sender) InvokeSecondaryMenu(0x4a2b2fe2u, sender, 0x69b9324au,
                                                    nSC4UI::CreateCatalogView(0x29b6c670u, 0x4a2b2464u, 0, 0x8a416a99u), 0x8a2564a2u, nullptr);
                    break;
                case 0x4bb92c20u:                                       // the mission panel: details hidden, summary shown
                    if (missionPanel_) {
                        nsGZWinUtils::SetWindowVisible(missionPanel_, 0xcc1a6983u, false, false);
                        nsGZWinUtils::SetWindowVisible(missionPanel_, 0x10000005u, true, false);
                    }
                    break;
                case 0x4bb92c21u:                                       // and back
                    if (missionPanel_) {
                        nsGZWinUtils::SetWindowVisible(missionPanel_, 0xcc1a6983u, true, false);
                        nsGZWinUtils::SetWindowVisible(missionPanel_, 0x10000005u, false, false);
                    }
                    break;
                case kMissionEscape: InvokeButtonTool(button); break;   // the mission panel: Escape for the drive
                case 0xea6fa936u:                                       // the mayor panel's window closes
                    if (window4b0_) window4b0_->HideWindow();
                    break;
                case 0x43u:                                             // a click sound, then the command 0x44 runs too
                    if (host_) host_->PlayUISound(0x4a5c31d7u);
                    command(0x6a935e3fu);
                    break;
                default:
                    done = false;
                    break;
            }
        }
    }
    if (getenv("SC4_DEBUG")) fprintf(stderr, "city view: button %#x%s\n", button, done ? "" : " (no handler)");
    if (host_) host_->AfterButtonActivated();                           // SL::spCity vslot 0x290 (tutorial) -> vslot 0x40 / 0x70
    Release();
}

// ==================================================================================================== tool invokers

void cSC4View3DWin::InvokeZoningTool(std::uint32_t type) {                  // 0x100783d86
    if (!host_ || !host_->CanInvokeZoningTool()) return;        // SL::spCity vslot 0xb0 (0x100783d92)
    if (cSC4ViewInputControl* tool = host_->CreateZoningTool(type)) {   // cSC4ViewInputControlZone
        tool->AddRef();
        SetCurrentViewInputControl(tool, 2);
        tool->Release();
    }
}

void cSC4View3DWin::InvokeLandscapeTool(std::uint32_t type, bool flag) {    // 0x10078408e
    if (!host_) return;
    if (BesideCity()) return PushCommand(type, flag ? 0x4a2b2462u : 0x8a313c52u);   // port: the catalog's two brush items
    if (cSC4ViewInputControl* tool = host_->CreateTerrainScrubberTool(type, flag)) {
        tool->AddRef();
        SetCurrentViewInputControl(tool, 2);
        tool->Release();
    }
}

void cSC4View3DWin::ApplyDefaultTerrainBrush(int brush, bool flag) {        // 0x100790b4a
    if (brush == 7 || !host_) return;                           // 7 = no default brush
    if (BesideCity()) return PushCommand(static_cast<std::uint32_t>(brush) * 2 + (flag ? 1 : 0), kDefaultBrushItem);   // port: the brush is the city's
    ITerrainEditor* terrain = host_->TerrainEditor();
    if (!terrain) return;
    std::uint32_t landscapeType = 0;
    if (terrain->TerrainTypeForBrush(brush, landscapeType)) InvokeLandscapeTool(landscapeType, flag);
}

void cSC4View3DWin::ChangeTerrainType() {                                   // 0x1007928da
    if (!host_) return;
    ITerrainEditor* terrain = host_->TerrainEditor();
    if (!terrain) return;
    int type = terrain->TerrainType();                          // vslot 0x150
    host_->RunChangeTerrainDialog(type);                        // cSTEChangeTerrainUI + DoDialog
    terrain->SetTerrainType(type);                              // vslot 0x148
}

void cSC4View3DWin::RunGlobalTerrainTool(int tool) {                        // 0x1007849bc
    std::optional<TerrainWork> work;
    if (tool != 7) work.emplace();   // 7 is a tool as the others are
    if (host_) host_->PlayGlobalTerrainEffectSound();           // SL::spSS / spViewUtilities / SFX block
    ITerrainEditor* terrain = host_ ? host_->TerrainEditor() : nullptr;
    switch (tool) {
        case 0:
            ChangeTerrainType();
            break;
        case 1:
            if (terrain) terrain->CreateFlatAreas(true);
            break;
        case 2:
            if (terrain) terrain->CreateShoreCliffs(true);
            break;
        case 3:
            if (terrain) terrain->ChangeTerrainLevel(true, terrain->DefaultRaiseLowerAmount());
            break;
        case 4:
            if (terrain) terrain->ChangeTerrainLevel(false, terrain->DefaultRaiseLowerAmount());
            break;
        case 5:
        case 6:
            if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
                auto* message = new cRZMessage2Standard();
                message->AddRef();
                message->SetType(kMsgTerrainErosion);
                message->SetData1(tool == 6 ? 1 : 0);
                server->MessagePost(message, false);
                message->Release();
            }
            break;
        case 7:
            if (host_) {
                if (cSC4ViewInputControl* levelTool = host_->CreateLevelTerrainTool()) {
                    levelTool->AddRef();
                    SetCurrentViewInputControl(levelTool, 2);
                    levelTool->Release();
                }
            }
            break;
        default:
            break;
    }
}

bool cSC4View3DWin::ToggleContourDisplay() {                                // 0x10078fe00
    contourDisplay_ = !contourDisplay_;
    if (!host_) return contourDisplay_;
    if (!contourDisplay_) {
        if (contourCallback_ != -1) {
            host_->RemoveContourCallback(contourCallback_);
            contourCallback_ = -1;
        }
    } else if (contourCallback_ == -1) {
        contourCallback_ = host_->AddContourCallback();
    }
    return contourDisplay_;
}

// ==================================================================================================== global effects

bool cSC4View3DWin::GetGlobalEffectTriggerState(std::uint32_t effectId) {   // 0x100792974
    return globalEffects_.find(effectId) != globalEffects_.end();
}

void cSC4View3DWin::AssertGlobalEffectTrigger(std::uint32_t effectId) {     // 0x10079299e
    auto it = globalEffects_.find(effectId);
    if (it != globalEffects_.end()) {
        ++it->second;
        return;
    }
    globalEffects_[effectId] = 1;
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kMsgViewGlobalEffectTrigger);
        message->SetData1(effectId);
        message->SetData2(1);
        server->MessageSend(message);
        message->Release();
    }
}

void cSC4View3DWin::RetractGlobalEffectTrigger(std::uint32_t effectId) {    // 0x100792a6c
    auto it = globalEffects_.find(effectId);
    if (it == globalEffects_.end()) return;
    if (it->second >= 2) {
        --it->second;
        return;
    }
    globalEffects_.erase(it);
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kMsgViewGlobalEffectTrigger);
        message->SetData1(effectId);
        message->SetData2(0);
        server->MessageSend(message);
        message->Release();
    }
}

// ==================================================================================================== the frame

// The scrolling view goes on. city: it is had, and its camera moves (as ever); else the drawing's own.
void cSC4View3DWin::ScrollStep(float dt, bool city) {
    if (!scrolling_ || !cameraControl_) return;
    const float distance = dt * scrollSpeed_ * kScrollSpeedPerFrame;
    const bool scrolled = city ? cameraControl_->ScrollByViewportAngle(scrollAngle_, distance) : host_->ScrollView(scrollAngle_, distance);
    static const bool trace = std::getenv("SC4_SCROLLDEBUG") != nullptr;
    if (trace && city) {
        const cS3DVector3& t = cameraControl_->ViewTarget();
        std::fprintf(stderr, "scroll: elapsed %.0f us, step %.4f, target %.3f %.3f %.3f\n", static_cast<double>(dt) * 1e6, distance, t.x, t.y, t.z);
    }
    if (scrollStopping_) {
        const float previous = scrollSpeed_;
        scrollSpeed_ = previous - scrollStopSpeed_;
        if (previous - scrollStopSpeed_ <= 0.0f) {
            if (scrolling_) DoScrollEnd();
            scrolling_ = false;
        }
    }
    if (!scrolled || (host_ && host_->KeepSimulatorRunningWhileViewMoves())) return;
    DoTemporarySimHiddenPause();   // port: the view's part is here without the city too; the simulator hears it from the city's owner (app/HiddenPause.h)
}

bool cSC4View3DWin::GZPaint() {                                             // 0x100781590
    if (host_ && host_->PaintsFreely()) {   // port: a scroll that needs the city gets this time in the paint that has it
        if (!paintEnabled_) return true;
        if (!scrolling_ || host_->ScrollsFreely()) {
            const float dt = std::min(static_cast<float>(static_cast<double>(static_cast<float>(frameTimer_.GetElapsedTimeU32())) * 1e-6), 0.5f);
            frameTimer_.Restart();
            UpdateCostIndicator(dt);   // a paid price rises and goes without the city too
            ScrollStep(dt, false);
        }
        if (const bool on = host_->ModernCameraOn(); on != moderncamera::On()) {   // the Mods window: asked for until a step has done it (SwitchModernCamera)
            AskCamera({.on = on});
            modernCameraTilt_ = 0.0f;
            modernCameraDragging_ = false;
        }
        if (modernCameraRefresh_ && AskCamera({.settle = true})) modernCameraRefresh_ = false;
        if (modernCameraTilt_ != 0.0f && AskCamera({.tilt = modernCameraTilt_})) modernCameraTilt_ = 0.0f;   // of a named take without a picture
        if (SimHiddenOver()) DoTemporarySimHiddenResume();   // the hold's end needs no city: the city is asked, as for its start
        if (!deferredMessages_.empty() && platform::PerfNowMs() >= deferredAt_) PostDeferred();   // whether dialogs are safe is the city's: asked where it is heard
        if (renderer_) renderer_->Draw();
        return true;
    }
    if (paintEnabled_) {
        std::uint32_t elapsed = frameTimer_.GetElapsedTimeU32();
        const float threshold = frameTimeThreshold_;
        if ((threshold == 0.0f) || (threshold < static_cast<float>(elapsed))) {
            frameTimer_.Restart();
            // Windows 0x007f6276: the microseconds as a float times the double 1e-6
            float dt = static_cast<float>(static_cast<double>(static_cast<float>(elapsed)) * 1e-6);
            if (dt >= 0.5f) dt = 0.5f;
            UpdateCostIndicator(dt);
            UpdateModernCamera();   // port: the built-in mod "moderncamera" (nothing while it is off)
            ScrollStep(dt, true);
            if (SimHiddenOver()) DoTemporarySimHiddenResume();
            // Windows 0x007f6355: the animation tick comes right before the draw, so what a tick starts to track is drawn (and has
            // its place on the screen) before the next messages ask for it. (The game ticks it in its frame, before the scene is prepared.)
            std::uint32_t frame = 0;
            if (!cityLoading_ && host_) frame = host_->DoAnimationTick();
            if (renderer_) {
                void* drawContext = renderer_->GetDrawContext();
                if (host_) host_->SetDrawContextFrameMarker(drawContext, frame);
                static const bool profile = std::getenv("SC4_FRAMEPROF") != nullptr;
                const auto drawStart = std::chrono::steady_clock::now();
                renderer_->Draw();
                if (profile)
                    std::fprintf(stderr, "frame: scene %.1f\n",
                                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - drawStart).count());
            }
        }
    }
    if (!deferredMessages_.empty() && host_ && host_->PopupModalDialogsSafe()) PostDeferred();
    return true;
}

void cSC4View3DWin::Defer(cIGZMessage2* message) {
    for (const auto& queued : deferredMessages_)
        if (queued && queued->GetType() == message->GetType()) return;
    deferredMessages_.push_back(cRZAutoRefCount<cIGZMessage2>(message));
    deferredAt_ = platform::PerfNowMs() + platform::kAskAgainMs;
}

void cSC4View3DWin::PostDeferred() {
    cRZAutoRefCount<cIGZMessage2> message = std::move(deferredMessages_.front());
    deferredMessages_.pop_front();
    cIGZMessageServer2* const server = host_->PopupModalDialogsEnabled() ? host_->MessageServer2() : nullptr;
    if (server) host_->AskCity([server, held = std::move(message)] { server->MessagePost(held.get(), false); });   // port: with the reference, whose count is no atomic one
}

// ==================================================================================================== message routing

bool cSC4View3DWin::DoMessage(cGZMessage& message) {                         // 0x100784ca4
    if (host_) host_->FilterUiCommandMessage(message);   // the tutorial filter's answer is not used here
    if (message.type == gz::kWinMgrMsgCaptureChanged && message.param2 != reinterpret_cast<std::uintptr_t>(AsIGZWin())) {   // port: it is lost
        pressCapture_ = false;
        EndPan();
    }
    // Ours: with the Search window open, what is typed after a click on the city or a button still goes to its line.
    if (message.type == gz::kWinMgrMsgKeyPreview)
        if (cIGZWin* search = GetChildWindowFromID(native::kSearchWindow)) return search->DoMessage(message);
    const std::int32_t type = static_cast<std::int32_t>(message.type);
    if (type <= 0x1a) {
        if (type > 0x0c) {
            switch (type) {
                case 0x10:                                   // cGZMsgSetFocus
                    if (host_ && host_->CityExists()) {
                        edgeScrollX_ = 0;
                        edgeScrollY_ = 0;
                        keyboardScrollX_ = 0;
                        keyboardScrollY_ = 0;
                        RecalcScrollVelocity();
                        ScrollStop();
                        GZOnMouseExit(nullptr);
                    }
                    return true;
                case 0x13:                                   // cGZMsgMouseEnter
                    focusState_ = 1;
                    if (host_) host_->Update24HourClockHover();
                    break;
                case 0x14:                                   // cGZMsgMouseExit
                    focusState_ = 0;
                    if (host_) host_->Update24HourClockHover();
                    break;
                case 0x0d:                                   // cGZMsgMouseMove
                    if (host_) host_->Update24HourClockHover();
                    break;
                default:
                    break;
            }
        } else if (message.type == kMsgViewHtmlLink) {       // -0x1b57a26f
            const bool handled = host_ && host_->HandleUrl(reinterpret_cast<cIGZString*>(message.param2));
            return !handled;
        } else if (message.type == kMsgViewAdviceLink) {     // -0x15a42044
            HandleAdviceLinkMessage(message);
        } else if (message.type == kMsgViewCommand && message.param1 == kCmdViewCatalogItem) {
            cGZWin::SetFocus();
            InvokeCatalogItemCommand(static_cast<std::uint32_t>(message.param2), static_cast<std::uint32_t>(message.param3), true);
            return true;
        }
    } else if (type > 0x6a5bdfcc) {
        if (message.type == kMsgViewAdviceLink2 || message.type == kMsgViewAdviceLink3) {
            HandleAdviceLinkMessage(message);
        }
    } else if (type == kMsgViewKey) {                        // cGZMsgKey
        // i386 0x0052b718 takes key down (5) and key up (6) only; every other sub-type goes to cGZWin.
        const std::uint64_t sub = message.param2;
        if (sub == 5 || sub == 6) {
            const auto* keyInfo = reinterpret_cast<const std::uint32_t*>(message.param3);
            std::uint32_t key = 0;
            std::uint32_t modifiers = 0;
            if (keyInfo) {
                key = keyInfo[2];                            // +0x8
                modifiers = keyInfo[4];                      // +0x10
            }
            const bool down = sub == 5;
            cGZMessage bound;   // ours, "Search" and "Figures": at once and on this thread, so that what is typed next goes to the search's line
            if (cIGZWinKeyAccelerator* const keys = GetKeyAccelerator(); down && (key == kSearchKey || key == kFiguresKey) && keys &&
                keys->TestForAccelerator(key, modifiers, true, bound) && (bound.type == kSearchCommand || bound.type == kFiguresCommand)) {
                if (!(modifiers & 0x40000070u)) bound.type == kSearchCommand ? Search() : Figures();   // not a held key's repeat, nor while a button drags
                return true;
            }
            if (BesideCity()) {   // to the tools through their queue
                lastMessageModifiers_ = modifiers;
                platform::ToolEvent event{.kind = down ? platform::ToolEventKind::KeyDown : platform::ToolEventKind::KeyUp, .mods = modifiers, .id = key};
                if (host_) host_->CursorOverView(this, event.x, event.y);
                if (host_ && down) host_->ViewPlace(event);   // of the picture that it was made on, as a click's
                event.above = CommandAbove(key, modifiers, down);
                cGZMessage shortcut;   // a scroll's key, say, chooses nothing
                cIGZWinKeyAccelerator* const keys = GetKeyAccelerator();
                if (down && (key == 0x1b || (keys && keys->TestForAccelerator(key, modifiers, true, shortcut) && ChangesTools(shortcut.type))))
                    ++toolChoices_;
                if (host_ && down && key == 0x56 && (modifiers & 7) == 2 && platform::ToolEventQueue().State().chars) host_->BringClipboard();
                platform::ToolEventQueue().Push(event);
                return true;   // down or up, the view owns it: whether a tool takes it is not known yet (PassKeyOn)
            }
            return (down ? ProcessKeyDown(key, modifiers) : ProcessKeyUp(key, modifiers)) || Shortcut(key, modifiers, down);
        }
    } else if (message.type == kMsgViewCheatCode) {          // 0x230e27ac
        // vslot 0x38 of the object in param2 is cIGZString::ToChar (0x100784d5e); the line is split into a command line
        // (argument 0 is the cheat word) and the answer is whether the cheat was taken.
        const char* text = nullptr;
        if (message.param2) text = reinterpret_cast<cIGZString*>(message.param2)->ToChar();
        const cRZCmdLine line(text ? text : "");
        return ProcessCheatCode(static_cast<std::uint32_t>(message.param1), line);
    }
    return cGZWin::DoMessage(message);
}

// PARTIAL: the engine-notification entry point (0x100785a5e, 1657 bytes) drives the advisors, the
// city name / budget / population panels and the mission progress out of ~46 message types.
// DoMessage(cIGZMessage2*) (0x100785a5e): the view's message-server handler. A command (a message answering the command-message
// interface 0x4b99446a, sent by the command dispatcher) runs ProcessCommand with its parameter sets; the city's life cycle, load / save,
// the clock, the simulation, the budget, the alerts and the mission messages update the windows.
// What the view's own cheats do (Mac 0x10078526a, PC 0x007f3510). The answer is the cheat message's: false for an id the
// view does not know, and (quirk kept) for the two view filter cheats although they act.
bool cSC4View3DWin::ProcessCheatCode(std::uint32_t id, const cRZCmdLine& line) {
    const int argc = line.argc();
    switch (id) {
    case kCheatMagnifyView: {   // "SizeOf <factor>": the camera's custom magnification, clamped to [0.9, 64]
        if (argc < 2) return false;
        float factor = static_cast<float>(std::atof(line[1].ToChar()));   // RZAtofA
        if (factor < 0.9f) factor = 0.9f;
        else if (factor > 64.0f) factor = 64.0f;
        if (cameraControl_) cameraControl_->SetCustomMagnification(factor);
        return true;
    }
    case kCheatTerrainQuery: {   // "TerrainQuery [off]": the query tool also reports the terrain
        terrainQueryEnabled_ = true;
        if (argc >= 2) {
            cRZString word(line[1]);
            word.MakeLower();
            if (std::strcmp(word.ToChar(), "off") == 0) terrainQueryEnabled_ = false;
        }
        return true;
    }
    case kCheatSetRenderProperty:
    case kCheatSetRenderProperty2:   // "RenderProp <name> [value]": a value parsed, or a boolean toggled without one
        // Without a name the original shows its usage line through an empty stub, so nothing is shown.
        if (argc < 2) return false;
        SetRenderProperties(line[1], argc >= 3 ? line[2] : cRZString(""));
        return true;
    case kCheatEnableAnimationStepping:   // "WatchMeMove": the pause / step animation keys work from now on
        unknown1c8_ = static_cast<std::uint16_t>((unknown1c8_ & 0xff00u) | 1u);
        return true;
    case kCheatToggleZones:   // "Zoneria" (i386 0x0052237x): a realistic filter with the empty-lot textures flipped
    case kCheatToggleZots: {  // "TastyZots": ... with the zots flipped; the other flag is kept from the current filter
        auto* filter = new cSC4RealisticOccupantFilter();
        filter->AddRef();
        cSC4ViewFilterInformation current;
        GetCurrentViewFilterInfo(current);
        auto* realistic = dynamic_cast<cSC4RealisticOccupantFilter*>(current.filter);
        if (realistic && realistic->GetGZCLSID() == kGZCLSID_cSC4RealisticOccupantFilter) {
            if (id == kCheatToggleZones) {
                filter->showZots = realistic->showZots;
                filter->showEmptyLotTextures = !realistic->showEmptyLotTextures;
            } else {
                filter->showEmptyLotTextures = realistic->showEmptyLotTextures;
                filter->showZots = !realistic->showZots;
            }
        }
        if (current.filter) current.filter->Release();
        current.filter = static_cast<cISC4OccupantFilter*>(filter);
        SetCurrentViewFilterInfo(current);   // vslot 0x4c (the view takes its own reference)
        current.filter = nullptr;
        filter->Release();
        return false;
    }
    case kCheatJackpot:   // "You don't deserve it": every reward building in the menus (the host keeps the menus' flag)
        if (host_) host_->ProcessCheatCode(id, line.argc() > 0 ? line[0].ToChar() : "");
        return true;
    case kCheatLotPlop:        // "LotPlop": the place-lot tool over every lot configuration, picked in a dialog
    case kCheatBuildingPlop: { // "BuildingPlop": ... over every building type, then its lot configurations
        cSC4ViewInputControl* tool = host_ ? host_->CreatePlopTool(id == kCheatBuildingPlop ? 1 : 0) : nullptr;
        if (tool) {
            tool->AddRef();
            SetCurrentViewInputControl(tool, 2);   // vslot 0x64 on i386
            tool->Release();
        }
        return true;
    }
    case kCheatGameOfLife: {   // "GOL": a game of life over the city cells
        cSC4ViewInputControl* tool = host_ ? host_->CreateGameOfLifeTool() : nullptr;
        if (tool) {
            tool->AddRef();
            SetCurrentViewInputControl(tool, 2);
            tool->Release();
        }
        return true;
    }
    case kCheatAnimationRecorder:   // "Recorder": the animation recorder window
        AddWinAnimationRecorder(true);
        return true;
    case kCheatTollBooth: {   // "toll": the toll booth preview tool
        cSC4ViewInputControl* tool = host_ ? host_->CreateTollBoothTool() : nullptr;
        if (tool) {
            tool->AddRef();
            SetCurrentViewInputControl(tool, 2);
            tool->Release();
        }
        return true;
    }
    default:
        return false;
    }
}

platform::ListenerNeeds::Need cSC4View3DWin::Needs(cIGZMessage2* message) const {
    switch (message->GetType()) {
        case 0x0772fad4u: case 0x08dac3e7u: case 0x08dac3e8u:   // the budget
        case 0x44778231u: case 0x66956814u: case 0x66956816u:   // the clock, the day with the population, the mayor's rating
        case 0x44778233u:                                       // the clock's light: the simulation thread sets it itself (TickLighting)
        case 0x4a7fb7e9u: case 0xaa7fb7e0u: case 0x4a7fb7e2u:   // the speed, a pause
        case 0xabbbca64u: case 0xac083d7du:                     // a mission begins, ends, moves on: its texts are asked by call
            return Need::Free;   // the published figures, or the message's
        case 0xa6b79612u:                                       // the view moved: the pause and the mouse's move go to the city by themselves
        case 0xa6b79602u: case 0xa6b79621u:                     // a step has zoomed or turned the view: the zoom buttons, the pause, what is under the mouse
        case 0x0ab99380u: case 0xca1b1e64u: case 0xaa1b2002u:   // the city's name; a disaster begins, ends
            return Need::Free;
        case 0x06cdb65bu: return Need::No;   // the view's filter, switched on the simulation thread (SetCurrentViewFilterInfo)
        default: return Need::City;   // heard on the thread that sends it, which asks the main one to do it: the budget has failed, a script's command
    }
}

bool cSC4View3DWin::DoMessage(cIGZMessage2* message) {
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    const std::uint32_t type = message->GetType();
    void* command = nullptr;
    if (message->QueryInterface(0x4b99446au, &command) && command) {
        // the command message's sets (vslots 0x50 / 0x78); the original does not Release the interface it asked for
        auto* in = static_cast<cIGZCommandParameterSet*>(standard->GetVoid1());
        auto* out = static_cast<cIGZCommandParameterSet*>(standard->GetVoid2());
        if (in && out) ProcessCommand(type, *in, *out);
        else ScriptCommand(type, false, false, 0);
        return true;
    }
    if (platform::OnSimThread()) {   // port: Needs' default
        // A save may be written on this thread (app/SaveBeside.h), and its file is gone when the main one comes. It is a call in the line of
        // the tools' events, where this thread may end the tools.
        if (type == 0x26c63344u) return DoSave(static_cast<cIGZPersistDBSegment*>(standard->GetVoid1())), true;
        if (type == 0x26c63343u) return RemoveAllViewInputControls(false), true;
        if (type == kBudgetFailed && host_ && !host_->PopupModalDialogsSafe()) {   // no dialog now: nothing to take the city for
            platform::ToolReplyQueue().Make([this] {
                cRZAutoRefCount<cRZMessage2Standard> again(new cRZMessage2Standard());   // its own: a message's count is no atomic one
                again->SetType(kBudgetFailed);
                Defer(again.get());
            });
            return true;
        }
        platform::AskPlayer([this, held = cRZAutoRefCount<cIGZMessage2>(message)] { return DoMessage(held.get()); });
        return true;
    }
    auto updateSpeedAndAlerts = [&]() {
        ShowSpeedAndPause();
        if (type == 0xabbbca64u) UpdateMissionProgress(standard->GetIGZUnknown(), static_cast<std::uint32_t>(standard->GetData1()));
    };
    auto alertButton = [&]() {
        if (cIGZWin* button = GetChildWindowFromIDRecursive(0x8991ee08u)) button->SetFlag(2, type == 0xaa1b2002u);
        UpdateAlertBorder();
    };
    static constexpr std::uint32_t kShows[] = {   // captions, buttons and bars of the toolbar: they show copies (OCB-P5)
        0x0772fad4u, 0x08dac3e7u, 0x08dac3e8u, 0x0ab99380u, 0xca1b1e64u, 0xaa1b2002u, 0xaa7fb7e0u, 0xabbbca64u, 0xac083d7du,
        0x4a7fb7e2u, 0x4a7fb7e9u, 0x66956814u, 0x66956816u};
    if (type == 0xca1b1e64u && secondaryMenuState_ == 0x49923239u) CloseSecondaryMenu();   // a disaster began: the disaster menu closes
    struct Notice {
        IView3DWinHost* host;
        explicit Notice(IView3DWinHost* h) : host(h) { if (host) host->FiguresNotice(true); }
        ~Notice() { if (host) host->FiguresNotice(false); }
    };
    const bool shows = std::find(std::begin(kShows), std::end(kShows), type) != std::end(kShows);
    const Notice notice(shows ? host_ : nullptr);
    const platform::ShowScope shown(shows);
    switch (type) {
        case 0xca1b1e64u: alertButton(); return true;
        case 0xaa1b2002u: alertButton(); return true;               // the disaster ended (Windows 0x007f53c0)
        case 0x06cdb65bu: if (renderer_) renderer_->ForceFullRedraw(); return true;   // renderer vslot 0xa0
        case 0x0772fad4u: case 0x08dac3e7u: case 0x08dac3e8u: UpdateBudget(); return true;
        case 0x0ab99380u: UpdateCityName(); return true;
        case 0x26c63341u:                                               // the city was read
            DoLoad(static_cast<cIGZPersistDBSegment*>(standard->GetVoid1()), static_cast<cIGZVariant*>(standard->GetVoid3()));
            return true;
        case 0x26c63344u: DoSave(static_cast<cIGZPersistDBSegment*>(standard->GetVoid1())); return true;
        case 0x26c63343u: RemoveAllViewInputControls(false); return true;
        case 0x26d31ec0u: DoPreCityInit(); return true;
        case 0x26d31ec1u: DoPostCityInit(); return true;
        case 0x26d31ec2u:                                               // the city shuts down
            CancelPendingMenu();                                        // port: first; removing the tools runs the answers that wait
            deferredMessages_.clear();
            RemoveAllViewInputControls(true);
            RemoveAllPersistentViewInputControls();
            return true;
        case 0x26d31ec3u: return true;
        case 0x26d31ec4u: DoCityEstablished(); return true;
        case 0x26d31ec5u: DoCityObliterated(); return true;
        case 0xa6b79602u: case 0xa6b79612u: {                           // the view changed (zoom / rotation)
            if (host_ && host_->GlobalRenderProperties() && host_->GlobalRenderProperties()->BoolValue(28)) return true;   // render properties +0x738 (bool 28: 0x40-byte records, value at +0x38)
            if (type == 0xa6b79602u) {
                UpdateZoomButtons();
                AddBackgroundImageToRenderer();
            }
            // Port: with the built-in mod "viewmovesim" a camera move (0xa6b79612) leaves the simulator running
            if (type == 0xa6b79602u || !(host_ && host_->KeepSimulatorRunningWhileViewMoves())) DoTemporarySimHiddenPause();
            if (focusState_ == 0) return true;
            int x = 0, y = 0;
            if (cIGZWinMgr* mgr = GetWindowManager()) mgr->GetMousePosition(x, y);
            refreshesView_ = (lastMessageModifiers_ & 0x10) == 0;   // port: for the picture to come; a drag keeps what the player sees (ToolsUpL)
            restingMove_ = true;
            GZOnMouseMove(x, y, lastMessageModifiers_);
            refreshesView_ = restingMove_ = false;
            return true;
        }
        case 0xa6b79621u:                                               // the magnification changed
            DoTemporarySimHiddenPause();
            UpdateZoomButtons();   // port: a save puts the closest step back with this message alone (RegionViewThumbnail.h), as does a step (ModernCameraZoom)
            return true;
        case kBudgetFailed:                                             // a dialog now, or once dialogs are safe
            if (host_ && host_->PopupModalDialogsSafe()) DoBudgetFailure();
            else Defer(message);
            return true;
        case 0xaa7fb7e0u: updateSpeedAndAlerts(); return true;
        case 0xabbbca64u: updateSpeedAndAlerts(); return true;
        case 0xac083d7du: UpdateMissionProgress(standard->GetIGZUnknown(), 1); return true;
        case 0x44778231u:
            Update24HourClock(static_cast<std::uint32_t>(standard->GetData2()), static_cast<std::uint32_t>(standard->GetData3()));
            return true;
        case 0x44778233u: UpdateAmbientLightLevel(); return true;
        case 0x4a44667fu: {                                             // a progress caption
            if (!progressScreen_ || !host_) return true;
            void* raw = nullptr;
            if (standard->GetString(0x089b7dc8u, &raw) && raw) {
                auto* text = static_cast<cIGZString*>(raw);
                host_->SetProgressCaption(progressScreen_, static_cast<int>(standard->GetData1()), *text);
                text->Release();
            }
            return true;
        }
        case 0x4a7fb7e2u: updateSpeedAndAlerts(); return true;
        case 0x4a7fb7e9u: UpdateSpeedButtons(); return true;
        case 0x66956814u: UpdateSimulationClock(); UpdatePopulation(); return true;
        case 0x66956816u: UpdateMayorRatingBar(); return true;
        default: return true;
    }
}

// ---- DoMessage's helpers that are not recovered yet: the host's hooks stand in (PARTIAL) -------------------------------------------
// DoPreCityInit (0x10078616c, i386 0x00528030): the camera, its control and the renderer (the host's), then the progress screen's
// title: the "loading" text and the city's name for a city whose view record was read, the "new city" text otherwise; then the
// model maker is made (once per view) and initialized, and SL::OnView3DInit publishes the view's objects (the model maker with
// them) before the city's Init. The model maker hears the city's "init done" message (0x26d31ec1) after the view does: it
// subscribes in its Init, later than the view.
void cSC4View3DWin::DoPreCityInit() {
    cityLoading_ = true;   // i386 0x00528062: byte +0xf1
    if (host_) host_->PreCityInit();
    AddBackgroundImageToRenderer();   // i386 0x0052831a: once the renderer is up, before the progress caption
    if (progressScreen_ && host_) {
        cRZString title;
        if (!viewStateUnread_) {
            cRZString name;
            host_->GetCityName(name);                                       // SL::spCity vslot 0x60
            host_->LocalisedString(kProgressTitleGroup, kProgressLoadingInstance, title);
            title.AppendChars(" ", 1);
            title.AppendString(name);
        } else {
            host_->LocalisedString(kProgressTitleGroup, kProgressNewCityInstance, title);
        }
        host_->SetProgressCaption(progressScreen_, 0, title);
    }
    UpdateProgressMessage();
    if (host_) host_->StartAnimationTicks();
    UpdateProgressMessage();
    // i386 0x0052817d, after the camera control's Init: a view without a filter gets a realistic occupant filter that shows
    // the empty lots' textures, the zots and the signs (flags +0xc / +0xd / +0xe set). The view's filter is never null after
    // this (GetCurrentViewFilterInfo AddRefs it unchecked in the original).
    if (!filterInfo_) {
        auto* filter = new cSC4RealisticOccupantFilter();
        filter->showEmptyLotTextures = true;
        filter->showZots = true;
        filter->showSigns = true;
        filterInfo_ = static_cast<cISC4OccupantFilter*>(filter);
        filterInfo_->AddRef();
    }
    if (!modelMaker_ && host_) modelMaker_ = host_->CreateModelMaker();
    if (modelMaker_ && host_) host_->InitModelMaker(modelMaker_);
    if (host_) host_->OnView3DInit();
    UpdateProgressMessage();
    ReadTunableValues();
    // SC4SendProgressMessage(2, ""): message 0x4a44667f with the caption string and the line, sent on SL::spMS2
    if (cIGZMessageServer2* server = host_ ? host_->MessageServer2() : nullptr) {
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        auto* text = new cRZString("");
        text->AddRef();
        message->SetType(0x4a44667fu);
        message->SetString(text);
        message->SetData1(2);
        server->MessageSend(message);
        message->Release();
        text->Release();
    }
    AddGUI();
    UpdateProgressMessage();
}
// DoPostCityInit (0x1007867d8): the view keeps SL::spSimulator at +0x238 (the speed buttons and the hidden pause use it); the rest of
// the body (the camera's city size, the clock, the panels) is the host's. The progress screen moves on at its start and is
// deleted at its end.
void cSC4View3DWin::DoPostCityInit() {
    UpdateProgressMessage();
    // Windows 0x007ed101: the view goes behind the other windows of its parent and a click no longer pulls it to the front
    SendToBack();
    SetFlag(kWinFlag800, false);
    if (moderncamera::On()) {   // port: the mod "moderncamera" starts every city from the view the city opens with
        moderncamera::Reset();
        modernCameraTilt_ = 0.0f;
        modernCameraRefresh_ = true;
    }
    if (!simulatorToPause_ && host_) {
        simulatorToPause_ = host_->Simulator();
        if (simulatorToPause_) simulatorToPause_->AddRef();
    }
    if (host_) host_->PostCityInit();
    // Windows 0x007ed11f: SetZoomLimits(0, 5), which caps the view at zoom 4 when the texture quality preference is the lowest
    // (VirtualZoomLimit) and clamps the zoom the city opened at. The original calls it first, with its camera already set up
    // by DoPreCityInit; here the host attaches the camera in PostCityInit, so the call follows it.
    SetZoomLimits(0, 5);
    // 0x10078690c / 0x10078691c: the gauges the original refreshes once the city is up, in its order (the clock after the host took
    // the visual time mode, then the zoom buttons for the zoom the city opened at); without these the readout and the buttons
    // stay as the script left them until the first hour or zoom message.
    std::uint32_t hour = 0, minute = 0;
    if (host_ && host_->ClockTime(hour, minute)) Update24HourClock(hour, minute);
    UpdateZoomButtons();
    UpdateDayNightButtons();   // i386 0x0052bac8, after the clock took the preferred visual time mode
    // Windows 0x007ed325: the panel buttons follow the loaded city, as on establishing and obliterating it.
    if (host_ && host_->CityEstablished()) DoCityEstablished();
    else DoCityObliterated();
    cityLoading_ = false;   // Windows 0x007ed635
    // i386 0x0052c100: the city situations tool joins the persistent tools (vslot 0x70 AddPersistentViewInputControl).
    auto* situations = new cSC4ViewInputControlCitySituations();
    situations->AddRef();
    AddPersistentViewInputControl(situations);
    // Windows 0x007ed0f0: the city view takes the keyboard focus here, then the tip of the day opens (once per run).
    cGZWin::SetFocus();
    if (host_) host_->ShowTipOfTheDay();
    UpdateProgressMessage();
    DeleteProgressScreen();
    situations->Release();
    if (host_) host_->RestoreFigures(*this);   // ours: the panel that was left open
}
// 0x100787092 (i386 0x0052272c): record (0xa9c8647c, 0xe9c8647e, 1), versions below 5: the camera control, the 3D render, the
// model maker and the simulator as references, then the global effect trigger counts (count, then id / count pairs).
void cSC4View3DWin::DoLoad(cIGZPersistDBSegment* segment, cIGZVariant* version) {
    cSC4AutoLoadStream load(segment, 0xa9c8647c, 0xe9c8647e, 1);
    if (!load.IsOpen() || load.GetVersion() >= 5) return;
    cISC4DBSegmentIStream* stream = load.GetStream();
    // The save's version (narrow object ids before the wide format), as a counted copy: the stream releases its user data, and
    // the message's variant lives on LoadCity's stack.
    cRZAutoRefCount<cRZVariant> versionValue(new cRZVariant(version ? version->AsUint32() : 0u));
    stream->SetUserData(versionValue.get());
    void* camera = nullptr;
    void* render = nullptr;
    void* modelMaker = nullptr;
    void* simulator = nullptr;
    SC4ReadGZSerializable(*stream, 0xc9c628ec, &camera, false);
    SC4ReadGZSerializable(*stream, 0xe9c622d8, &render, false);
    SC4ReadGZSerializable(*stream, 0xa9c741b3, &modelMaker, false);
    SC4ReadGZSerializable(*stream, 0x8695664e, &simulator, false);
    std::uint32_t count = 0;
    stream->GetUint32(count);
    for (std::uint32_t i = 0; i < count && !stream->GetError(); ++i) {
        std::uint32_t id = 0, triggers = 0;
        stream->GetUint32(id);
        stream->GetUint32(triggers);
        globalEffects_[id] = triggers;
    }
    viewStateUnread_ = false;
    static const bool trace = std::getenv("SC4_DEBUG") != nullptr;
    if (trace)
        std::fprintf(stderr, "view state: read camera %d render %d model maker %d simulator %d, %u global effect triggers\n", camera != nullptr,
                     render != nullptr, modelMaker != nullptr, simulator != nullptr, count);
    if (host_) host_->ViewObjectsLoaded(camera, render, modelMaker, simulator);
}

// 0x1007871e4 (i386 0x00520f5a): the same record, version 4.
void cSC4View3DWin::DoSave(cIGZPersistDBSegment* segment) {
    cIGZSerializable* camera = nullptr;
    cIGZSerializable* render = nullptr;
    cIGZSerializable* modelMaker = nullptr;
    cIGZSerializable* simulator = nullptr;
    if (!host_ || !host_->ViewObjectsToSave(camera, render, modelMaker, simulator)) return;
    cSC4AutoSaveStream save(segment, 0xa9c8647c, 0xe9c8647e, 1, 4);
    cISC4DBSegmentOStream* stream = save.IsOpen() ? save.GetStream() : nullptr;
    if (!stream) return;
    SC4WriteGZSerializable(stream, camera);
    SC4WriteGZSerializable(stream, render);
    SC4WriteGZSerializable(stream, modelMaker);
    SC4WriteGZSerializable(stream, simulator);
    static const bool trace = std::getenv("SC4_DEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "view state: saved with %zu global effect triggers\n", globalEffects_.size());
    stream->SetUint32(static_cast<std::uint32_t>(globalEffects_.size()));
    for (const auto& entry : globalEffects_) {
        stream->SetUint32(entry.first);
        stream->SetUint32(entry.second);
    }
}
// 0x100788d0e (i386 0x0051d6d8): the mayor has run the city into the ground. The scripted dialog {0, 0x96a006b0, 0x0a5cf71d}
// (window 0x2a5cfb2c) runs under cSC4AutoGamePause(false, false, true, true), its answer unused; then SL::spSC4 vslot 0x60
// RequestGoToRegionView(false): the city closes without the save question.
void cSC4View3DWin::DoBudgetFailure() {
    std::uint32_t answer = 0;
    {
        cSC4AutoGamePause pause(false, false, true, true);
        answer = nSC4UI::DoScriptedModalDialog(0x0a5cf71du, 0x2a5cfb2cu);
    }
    if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "view: budget failure dialog answered %08x, back to the region\n", answer);
    if (host_) host_->RequestGoToRegionView(false);
}
void cSC4View3DWin::Update24HourClock(std::uint32_t hour, std::uint32_t minute) { if (host_) host_->ClockChanged(hour, minute); }   // 0x100788912
void cSC4View3DWin::UpdateAmbientLightLevel() { if (host_) host_->AmbientLightChanged(); }                 // 0x100788bfc
void cSC4View3DWin::UpdateMayorRatingBar() { if (host_) host_->MayorRatingChanged(); }                     // 0x100788084
// 0x100787b66 (i386 0x005285e6): with no mission the "no mission" condition text (SL 0x6a231ea4 / 0xac2bd618); with one and
// a nonzero state the active situation's success condition and the current target's progress line. The summary box fits
// the progress line (shown only when it has text).
void cSC4View3DWin::UpdateMissionProgress(cIGZUnknown* mission, std::uint32_t state) {
    if (!missionPanel_ || !host_) return;
    missionToken_.Cancel();
    IView3DWinHost::MissionPanelState now;
    if (!host_->MissionPanelStateNow(now)) return;
    // Port (simulation thread): a message may be a copy, without its situation, and the texts are the city's (one runs a script).
    const bool copied = platform::CityWorkerExists() && platform::CitySimThreadMode() == platform::SimThreadMode::Normal;
    if (copied && state != 0) {
        return platform::CityCall(missionToken_, [host = host_] {
            IView3DWinHost::MissionPanelState texts;
            host->MissionPanelTexts(texts);
            return texts;
        }, [this](const IView3DWinHost::MissionPanelState& texts) { ShowMissionProgress(texts.active, texts.active && texts.hasCondition, texts); });
    }
    const bool named = mission || copied;   // copied: state 0, which only fits the box
    const bool texts = named && state != 0 && now.active && (host_->MissionPanelTexts(now), now.hasCondition);
    ShowMissionProgress(named, texts, now);
}

void cSC4View3DWin::ShowMissionProgress(bool mission, bool texts, const IView3DWinHost::MissionPanelState& now) {
    if (!missionPanel_) return;
    cIGZWin* summary = missionPanel_->GetChildWindowFromID(kMissionSummaryId);
    cIGZWin* progressText = summary ? summary->GetChildWindowFromID(kMissionProgressTextId) : nullptr;
    cRZString progress;
    if (!mission) {
        cRZString none;
        host_->LocalisedString(0x6a231ea4u, 0xac2bd618u, none);
        nsGZWinUtils::SetWindowCaption(missionPanel_, kMissionConditionId, none);
    } else if (texts) {
        nsGZWinUtils::SetWindowCaption(missionPanel_, kMissionConditionId, now.condition);
        progress = now.progress;
        nsGZWinUtils::SetWindowCaption(missionPanel_, kMissionProgressId, progress);
    }
    FitMissionSummary(summary, progressText, progress.Strlen() != 0);
}
// The player's own background picture behind the city (i386 0x005232b4): in the plug-in folder, "Background2D" with one of
// the picture extensions (one picture for every zoom), else "Background3D<zoom>" (one per zoom level, the digit is the
// camera's zoom); only a square picture with a power-of-two side is taken. The first kind found is kept for the view's life.
// The renderer gets it as its background picture, visible behind the 3-D scene for the 3-D kind.
bool cSC4View3DWin::AddBackgroundImageToRenderer() {
    if (!host_) return false;
    static const char* const kExtensions[] = {".bmp", ".jpg", ".png", ".gif", ".tga", ""};
    cRZString folder;
    host_->PluginDirectory(folder);
    cIGZBuffer* picture = nullptr;
    // tries each extension in turn; the original walks its table until a picture loads, guarded only by the ".*" match
    // (the empty last entry is the name alone)
    auto find = [&](const std::string& stem) {
        if (!cRZDirectory::DoesAnyEntryExistThatMatchesPattern(cRZString((stem + ".*").c_str()))) return;
        for (const char* extension : kExtensions) {
            const cRZString path((stem + extension).c_str());
            if (!cRZFile::FileExists(path)) continue;
            picture = host_->LoadBackgroundImage(path);
            if (!picture) continue;
            const std::uint32_t width = picture->Width(), height = picture->Height();   // vslots 0x24 / 0x28
            if (width == height && (width & (width - 1)) == 0) return;
            picture->Release();
            picture = nullptr;
        }
    };
    const std::string base = folder.ToChar();
    if (backgroundKind_ != 2) {
        find(base + "Background2D");
        if (picture && backgroundKind_ == 0) backgroundKind_ = 1;
    }
    if (backgroundKind_ != 1 && !picture) {
        const int zoom = !cameraControl_ ? 0 : platform::OwnsCityLock() ? cameraControl_->Zoom() : std::min(NewestZoom(), 4);   // camera control i386 +0x108
        find(base + "Background3D" + static_cast<char>('0' + zoom));
        if (picture && backgroundKind_ == 0) backgroundKind_ = 2;
    }
    if (!picture) return false;
    const bool set = renderer_ && renderer_->SetBackgroundPicture(picture, backgroundKind_ == 2);   // cISC43DRender vslot 0xd4
    if (std::getenv("SC4_DEBUG"))
        std::fprintf(stderr, "view: background picture kind %d %ux%u, renderer %s\n", backgroundKind_, picture->Width(), picture->Height(),
                     !renderer_ ? "not up yet" : set ? "took it" : "refused it");
    picture->Release();
    return true;
}

}  // namespace sc4
