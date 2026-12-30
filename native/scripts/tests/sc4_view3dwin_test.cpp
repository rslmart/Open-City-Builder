// cSC4View3DWin: the recovered slice — object lifecycle, QueryInterface / refcount, the camera and view
// state (zoom, rotation, scroll velocity, the scroll render-property snapshot), the view level / filter
// information messages, the input-tool stack and its dispatch, the five mouse handlers (the city router,
// the city-scroll tool, the model-bounds camera target and edge scrolling), the cursor-text list/window,
// the mission-panel / secondary-menu teardown, the progress screen, the animation recorder, the tool
// invokers, the two picks, the global effect triggers, the frame (GZPaint) and DoMessage(cGZMessage&).
// See src/sc4/View3DWin.h for the offsets, the seams and the quirks.
#include "SDL.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include <thread>

#include "gz/LowBar.h"
#include "gz/cGZMessageServer2.h"
#include "gz/GZFramework.h"
#include "input_pump_fake.h"
#include "sc4/ViewInputControlCityScroll.h"
#include "platform/MainSide.h"
#include "platform/MainThread.h"
#include "city_owner.h"
#include "app/MySimWindow.h"
#include "app/NativeAnimationTicks.h"
#include "app/NativeBoot.h"
#include "app/NativeCity.h"
#include "app/NativeGamePause.h"
#include "app/NativeInput.h"
#include "app/NativeSimThread.h"
#include "app/NativeFigures.h"
#include "app/NativeSearch.h"
#include "app/UiPlaces.h"
#include "gz/LowBar.h"
#include "app/ToolDialog.h"
#include "app/NativeWinMgr.h"
#include "sc4/ServiceLocator.h"
#include "app/SimulatorView.h"
#include "app/NativeZoneTool.h"
#include "app/ScriptTick.h"
#include "app/ScriptView.h"
#include "dbpf/DBPFReader.h"
#include "gz/SmallObjects.h"
#include "gz/WinBMP.h"
#include "gz/WinBtn.h"
#include "gz/WinFlatRect.h"
#include "gz/WinTextEdit.h"
#include "gz/CommandParameterSet.h"
#include "gz/WinGen.h"
#include "gz/WinKnob.h"
#include "gz/WinScrollbar.h"
#include "gz/WinMgrBase.h"
#include "sc4/DllMods.h"
#include "sc4/WinCatalogView.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/AutoHelpers.h"
#include "sc4/WinAuraAlert.h"
#include "sc4/BudgetUIWinProc.h"
#include "sc4/SmallWinProcs.h"
#include "sc4/WinProcs.h"
#include "sc4/WinSmallViews.h"
#include "sc4/WinText.h"
#include "sc4/BuildingSelectWinProc.h"
#include "sc4/NewsTickerWinProc.h"
#include "sc4/WinMiniMap.h"
#include "sc4/WinAdviceList.h"
#include "gz/WinSlider.h"
#include "gz/WinSpinner.h"
#include "sc4/SC4UI.h"
#include "sc4/ModernCamera.h"
#include "sc4/SLBuffer.h"
#include "sc4/SC4Utilities.h"
#include "sc4/View3DWin.h"
#include "s3d/ModelInstance.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace sc4 {
// Access to the members the surviving game code sets from the GUI paths that are not recovered.
struct View3DWinTestAccess {
    static std::uint32_t ToolChoices(const cSC4View3DWin& v) { return v.toolChoices_; }
    static bool& PaintEnabled(cSC4View3DWin& v) { return v.paintEnabled_; }
    static bool& CityLoading(cSC4View3DWin& v) { return v.cityLoading_; }
    static std::uint32_t& CatalogSelected(cSC4View3DWin& v, int i) { return v.catalogStates_[i].selected; }
    static float& FrameTimeThreshold(cSC4View3DWin& v) { return v.frameTimeThreshold_; }
    static std::list<cRZAutoRefCount<cIGZMessage2>>& Deferred(cSC4View3DWin& v) { return v.deferredMessages_; }
    static double& DeferredAt(cSC4View3DWin& v) { return v.deferredAt_; }
    static std::vector<cSC4ViewInputControl*>& Tools(cSC4View3DWin& v) { return v.tools_; }
    static std::vector<cSC4ViewInputControl*>& Persistent(cSC4View3DWin& v) { return v.persistentTools_; }
    static cSC4CameraControl*& Camera(cSC4View3DWin& v) { return v.cameraControl_; }
    static IRenderer3D*& Renderer(cSC4View3DWin& v) { return v.renderer_; }
    static ICoverageHelper3D*& Coverage(cSC4View3DWin& v) { return v.coverageHelper_; }
    static cIGZWin*& ViewManagerSource(cSC4View3DWin& v) { return v.viewManagerSource_; }
    static ISimulatorPauseSink*& PauseSink(cSC4View3DWin& v) { return v.simulatorToPause_; }
    static cSC4RenderProperties& Snapshot(cSC4View3DWin& v) { return v.renderProperties_; }
    static bool& Scrolling(cSC4View3DWin& v) { return v.scrolling_; }
    static bool& Stopping(cSC4View3DWin& v) { return v.scrollStopping_; }
    static float& ScrollSpeed(cSC4View3DWin& v) { return v.scrollSpeed_; }
    static float& ScrollStopSpeed(cSC4View3DWin& v) { return v.scrollStopSpeed_; }
    static float& ScrollAngle(cSC4View3DWin& v) { return v.scrollAngle_; }
    static bool& ScrollStopScaled(cSC4View3DWin& v) { return v.scrollStopScaled_; }
    static int& KeyboardScrollX(cSC4View3DWin& v) { return v.keyboardScrollX_; }
    static int& KeyboardScrollY(cSC4View3DWin& v) { return v.keyboardScrollY_; }
    static int& EdgeScrollX(cSC4View3DWin& v) { return v.edgeScrollX_; }
    static int& EdgeScrollY(cSC4View3DWin& v) { return v.edgeScrollY_; }
    static bool& SimHidden(cSC4View3DWin& v) { return v.simHiddenPaused_; }
    static cIGZUnknown*& FilterInfo(cSC4View3DWin& v) { return v.filterInfo_; }
    static std::uint32_t& ViewLevel(cSC4View3DWin& v) { return v.viewLevel_; }
    static std::atomic<int>& ZoomMin(cSC4View3DWin& v) { return v.zoomMin_; }
    static std::atomic<int>& ZoomMax(cSC4View3DWin& v) { return v.zoomMax_; }
    static std::uint8_t& FocusState(cSC4View3DWin& v) { return v.focusState_; }
    static std::uint32_t& LastModifiers(cSC4View3DWin& v) { return v.lastMessageModifiers_; }
    static std::uint16_t& Unknown1c8(cSC4View3DWin& v) { return v.unknown1c8_; }
    static std::uint32_t& SimHiddenTimeout(cSC4View3DWin& v) { return v.simHiddenTimeoutMs_; }
    static cISC4WinCalloutBox*& CursorTextBox(cSC4View3DWin& v) { return v.cursorTextBox_; }
    static std::list<CursorTextInfo>& CursorText(cSC4View3DWin& v) { return v.cursorText_; }
    static cIGZBuffer*& CursorTextIcon(cSC4View3DWin& v) { return v.cursorTextIcon_; }
    static cIGZBuffer*& CostIndicatorBuffer(cSC4View3DWin& v) { return v.costIndicatorBuffer_; }
    static std::int32_t& CostState(cSC4View3DWin& v) { return v.costState_; }
    static std::uint32_t& CostColorState(cSC4View3DWin& v) { return v.costColorState_; }
    static gz::cIGZWinBMP*& CostIndicatorText(cSC4View3DWin& v) { return v.costIndicatorText_; }
    static std::uint32_t& MayorSubPanelState(cSC4View3DWin& v) { return v.mayorSubPanelState_; }
    static std::uint32_t& MayorSubPanel(cSC4View3DWin& v) { return v.mayorSubPanel_; }
    static bool* PanelShown(cSC4View3DWin& v) { return v.panelShown_; }
    static ISimulatorPauseSink*& Simulator(cSC4View3DWin& v) { return v.simulatorToPause_; }
    static int& CursorTextX(cSC4View3DWin& v) { return v.cursorTextX_; }
    static int& CursorTextY(cSC4View3DWin& v) { return v.cursorTextY_; }
    static cIGZWin*& MissionPanel(cSC4View3DWin& v) { return v.missionPanel_; }
    static cIGZWin*& SecondaryMenu(cSC4View3DWin& v) { return v.secondaryMenu_; }
    static std::uint32_t& SecondaryMenuState(cSC4View3DWin& v) { return v.secondaryMenuState_; }
    static cIGZUnknown*& ProgressScreen(cSC4View3DWin& v) { return v.progressScreen_; }
    static int& MouseDownX(cSC4View3DWin& v) { return v.mouseDownX_; }
    static int& MouseDownY(cSC4View3DWin& v) { return v.mouseDownY_; }
    static bool& DraggedPastDeadZone(cSC4View3DWin& v) { return v.draggedPastDeadZone_; }
    // The GUI block AddGUI builds.
    static cIGZWin*& PanelWindow(cSC4View3DWin& v) { return v.panelWindow_; }
    static gz::cIGZWinGen*& PanelInterface(cSC4View3DWin& v) { return v.panelInterface_; }
    static cIGZWin*& ToolbarWindow(cSC4View3DWin& v) { return v.toolbarWindow_; }
    static std::vector<cIGZWin*>& GuiWindows(cSC4View3DWin& v) { return v.guiWindows_; }
    static std::vector<cIGZWin*>* PanelWindows(cSC4View3DWin& v) { return v.panelWindows_; }
    static gz::cIGZWinGen** PanelAttach(cSC4View3DWin& v) { return v.panelAttach_; }
    static gz::cIGZWinProc*& PanelUIWinProc(cSC4View3DWin& v) { return v.panelUIWinProc_; }
    static INewsTickerWindow*& NewsTickerWinProc(cSC4View3DWin& v) { return v.newsTickerWinProc_; }
    static IMySimWindow*& MySimWinProc(cSC4View3DWin& v) { return v.mySimWinProc_; }
    static IBudgetUIWindow*& BudgetUIWinProc(cSC4View3DWin& v) { return v.budgetUIWinProc_; }
    static cIGZWin*& Window470(cSC4View3DWin& v) { return v.window470_; }
    static cIGZWin*& Window478(cSC4View3DWin& v) { return v.window478_; }
    static IGraphsViewWindow*& GraphsViewWinProc(cSC4View3DWin& v) { return v.graphsViewWinProc_; }
    static IBuildingSelectWindow*& BuildingSelectWinProc(cSC4View3DWin& v) { return v.buildingSelectWinProc_; }
    static cIGZWin*& Window4a0(cSC4View3DWin& v) { return v.window4a0_; }
    static cIGZWin*& Window4a8(cSC4View3DWin& v) { return v.window4a8_; }
    static cIGZWin*& Window4b0(cSC4View3DWin& v) { return v.window4b0_; }
    static gz::cIGZWinText*& DateText(cSC4View3DWin& v) { return v.dateText_; }
    static gz::cIGZWinText*& BudgetText(cSC4View3DWin& v) { return v.budgetText_; }
    static gz::cIGZWinText*& PopulationText(cSC4View3DWin& v) { return v.populationText_; }
    static IAdvisorPopupQueue*& AdvisorPopups(cSC4View3DWin& v) { return v.advisorPopups_; }
    static int& CurrentPanel(cSC4View3DWin& v) { return v.currentPanel_; }
};
}  // namespace sc4

namespace {

// ------------------------------------------------------------------------------------------------ GZ fakes
struct FakeCursor final : cIGZCursor {
    int refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
};
struct FakeCursors final : cIGZCursorManager {
    FakeCursor byId;
    std::uint32_t lastLoaded = 0;
    int loadCount = 0;
    cIGZCursor* LoadCursor(std::uint32_t id) override { lastLoaded = id; ++loadCount; return &byId; }
    void SetCursor(cIGZCursor*) override {}
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
};
struct FakeMgr final : cIGZWinMgr {
    cIGZWin* mainWin = nullptr;
    cIGZWin *focus = nullptr, *capture = nullptr;
    FakeCursors cursors;
    int refs = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    cIGZWin* GetMainWindow() override { return mainWin; }
    void AppendToPlotStrategy(cIGZWin*) override {}
    void Plot() override {}
    int posted = 0;
    void PostMessageToTarget(cIGZWin*, const cGZMessage&) override { ++posted; }
    void AddWindowToValidList(cIGZWin*) override {}
    void RemoveWindowFromValidList(cIGZWin*) override {}
    void CleanUpWindowReferences(cIGZWin* w) override { if (focus == w) focus = nullptr; if (capture == w) capture = nullptr; }
    bool DestroyWindow(cIGZWin* w) override {
        if (!w) return false;
        if (w->GetParentWin()) return w->GetParentWin()->ChildRemove(w);
        return true;
    }
    bool IsWindowValid(cIGZWin*) override { return true; }
    cIGZWin* GetWindowFromPoint(int, int) override { return nullptr; }
    void SetCurrentMouseWin(cIGZWin*) override {}
    cIGZWin* GZGetCapture() override { return capture; }
    void GZSetCapture(cIGZWin* w) override { capture = w; }
    void GZReleaseCapture(cIGZWin* w) override { if (capture == w) capture = nullptr; }
    cIGZCursorManager* GetCursorManager() override { return &cursors; }
    cIGZWin* GZGetFocus() override { return focus; }
    void GZSetFocus(cIGZWin* w) override { focus = w; }
    cIGZKeyboard* GetKeyboard() override { return nullptr; }
};
// A window that answers the view-manager interface the view asks for (0x67c5bede).
struct ViewManagerWindow final : cGZWin {
    explicit ViewManagerWindow(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kView3DViewManagerIid) { *out = this; AddRef(); return true; }
        return cGZWin::QueryInterface(iid, out);
    }
};
struct FakeMessageServer final : cIGZMessageServer2 {
    int refs = 0;
    std::vector<std::uint32_t> sent, posted;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return refs ? --refs : 0; }
    bool MessageSend(cIGZMessage2* message) override {
        if (message) { sent.push_back(message->GetType()); Record(message); }
        return true;
    }
    bool MessagePost(cIGZMessage2* message, bool) override {
        if (message) { posted.push_back(message->GetType()); Record(message); }
        return true;
    }
    // The payload of the last message (the messages are freed right after the call, so copy it now).
    void* lastVoid1 = nullptr;
    void* lastVoid2 = nullptr;
    std::uint64_t lastData1 = 0, lastData2 = 0;
    void Record(cIGZMessage2* message) {
        lastVoid1 = lastVoid2 = nullptr;
        lastData1 = lastData2 = 0;
        if (auto* standard = dynamic_cast<cIGZMessage2Standard*>(message)) {
            lastVoid1 = standard->GetVoid1();
            lastVoid2 = standard->GetVoid2();
            lastData1 = standard->GetData1();
            lastData2 = standard->GetData2();
        }
    }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 0; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
};
struct FakeNotification final : INotificationHelper3D {
    int addTypes = 0, addAll = 0, removeAll = 0;
    int lastCount = 0;
    std::uint32_t lastType = 0, firstType = 0;
    void AddMessageTypes(const std::uint32_t* types, int count) override {
        ++addTypes;
        lastCount = count;
        if (types && count > 0) { firstType = types[0]; lastType = types[count - 1]; }
    }
    void AddAllNotifications(cIGZMessageTarget2*) override { ++addAll; }
    void RemoveAllNotifications(cIGZMessageTarget2*) override { ++removeAll; }
};
struct FakeAccelerator final : cIGZWinKeyAccelerator {
    int refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool Init() override { return true; }
    bool Shutdown() override { return true; }
    bool RegisterAccelerator(std::uint32_t key, std::uint32_t command) override { registered.emplace_back(key, command); return true; }
    std::vector<std::pair<std::uint32_t, std::uint32_t>> registered;
    std::uint32_t taken = 0;   // a key of the game's table or a key pack's, its modifiers in bits 16-18
    bool RegisterAccelerator(std::uint32_t, const cGZMessage&) override { return true; }
    bool UnregisterAccelerator(std::uint32_t) override { return true; }
    bool IsAcceleratorPresent(std::uint32_t key, bool withModifiers, bool) override { return taken && key == (withModifiers ? taken : taken & 0xfff8ffffu); }
    bool TestForAccelerator(const cGZMessage&, std::uint32_t&) override { return false; }
    bool TestForAccelerator(const cGZMessage&, cGZMessage&) override { return false; }
    // The overload the view's key path (0x100784ed5) uses: key, modifiers, key-down flag, out command.
    bool TestForAccelerator(std::uint32_t key, std::uint32_t modifiers, bool keyDown, std::uint32_t& command) override {
        lastKey = key;
        lastModifiers = modifiers;
        lastDown = keyDown;
        ++tests;
        if (found) command = 0x4242;
        return found;
    }
    // The view asks the message overload (Windows 0x007f3f4d): the command and its three parameters.
    bool TestForAccelerator(std::uint32_t key, std::uint32_t modifiers, bool keyDown, cGZMessage& result) override {
        const std::lock_guard<std::mutex> lock(mutex);   // both threads may ask; the real one only reads
        lastKey = key;
        lastModifiers = modifiers;
        lastDown = keyDown;
        ++tests;
        const bool bound = found && (!only || key == only);
        if (bound) result = cGZMessage{command, 7, 8, 9};
        return bound;
    }
    int GetKeysForAccelerator(std::uint32_t, std::uint32_t*, std::uint32_t&) override { return 0; }
    bool ProcessAccelerator(const cGZMessage&) override { return false; }
    std::mutex mutex;
    int tests = 0;
    std::uint32_t lastKey = 0, lastModifiers = 0;
    bool lastDown = false, found = false;
    std::uint32_t command = 0x4242, only = 0;   // only: the one key that has the command (0: any)
};
struct FakeCoverage final : ICoverageHelper3D {
    int inits = 0, shutdowns = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    void Init() override { ++inits; }
    void Shutdown() override { ++shutdowns; }
};
struct FakePauseSink final : ISimulatorPauseSink {
    int pauses = 0, resumes = 0, refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    void Pause() override { ++pauses; }
    void Resume() override { ++resumes; }
};
struct FakeProgressScreen final : cIGZUnknown {
    int refs = 0, shutdowns = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (refs) --refs; return refs; }
};
struct FakeRenderer final : IRenderer3D {
    int refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool Init() override { return true; }
    void Shutdown() override { ++shutdowns; }
    void* GetDrawContext() override { return &drawContextMarker; }
    void* GetCamera() override { return nullptr; }
    void ForceFullRedraw() override { ++redraws; }
    void Draw() override { ++draws; }
    bool SetZoom(int zoom) override { lastZoom = zoom; ++zoomCalls; return true; }
    bool ZoomIn() override { ++zoomIn; return zoomInResult; }
    bool ZoomOut() override { ++zoomOut; return zoomOutResult; }
    bool SetRotation(int rotation) override { lastRotation = rotation; ++rotationCalls; return true; }
    bool RotateLeft() override { ++lefts; return true; }
    bool RotateRight() override { ++rights; return true; }
    bool SetZoomAndRotation(int zoom, int rotation) override {
        lastZoom = zoom; lastRotation = rotation; ++zoomAndRotation;
        return true;
    }
    bool PickTerrain(int x, int y, float* out3, bool always, bool arg5) override {
        lastPickX = x; lastPickY = y; pickTerrainAlways = always; pickTerrainArg5 = arg5; ++terrainPicks;
        pickedOnSim = platform::OnSimThread();
        if (!pickTerrainResult) return false;
        out3[0] = 1.5f; out3[1] = 2.5f; out3[2] = 3.5f;
        return true;
    }
    bool Pick(int x, int y, cISC4OccupantFilter*, s3d::cIS3DModelInstance*& model) override {
        lastPickX = x; lastPickY = y; ++picks;
        model = pickResult;
        if (model) model->AddRef();
        return pickResult != nullptr;
    }
    int shutdowns = 0, redraws = 0, draws = 0, zoomCalls = 0, zoomIn = 0, zoomOut = 0, rotationCalls = 0;
    int lefts = 0, rights = 0, zoomAndRotation = 0, terrainPicks = 0, picks = 0;
    int lastZoom = -1, lastRotation = -1, lastPickX = 0, lastPickY = 0;
    bool pickTerrainResult = false, pickTerrainAlways = true, pickTerrainArg5 = false, pickedOnSim = false;
    bool zoomInResult = true, zoomOutResult = true;
    std::uint32_t drawContextMarker = 0;
    s3d::cIS3DModelInstance* pickResult = nullptr;
};
struct FakeModelInstance final : s3d::cIS3DModelInstance {
    int refs = 1, releases = 0;
    cIGZUnknown* owner = nullptr;
    cS3DBoundingBox bounds;
    int worldBounds = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { ++releases; return --refs; }
    cIGZUnknown* GetOwner() override { return owner; }
    void SetOwner(cIGZUnknown*) override {}
    void* GetCustomData() override { return nullptr; }
    void SetCustomData(void*) override {}
    void GetBounds(cS3DBoundingBox& out) override { out = bounds; }
    void GetWorldBounds(cS3DBoundingBox& out) override { out = bounds; ++worldBounds; }
    void GetTransform(cS3DTransform&) override {}
    void SetTransform(const cS3DTransform&) override {}
    bool Pick(cSC4PickContext*) override { return false; }
    int Draw(SC4DrawContext*, bool) override { return 0; }
    int GetProperties() override { return 0; }
    void SetProperties(int) override {}
    s3d::SC4DrawAttributes GetDrawAttributes() const override { return {}; }
    void SetDrawAttributes(const s3d::SC4DrawAttributes&) override {}
    void GetSortValue(std::uint32_t& out) const override { out = 0; }
    s3d::cIS3DResModel* GetResModel() const override { return nullptr; }
};
struct FakeOccupant final : cIGZUnknown {
    int refs = 0;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 0x26bb767e) return false;
        *out = this; AddRef(); return true;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (refs) --refs; return refs; }
};

// ------------------------------------------------------------------------------------------------ the seam doubles
struct FakeCityMouseRouter final : ICityMouseRouter {
    bool active = false, allowEdgeScroll = true, handled = true;
    int calls = 0, lastFlags = 0;
    int mapX = 0, mapY = 0;                       // nonzero: rewrite the point like the city router does
    bool ProcessMouse(int& x, int& y, std::uint32_t flags) override {
        ++calls;
        lastFlags = static_cast<int>(flags);
        if (mapX) x = mapX;
        if (mapY) y = mapY;
        return handled;
    }
    bool IsActive() override { return active; }
    bool AllowsEdgeScroll() override { return allowEdgeScroll; }
};
// The cursor-text callout box (+0x5d0) and its window: CursorTextChanged drives the box's own interface and
// the window's ShowWindow / HideWindow / InvalidateSelfAndParents.
struct BoxWindow final : cGZWin {
    explicit BoxWindow(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    int shows = 0, hides = 0, invalidates = 0;
    void ShowWindow() override { ++shows; cGZWin::ShowWindow(); }
    void HideWindow() override { ++hides; cGZWin::HideWindow(); }
    void InvalidateSelfAndParents() override { ++invalidates; cGZWin::InvalidateSelfAndParents(); }
};
struct FakeCalloutBox final : cISC4WinCalloutBox {
    explicit FakeCalloutBox(cIGZWinMgr* mgr = nullptr) {
        window_ = new BoxWindow(mgr);
        window_->AddRef();
    }
    ~FakeCalloutBox() { if (window_) window_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    cIGZWin* AsIGZWin() override { return window_; }
    void SetBackgroundImage(cIGZBuffer* image, int a, int b) override {
        background = image; ++backgrounds; bgA = a; bgB = b;
    }
    cIGZBuffer* GetBackgroundImage() const override { return background; }
    void SetTitle(const cIGZString& text) override { line1 = text.ToChar(); ++line1Sets; }
    const cIGZString& GetTitle() const override { return title_; }
    void SetText(const cIGZString& text) override { line2 = text.ToChar(); ++line2Sets; }
    const cIGZString& GetText() const override { return text_; }
    void SetTitleFontStyle(std::uint32_t style) override { titleFont = style; }
    void SetTextFontStyle(std::uint32_t style) override { textFont = style; }
    void SetIcon(cIGZBuffer* image) override { icon = image; ++iconSets; }
    cIGZBuffer* GetIcon() const override { return icon; }
    void SetIconMeter(cIGZBuffer*, std::uint32_t, float) override {}
    void SetPointOfInterest(const cRZPoint& value) override { point = value; ++positions; }
    const cRZPoint& GetPointOfInterest() const override { return point; }
    void SetAvoidanceRect(const cRZRect&) override {}
    const cRZRect& GetAvoidanceRect() const override { return avoidance_; }
    void SetConstraintRect(const cRZRect&) override {}
    const cRZRect& GetConstraintRect() const override { return constraint_; }

    int refs = 0;
    BoxWindow* window_ = nullptr;
    cIGZBuffer* background = nullptr;
    cIGZBuffer* icon = nullptr;
    int backgrounds = 0, bgA = 0, bgB = 0;
    std::string line1, line2;
    cRZString title_, text_;
    cRZPoint point;
    cRZRect avoidance_, constraint_;
    std::uint32_t titleFont = 0, textFont = 0;
    int positions = 0, line1Sets = 0, line2Sets = 0, iconSets = 0;
};
bool HasCityAlone() { return platform::OnMainThread() && platform::OwnsCityLock() && platform::CityLockData().parkDepth > 0; }
struct FakeTerrainEditor final : ITerrainEditor {
    int alone = 0;   // ChangeTerrainLevel's calls with the simulation stopped
    float height = 0.0f;
    int type = 3;
    int heights = 0, heightsAt = 0, typeSets = 0, mode158 = 0, mode160 = 0, cancels = 0, activeFlags = 0;
    int brushCalls = 0, brush = -1, brushResultType = 0x77;
    bool brushResult = true;
    bool activeFlag = false;
    float TerrainHeight(float, float) override { ++heights; return height; }
    float TerrainHeightAt(float, float) override { ++heightsAt; return height + 1.0f; }
    void SetTerrainType(int value) override { type = value; ++typeSets; }
    int TerrainType() override { return type; }
    void CreateFlatAreas(bool smoothen) override { mode158 = smoothen ? 1 : 0; }
    void CreateShoreCliffs(bool redisplay) override { mode160 = redisplay ? 1 : 0; }
    float DefaultRaiseLowerAmount() override { ++cancels; return 10.0f; }
    void ChangeTerrainLevel(bool raise, float) override { activeFlag = raise; ++activeFlags; alone += HasCityAlone(); }
    bool TerrainTypeForBrush(int value, std::uint32_t& out) override {
        ++brushCalls;
        brush = value;
        out = static_cast<std::uint32_t>(brushResultType);
        return brushResult;
    }
};
struct FakeAnimationRecorder final : cGZWin {
    explicit FakeAnimationRecorder(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    int refs = 0, childAdds = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { ++refs; return static_cast<std::uint32_t>(refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
};


// The tool base class' Init talks to the view-input service locator.
struct FakeViewInputView final : IViewInputView {
    int refs = 0, ends = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { if (refs) --refs; return refs; }
    void EndInput(int) override { ++ends; }
    cSC4ViewInputControl* TopControl() override { return nullptr; }
};
struct FakeViewInputHost final : IViewInputHost {
    FakeViewInputView view;
    cIGZWinMgr* manager = nullptr;
    int sounds = 0;
    IViewInputView* View3D() override { return &view; }
    cIGZWinMgr* WindowManager() override { return manager; }
    void PlaySound(int, std::uint32_t) override { ++sounds; }
};

// A buffer (the toolbar skin, the callout background, the cursor icon, the cost indicator's 0x80x0x20 target).
struct FakeBuffer final : cIGZBuffer {
    int refs = 0;
    std::uint32_t width = 0x80, height = 0x20, transparency = 0;
    int inits = 0, transparencySets = 0;
    cRZRect area{0, 0, 0x80, 0x20};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool Init(std::uint32_t w, std::uint32_t h, cGZBufferColorType) override {
        width = w; height = h; area = cRZRect{0, 0, static_cast<int>(w), static_cast<int>(h)}; ++inits; return true;
    }
    bool Shutdown() override { return true; }
    bool Uninitialize() override { return true; }
    bool Lock(eLockFlags) override { return true; }
    bool Unlock(eLockFlags) override { return true; }
    bool IsLocked() const override { return false; }
    std::uint32_t Width() const override { return width; }
    std::uint32_t Height() const override { return height; }
    const cRZRect* GetBufferArea() const override { return &area; }
    void GetBufferArea(cRZRect& out) const override { out = area; }
    std::uint32_t GetMemoryUsage() const override { return 0; }
    cGZBufferColorType GetColorType() const override { return cGZBufferColorType{1}; }
    void GetColorType(cGZBufferColorType& out) const override { out = cGZBufferColorType{1}; }
    std::uint32_t GetBitsPerPixel() const override { return 32; }
    std::uint32_t GetBytesPerPixel() const override { return 4; }
    bool Fill(std::uint32_t, const cRZRect&, const cRZRect*) override { return true; }
    bool Fill(std::uint32_t, int, int, int, int, const cRZRect*) override { return true; }
    bool Fill(std::uint32_t, const cRZRect*) override { return true; }
    std::uint32_t GetPixel(std::uint32_t, std::uint32_t) const override { return 0; }
    void SetPixel(std::uint32_t, std::uint32_t, std::uint32_t) override {}
    void SetTransparency(std::uint32_t color) override { transparency = color; ++transparencySets; }
    bool GetTransparency() const override { return transparency != 0; }
    bool IsPixelTransparent(std::uint32_t, std::uint32_t) override { return false; }
    bool GetTransparentColor(std::uint32_t& color) const override { color = transparency; return true; }
    void RemoveTransparency() override {}
    bool DrawLine(int, int, int, int, int, std::uint32_t) override { return true; }
    bool Blt(cIGZBuffer*, const cRZRect&, const cRZRect&, const cRZRect*) override { return true; }
    std::uint32_t ConvertRGBValueToNative(std::uint8_t r, std::uint8_t g, std::uint8_t b) override {
        return (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) | b;
    }
    bool ConvertNativeValueToRGB(std::uint32_t, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        r = g = b = 0; return true;
    }
    std::uint32_t ConvertRGBAValueToNative(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t) override {
        return ConvertRGBValueToNative(r, g, b);
    }
    bool ConvertNativeValueToRGBA(std::uint32_t, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& a) override {
        r = g = b = a = 0; return true;
    }
    void* GetColorSurfaceBits() override { return nullptr; }
    std::uint32_t GetColorSurfaceStride() override { return 0; }
    std::uint32_t GetChangeCounter() override { return 0; }
    cIGZBufferHardwareCache* GetHardwareCache() override { return nullptr; }
    bool SetHardwareCache(cIGZBufferHardwareCache*) override { return true; }
    bool IsReady() override { return true; }
};

// The cost indicator's cGZWinBMP window.
struct FakeBmpWindow final : cGZWin, gz::cIGZWinBMP {
    explicit FakeBmpWindow(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    cIGZBuffer* bmp = nullptr;
    std::uint32_t flags = 0;
    int setBmps = 0, imageAreas = 0;
    cRZRect imageArea;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == gz::kGZIID_cIGZWinBMP) { *out = static_cast<gz::cIGZWinBMP*>(this); AddRef(); return true; }
        return cGZWin::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return this; }
    void SetBMP(cIGZBuffer* buffer) override { bmp = buffer; ++setBmps; }
    bool GetBMP(std::uint32_t, void** out) const override { if (!bmp) return false; *out = bmp; return true; }
    void SetAlphaBlending(bool, float) override {}
    void GetAlphaBlending(bool& enable, float& alpha) const override { enable = false; alpha = 0.5f; }
    void SetImageArea(const cRZRect& area) override { imageArea = area; ++imageAreas; }
    void GetImageArea(cRZRect& area) const override { area = imageArea; }
    bool GetWinBMPFlag(int flag) const override { return (flags & static_cast<std::uint32_t>(flag)) != 0; }
    void SetWinBMPFlag(int flag, bool on) override {
        if (on) flags |= static_cast<std::uint32_t>(flag); else flags &= ~static_cast<std::uint32_t>(flag);
    }
};

// A script window: a cGZWin that also answers cIGZWinGen (every panel window AddGUI creates).
struct FakeGenWindow final : cGZWin, gz::cIGZWinGen {
    explicit FakeGenWindow(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == gz::kGZIID_cIGZWinGen || iid == 0x5386d516) {
            *out = static_cast<gz::cIGZWinGen*>(this);
            AddRef();
            return true;
        }
        return cGZWin::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return this; }
    std::uint32_t GetCLSID() const override { return 0; }
    bool GetWinGenFlag(int) const override { return false; }
    bool SetWinGenFlag(int, bool) override { return true; }
    bool SetWinProc(gz::cIGZWinProc* proc) override { winProc = proc; ++winProcs; return true; }
    gz::cIGZWinProc* GetWinProc() const override { return winProc; }
    bool GetWinProcAs(std::uint32_t, void**) const override { return false; }
    bool GetUserArea(cRZRect& out) const override { out = {}; return true; }
    bool SetUserArea(const cRZRect& area) override { userArea = area; ++userAreas; return true; }
    bool SetBackgroundBitmap(gz::BGBltType, cIGZBuffer*) override { return true; }
    bool GetBackgroundBitmap(gz::BGBltType&, cIGZBuffer*&) const override { return false; }
    bool SetBackgroundBitmap(cIGZBuffer*) override { return true; }
    bool GetBackgroundBitmap(cIGZBuffer** out) const override { *out = nullptr; return true; }
    bool SetBackgroundBlitType(gz::BGBltType) override { return true; }
    bool GetBackgroundBlitType(gz::BGBltType& type) const override { type = gz::kBGTiled; return true; }
    bool SetUserData(std::uint32_t, std::uint32_t) override { return true; }
    bool GetUserData(std::uint32_t, std::uint32_t& value) const override { value = 0; return true; }
    bool SetUserData(std::uint32_t) override { return true; }
    std::uint32_t GetUserData() const override { return 0; }
    void SetUserData(std::uint32_t, cIGZUnknown*) override {}
    bool GetUserData(std::uint32_t, std::uint32_t, void**) override { return false; }
    void RemoveUserData(std::uint32_t) override {}
    bool SetGutters(std::uint8_t, std::uint8_t) override { return true; }
    bool GetGutters(int& x, int& y) override { x = y = 0; return true; }
    void SetGutters(std::int8_t, std::int8_t, std::int8_t, std::int8_t) override {}
    bool GetGutters(int& l, int& t, int& r, int& b) const override { l = t = r = b = 0; return true; }
    bool AddColorBar(int, int, int, const cRZRect&) override { return true; }
    void AddDividerH(int, int) override {}
    bool RemoveColorBar(int) override { return true; }
    gz::cIGZWinProc* winProc = nullptr;
    cRZRect userArea;
    int winProcs = 0, userAreas = 0;
};

// The compass window: a cGZWin that answers cISC4WinAlertBorder.
struct FakeCompassWindow final : cGZWin, cISC4WinAlertBorder {
    explicit FakeCompassWindow(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    cIGZBuffer* image = nullptr;
    int images = 0;
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cISC4WinAlertBorder) { *out = static_cast<cISC4WinAlertBorder*>(this); AddRef(); return true; }
        return cGZWin::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return this; }
    void SetImage(cIGZBuffer* buffer) override { image = buffer; ++images; }
};

// The window procedures AddGUI allocates through the host.
struct FakePanelUIProc final : gz::cIGZWinProc {
    int refs = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
};
struct FakeNewsTicker final : INewsTickerWindow {
    int refs = 0, inits = 0, shows = 0, hides = 0;
    gz::cIGZWinGen* window = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool Init(gz::cIGZWinGen* value) override { window = value; ++inits; return true; }
    void ShowTicker() override { ++shows; }
    void HideTicker() override { ++hides; }
};
struct FakeMySimProc final : IMySimWindow {
    int refs = 0, inits = 0, shows = 0, hides = 0;
    gz::cIGZWinGen* panel = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool HearsFree(const cGZMessage&) const override { return true; }
    void Init() override { ++inits; }
    void Show() override { ++shows; }
    void Hide() override { ++hides; }
};
struct FakeBudgetProc final : IBudgetUIWindow {
    int refs = 0, inits = 0, shows = 0, hides = 0;
    bool visible = false;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    void Init() override { ++inits; }
    void ShowWindow() override { ++shows; visible = true; }
    void HideWindow() override { ++hides; visible = false; }
    bool IsVisible() override { return visible; }
};
struct FakeGraphsProc final : IGraphsViewWindow {
    int refs = 0, inits = 0, shows = 0, hides = 0, graphTypes = 0;
    std::uint32_t lastGraphType = 0;
    bool visible = false;
    cIGZWin* window = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool Init() override { ++inits; return true; }
    void ShowWindow() override { ++shows; visible = true; }
    void HideWindow() override { ++hides; visible = false; }
    bool IsVisible() override { return visible; }
    void ShowGraphType(std::uint32_t option) override { lastGraphType = option; ++graphTypes; }
};
struct FakeBuildingSelectProc final : IBuildingSelectWindow {
    int refs = 0, inits = 0, shows = 0, hides = 0;
    bool visible = false;
    cIGZWin* window = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool Init() override { ++inits; return true; }
    void ShowWindow() override { ++shows; visible = true; }
    void HideWindow() override { ++hides; visible = false; }
    bool IsVisible() override { return visible; }
};
struct FakeAdvisorQueue final : IAdvisorPopupQueue {
    int refs = 0, inits = 0, shutdowns = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    bool Init() override { ++inits; return true; }
    bool Shutdown() override { ++shutdowns; return true; }
};
struct FakeAdvisorWindow final : IAdvisorWindow {
    int refs = 0, shows = 0, hides = 0;
    bool visible = false;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(refs > 0 ? --refs : 0); }
    void ShowAdvisorWindow() override { ++shows; visible = true; }
    void HideAdvisorWindow() override { ++hides; visible = false; }
    bool IsAdvisorWindowVisible() override { return visible; }
};
// The simulator's pause pair plus the speed / paused getters UpdateSpeedButtons reads.
struct FakeSpeedSimulator final : ISimulatorPauseSink {
    int refs = 1, pauses = 0, resumes = 0;
    int speed = 1;
    bool paused = false;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
    void Pause() override { ++pauses; }
    void Resume() override { ++resumes; }
    int Speed() override { return speed; }
    bool IsPaused() override { return paused; }
    int userPauses = 0, userResumes = 0, speedSets = 0;
    void UserPause() override { ++userPauses; paused = true; }
    void UserResume() override { ++userResumes; paused = false; }
    void SetSpeed(int value) override { ++speedSets; speed = value; }
};

// A toggle button the panel helpers can find (gz::kGZIID_cIGZWinBtn): it records the toggle state.
struct FakePanelButton final : cGZWin, gz::cIGZWinBtn {
    explicit FakePanelButton(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == gz::kGZIID_cIGZWinBtn) { *out = static_cast<gz::cIGZWinBtn*>(this); AddRef(); return true; }
        return cGZWin::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return static_cast<cIGZWin*>(static_cast<cGZWin*>(this)); }
    bool GetBtnFlag(int flag) const override { return (flags & flag) != 0; }
    bool SetBtnFlag(int flag, bool on) override { if (on) flags |= flag; else flags &= ~flag; return true; }
    bool ToggleOn() override { flags |= gz::kBtnOn; ++toggles; return true; }
    bool ToggleOff() override { flags &= ~gz::kBtnOn; ++toggles; return true; }
    bool IsOn() const override { return (flags & gz::kBtnOn) != 0; }
    bool SetChecked(bool checked) override { return SetBtnFlag(gz::kBtnOn, checked); }
    bool IsChecked() const override { return IsOn(); }
    int GetStyle() override { return lastStyle; }
    bool SetStyle(int style, cIGZBuffer* image, const cRZRect* area) override {
        lastStyle = style;
        lastImage = image;
        hasArea = area != nullptr;
        if (area) lastArea = *area;
        ++styles;
        return true;
    }
    bool SetButtonStyle(int) override { return true; }
    int GetImageW() const override { return 1; }
    int GetImageH() const override { return 1; }
    bool GetImageArea(cRZRect& out) const override { out = area; return true; }
    bool SetBuffer(cIGZBuffer*) override { return true; }
    bool GetBuffer(cIGZBuffer*& out) const override { out = image; return true; }
    bool SetFont(gz::IWinButtonFont*) override { return true; }
    bool SetFontStyle(std::uint32_t) override { return true; }
    bool GetFontStyle(std::uint32_t& style) override { style = 0; return true; }
    bool SetFontColor(int, std::uint32_t) override { return true; }
    bool GetFontColor(int, std::uint32_t& native) const override { native = 0; return true; }
    bool SetFontColor(int, gz::cRZColor) override { return true; }
    bool GetFontColor(int, gz::cRZColor&) const override { return true; }
    bool ClearFontColor(int) override { return true; }
    bool SetCaptionStyle(int) override { return true; }
    bool GetCaptionStyle(int& style) const override { style = 0; return true; }
    bool SetGutters(std::uint8_t, std::uint8_t) override { return true; }
    bool GetGutters(int& x, int& y) const override { x = y = 0; return true; }
    bool SetGutters(std::uint8_t, std::uint8_t, std::uint8_t, std::uint8_t) override { return true; }
    bool GetGutters(int& l, int& t, int& r, int& b) const override { l = t = r = b = 0; return true; }
    bool FitSizeToContent() override { return true; }
    bool GetMinMaxInfo(cRZRect& out) override { out = {1, 1, 1, 1}; return true; }
    bool SetTipText(const cIGZString&) override { return true; }
    bool GetTipText(cIGZString&) const override { return true; }
    bool ClearTipText() override { return true; }
    bool SetTipPlacementType(int) override { return true; }
    bool GetTipPlacementType(int& type) const override { type = 0; return true; }
    bool SetTipPlacementOffsets(int, int) override { return true; }
    bool GetTipPlacementOffsets(int& x, int& y) const override { x = y = 0; return true; }
    bool SetTipColor(int, std::uint8_t, std::uint8_t, std::uint8_t) override { return true; }
    bool GetTipColor(int, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) const override { r = g = b = 0; return true; }
    void Flash(std::uint32_t, std::uint32_t) override {}
    bool SetSoundID(int, std::uint32_t) override { return true; }
    std::uint32_t GetSoundID(int) const override { return 0; }
    int flags = 0, toggles = 0;
    int lastStyle = 0, styles = 0;
    bool hasArea = false;
    cRZRect lastArea{0, 0, 0, 0};
    cRZRect area{0, 0, 0, 0};
    cIGZBuffer* image = nullptr;
    cIGZBuffer* lastImage = nullptr;
};

// ------------------------------------------------------------------------------------------------ the host
int gDataViewHolds = 0;   // HoldDataView's balance
struct FakeHost final : IView3DWinHost {
    void HoldDataView(bool hold) override { CHECK(platform::OwnsCityLock()); gDataViewHolds += hold ? 1 : -1; }
    std::thread::id viewSavedOn;   // the view's record was asked for, for a save
    bool ViewObjectsToSave(cIGZSerializable*&, cIGZSerializable*&, cIGZSerializable*&, cIGZSerializable*&) override {
        viewSavedOn = std::this_thread::get_id();
        return false;
    }
    FakeMessageServer server;
    FakeNotification notifications;
    FakeAccelerator accelerator;
    FakeCoverage coverage;
    FakePauseSink pauseSink;
    FakeProgressScreen progress;
    std::uint8_t preferences[0x1734] = {};
    bool cityExists = false, cheatPresent = false, lotPlop = false, cityObliterated = false;
    int virtualZoomLimit = 5;
    int onView3DCreate = 0, onView3DShutdown = 0;
    std::vector<std::uint32_t> registeredCheats, unregisteredCheats;
    std::vector<std::string> registeredCheatStrings;
    int addTargets = 0, removeTargets = 0, registerTables = 0, unregisterTables = 0;
    int lotConfigShutdowns = 0, modelMakerShutdowns = 0, cameraShutdowns = 0;
    int validationShutdowns = 0, progressShutdowns = 0;
    std::vector<std::uint32_t> gameMessages;
    int lightingHighlights = 0, lightingRestores = 0;
    bool popupSafe = false, popupEnabled = false;
    std::uint32_t frameCounter = 0x1234;
    int hoverUpdates = 0;
    int frameMarkers = 0;
    std::uint32_t lastFrameMarker = 0;
    std::vector<std::uint32_t> cheatRuns;
    std::vector<std::string> cheatTexts;
    int catalogInvokes = 0;
    std::uint32_t catalogItem = 0, catalogParam = 0;
    bool catalogFlag = false;
    int acceleratorCommands = 0;
    std::function<void()> onAccelerator;
    std::uint32_t lastAcceleratorCommand = 0;
    int uiFilters = 0, urlHandles = 0;
    bool urlResult = false;
    // The new seams.
    FakeCityMouseRouter router;
    FakeCalloutBox cursorWindow;
    FakeTerrainEditor terrain;
    bool canZone = true, gsSelfScroll = false;
    int progressInits = 0, progressCaptions = 0, lastCaptionId = -1;
    std::string lastCaption;
    FakeAnimationRecorder* recorder = nullptr;
    int recordingSetups = 0;
    std::string recordingDirectory;
    int terrainDialogs = 0;
    std::vector<int> dialogResult;              // what RunChangeTerrainDialog leaves in `type`
    int globalTerrainSounds = 0;
    cSC4ViewInputControl* toolToCreate = nullptr;
    std::vector<std::uint32_t> toolTypes;
    std::vector<bool> toolFlags;
    int cityScrollSets = 0, lastScrollX = 0, lastScrollY = 0;
    int contourAdds = 0, contourRemoves = 0, lastContourRemoved = 0, nextContour = 0x99;
    bool projectResult = true;
    cS3DVector3 projectedPoint;
    // In the game both accessors answer the one render-property object (SL::spRenderProperties and
    // cISC4App vslot 0x160 are the same instance).
    cSC4RenderProperties globalProperties;

    cIGZMessageServer2* MessageServer2() override { return &server; }
    std::uint8_t* Preferences() override { return preferences; }
    bool CityExists() override { return cityExists; }
    void PostGameMessage(std::uint32_t type) override { gameMessages.push_back(type); }
    INotificationHelper3D* NotificationHelper() override { return &notifications; }
    void RegisterCommandTable() override { ++registerTables; }
    void UnregisterCommandTable() override { ++unregisterTables; }
    void AddCheatCodeTarget(cIGZWin*) override { ++addTargets; }
    void RemoveCheatCodeTarget(cIGZWin*) override { ++removeTargets; }
    bool RegisterCheatCode(std::uint32_t id, const char* text) override {
        registeredCheats.push_back(id);
        registeredCheatStrings.push_back(text ? text : "");
        return true;
    }
    bool UnregisterCheatCode(std::uint32_t id) override { unregisteredCheats.push_back(id); return true; }
    bool CheatCodeManagerPresent() override { return cheatPresent; }
    bool LotPlopCheatsEnabled() override { return lotPlop; }
    cIGZWinKeyAccelerator* CreateKeyAccelerator() override { accelerator.AddRef(); return &accelerator; }
    cSC4RenderProperties* GlobalRenderProperties() override { return &globalProperties; }
    cSC4RenderProperties* AppRenderProperties() override { return &globalProperties; }
    void SetScrollLightingHighlight() override { ++lightingHighlights; }
    void RestoreLighting() override { ++lightingRestores; }
    int VirtualZoomLimit() override { return virtualZoomLimit; }
    bool CityBeingObliterated() override { return cityObliterated; }
    cIGZUnknown* CreateProgressScreen(cIGZWin*, const cRZRect&, bool) override { return &progress; }
    void InitProgressScreen(cIGZUnknown*) override { ++progressInits; }
    void SetProgressCaption(cIGZUnknown*, int id, const cIGZString& text) override {
        ++progressCaptions;
        lastCaptionId = id;
        lastCaption = text.ToChar();
    }
    bool UserDataDirectory(cIGZString& out) override {
        out.AssignFromCString("/Users/test/SimCity 4");
        return true;
    }
    // The panel / GUI seams.
    std::string cityName = "Testville";
    int visualTimeMode = 0;
    int population = 123456;
    std::int64_t funds = 1234;
    int numberFormats = 0, moneyFormats = 0;
    std::string lastFormatted;
    std::uint32_t lastNative = 0;
    int budgetOpenCalls = 0, budgetRefreshes = 0;
    bool budgetOpen = false;
    int newsShutdowns = 0, mysimShutdowns = 0, budgetShutdowns = 0, graphsShutdowns = 0;
    int buildingShutdowns = 0;
    void GetCityName(cIGZString& out) override { out.AssignFromCString(cityName.c_str()); }
    int VisualTimeMode() override { return visualTimeMode; }
    int clockChanges = 0, postCityInits = 0;
    std::uint32_t clockHour = 13, clockMinute = 25, shownHour = 99, shownMinute = 99;
    bool ClockTime(std::uint32_t& hour, std::uint32_t& minute) override { hour = clockHour; minute = clockMinute; return true; }
    void ClockChanged(std::uint32_t hour, std::uint32_t minute) override { ++clockChanges; shownHour = hour; shownMinute = minute; }
    void PostCityInit() override { ++postCityInits; }
    void SetDayNightMode(int mode) override { visualTimeMode = mode; }
    std::string cityWorks;   // what the leftover buttons ask of the city, and on which thread (TestLeftoverButtons)
    void CityWork(const char* what) { cityWorks += platform::OnSimThread() ? "s:" : platform::OwnsCityLock() ? "m:" : "no city:"; cityWorks += what; }
    void GoToNextDisaster() override { CityWork("disaster "); }
    void ShowMyStreetSim() override { CityWork("street "); }
    bool AnimationSystemPaused() override { return cityWorks.ends_with("animation "); }
    void PauseAnimationSystem(bool pause) override { CityWork(pause ? "animation " : "goes on "); }
    void StepAnimationSystem() override { CityWork("picture "); }
    void RunPreferencesDialog(int which) override { CityWork(which == 0 ? "game " : which == 1 ? "video " : "audio "); }
    int CityPopulation() override { return population; }
    std::int64_t CityFunds() override { heldReads += notices == 1; return funds; }
    void FiguresNotice(bool begin) override { notices += begin ? 1 : -1; }
    int notices = 0, heldReads = 0;
    void FormatNumber(std::int64_t value, cIGZString& out) override {
        ++numberFormats;
        lastFormatted = std::to_string(value);
        out.AssignFromCString(lastFormatted.c_str());
    }
    void MakeMoneyString(std::int64_t value, cIGZString& out) override {
        ++moneyFormats;
        lastFormatted = "$" + std::to_string(value);
        out.AssignFromCString(lastFormatted.c_str());
    }
    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override {
        lastNative = (static_cast<std::uint32_t>(r) << 16) | (static_cast<std::uint32_t>(g) << 8) | b;
        return lastNative;
    }
    bool BudgetDialogOpen(cIGZUnknown*) override { ++budgetOpenCalls; return budgetOpen; }
    void RefreshBudgetDialog(cIGZUnknown*) override { ++budgetRefreshes; }
    void ShutdownNewsTickerWinProc(cIGZUnknown*) override { ++newsShutdowns; }
    void ShutdownMySimWinProc(cIGZUnknown*) override { ++mysimShutdowns; }
    void ShutdownBudgetUIWinProc(cIGZUnknown*) override { ++budgetShutdowns; }
    void ShutdownGraphsViewWinProc(cIGZUnknown*) override { ++graphsShutdowns; }
    void ShutdownBuildingSelectWinProc(cIGZUnknown*) override { ++buildingShutdowns; }
    // ---- AddGUI's construction seams (0x1007892fc and its callees)
    std::map<std::uint32_t, cIGZWin*> scriptWindows;                 // by window id
    std::function<cIGZWin*(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t)> realWindows;   // set: the game's own, with their procedures
    std::vector<std::pair<cGZPersistResourceKey, std::uint32_t>> scriptRequests;
    std::map<std::uint32_t, cIGZBuffer*> images;                     // by instance
    std::vector<std::uint32_t> imageRequests;
    int toolbarButtons = 0, compassWindows = 0, compassAttaches = 0, mapViewInits = 0;
    std::vector<std::uint32_t> localisedStrings;
    FakePanelUIProc* panelProc = nullptr;
    FakeNewsTicker* newsProc = nullptr;
    FakeMySimProc* mySimProc = nullptr;
    FakeBudgetProc* budgetProc = nullptr;
    FakeGraphsProc* graphsProc = nullptr;
    FakeBuildingSelectProc* buildingProc = nullptr;
    FakeAdvisorQueue* advisorQueue = nullptr;
    FakeAdvisorWindow advisorWindow;
    FakeSpeedSimulator speedSimulator;
    FakeBmpWindow* bmpWindow = nullptr;
    FakeCompassWindow* compassWindow = nullptr;
    FakePanelButton* toolbarButton = nullptr;
    int imageBuffers = 0;
    std::vector<FakeBuffer*> createdBuffers;   // owned here: the view only holds counted references
    bool disasterAlert = false, situationAlert = false, simulatorPaused = false;
    bool keysDown[0x20] = {};
    std::vector<std::uint32_t> commands;
    int establishDialogs = 0;
    bool establishDialog = true;

    // The four nSC4UI helpers AddGUI runs around every script window (they are recovered in SC4UI.cpp, which
    // this test links; the view reaches them through the host like every other outside call).
    std::uint32_t GetWindowChildrenSet(cIGZWin* window, std::set<cIGZWin*>& children) override {
        return nSC4UI::GetWindowChildrenSet(window, children);
    }
    std::uint32_t GetWindowChildrenNotInSet(cIGZWin* window, const std::set<cIGZWin*>& excluded,
                                            std::set<cIGZWin*>& out) override {
        return nSC4UI::GetWindowChildrenNotInSet(window, excluded, out);
    }
    void AlignWindowSetToWindow(const std::set<cIGZWin*>& windows, cIGZWin* parent) override {
        nSC4UI::AlignWindowSetToWindow(windows, parent);
    }
    void ClearAcceptFocusFlagRecursive(cIGZWin* window) override { nSC4UI::ClearAcceptFocusFlagRecursive(window); }

    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) override {
        scriptRequests.emplace_back(key, id);
        if (realWindows) return realWindows(key, parent, id);
        auto it = scriptWindows.find(id);
        if (it == scriptWindows.end() || !it->second) return nullptr;
        if (parent) parent->ChildAdd(it->second);
        it->second->AddRef();
        return it->second;
    }
    bool CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id,
                                std::uint32_t iid, void** out) override {
        cIGZWin* window = CreateWindowFromScript(key, parent, id);
        if (!window) return false;
        const bool ok = window->QueryInterface(iid, out);
        window->Release();                     // QueryInterface kept its own reference
        return ok;
    }
    cIGZBuffer* LoadImageBuffer(std::uint32_t, std::uint32_t, std::uint32_t instance) override {
        imageRequests.push_back(instance);
        auto it = images.find(instance);
        if (it == images.end()) return nullptr;
        it->second->AddRef();
        return it->second;
    }
    cIGZWinMgr* windowManager = nullptr;
    cIGZWin* CreateToolbarButton() override {
        ++toolbarButtons;
        if (!toolbarButton) { toolbarButton = new FakePanelButton(windowManager); toolbarButton->AddRef(); }
        return toolbarButton;
    }
    cIGZWin* CreateCompassWindow() override {
        ++compassWindows;
        if (!compassWindow) { compassWindow = new FakeCompassWindow(windowManager); compassWindow->AddRef(); }
        return compassWindow;
    }
    bool missionManager = false;
    MissionPanelState missionState;
    bool MissionPanelStateNow(MissionPanelState& out) override {
        if (!missionManager) return false;
        out = missionState;
        out.hasCondition = false;
        return true;
    }
    int missionTexts = 0;
    void MissionPanelTexts(MissionPanelState& out) override {
        CHECK(platform::OwnsCityLock());
        ++missionTexts;
        out = missionState;
    }
    void LocalisedString(std::uint32_t, std::uint32_t instance, cRZString& out) override {
        localisedStrings.push_back(instance);
        out.AssignFromCString("Show panel");
    }
    gz::cIGZWinProc* CreatePanelUIWinProc() override {
        if (realWindows) {
            auto* proc = new cSC4PanelUIWinProc();
            proc->AddRef();
            return proc;
        }
        if (!panelProc) { panelProc = new FakePanelUIProc(); panelProc->AddRef(); }
        return panelProc;
    }
    INewsTickerWindow* CreateNewsTickerWinProc() override {
        if (!newsProc) { newsProc = new FakeNewsTicker(); newsProc->AddRef(); }
        return newsProc;
    }
    IMySimWindow* CreateMySimWinProc(gz::cIGZWinGen* panel) override {
        if (realWindows) {
            auto* window = new native::MySimWindow(new cSC4MySimWinProc(panel));   // as app/NativeCityUi.cpp
            window->AddRef();
            return window;
        }
        if (!mySimProc) { mySimProc = new FakeMySimProc(); mySimProc->AddRef(); }
        mySimProc->panel = panel;
        return mySimProc;
    }
    IBudgetUIWindow* CreateBudgetUIWinProc() override {
        if (!budgetProc) { budgetProc = new FakeBudgetProc(); budgetProc->AddRef(); }
        return budgetProc;
    }
    IGraphsViewWindow* CreateGraphsViewWinProc(cIGZWin* window) override {
        if (!graphsProc) { graphsProc = new FakeGraphsProc(); graphsProc->AddRef(); }
        graphsProc->window = window;
        return graphsProc;
    }
    IBuildingSelectWindow* CreateBuildingSelectWinProc(cIGZWin* window) override {
        if (!buildingProc) { buildingProc = new FakeBuildingSelectProc(); buildingProc->AddRef(); }
        buildingProc->window = window;
        return buildingProc;
    }
    IAdvisorPopupQueue* CreateAdvisorPopupTracker() override {
        if (!advisorQueue) { advisorQueue = new FakeAdvisorQueue(); advisorQueue->AddRef(); }
        return advisorQueue;
    }
    void AttachCompassWinProc(gz::cIGZWinGen*) override { ++compassAttaches; }
    cISC4WinCalloutBox* CreateCalloutBox() override { cursorWindow.AddRef(); return &cursorWindow; }
    gz::cIGZWinBMP* CreateWinBMP() override {
        if (!bmpWindow) { bmpWindow = new FakeBmpWindow(windowManager); bmpWindow->AddRef(); }
        return bmpWindow;
    }
    void InitMapView(cIGZWin*) override { ++mapViewInits; }
    bool IsKeyDownNow(std::uint32_t key) override { return key < 0x20 && keysDown[key]; }
    std::function<void()> onCommand;
    void ExecuteCommand(std::uint32_t command) override { commands.push_back(command); if (onCommand) onCommand(); }
    std::vector<int> dispatchTools;
    cSC4ViewInputControl* CreateDispatchTool(int type) override { dispatchTools.push_back(type); buttonTools.push_back(type); return toolToCreate; }
    bool ShowEstablishCityDialog() override { ++establishDialogs; return establishDialog; }
    bool DisasterAlertActive() override { return disasterAlert; }
    bool SituationAlertActive() override { return situationAlert; }
    bool SimulatorPaused() override { return simulatorPaused; }
    IAdvisorWindow* AdvisorWindow() override { advisorWindow.AddRef(); return &advisorWindow; }
    cIGZBuffer* CreateImageBuffer() override {
        ++imageBuffers;
        if (!imageBuffers) return nullptr;
        auto* buffer = new FakeBuffer();
        createdBuffers.push_back(buffer);
        buffer->AddRef();
        return buffer;
    }
    cIGZWin* CreateWinAnimationRecorder() override {
        if (!recorder) return nullptr;
        recorder->AddRef();
        return recorder;
    }
    void RecorderSetAnimationOutputDirectory(cIGZWin*, const cIGZString& directory, bool) override {
        ++recordingSetups;
        recordingDirectory = directory.ToChar();
    }
    ICityMouseRouter* CityMouseRouter() override { return &router; }
    std::vector<BuildingRow> rows;   // what the city lists for a palette of buildings
    std::set<std::uint32_t> rowsExclude;
    int rowAsks = 0;
    bool ordinance = false, ordinanceOnSim = false, rowsOnSim = false;
    bool OrdinanceOn(std::uint32_t) override { ordinanceOnSim = platform::OnSimThread(); return ordinance; }
    std::vector<BuildingRow> BuildingRows(const std::set<std::uint32_t>&, const std::set<std::uint32_t>& exclude, bool, const submenus::Request&) override {
        ++rowAsks;
        rowsOnSim = platform::OnSimThread();
        rowsExclude = exclude;
        return rows;
    }
    std::optional<std::vector<BuildingRow>> vehicles;
    std::vector<std::uint32_t> focused;
    bool focusFound = false, focusOnSim = false;
    std::optional<std::vector<BuildingRow>> VehicleRows(int) override { rowsOnSim = platform::OnSimThread(); return vehicles; }
    bool FocusVehicle(std::uint32_t id) override {
        platform::AssertCityOwner("a vehicle");
        focused.push_back(id);
        focusOnSim = platform::OnSimThread();
        return focusFound;
    }
    int reconciled = 0;
    void ReconcileTerrainEdges() override { reconciled += HasCityAlone(); }
    int zoningAsks = 0, signsToggles = 0;
    bool CanInvokeZoningTool() override { ++zoningAsks; return canZone; }
    void ToggleSignsAndLabels() override { ++signsToggles; }
    bool SignsAndLabelsVisible() override { return platform::OwnsCityLock() && signsToggles % 2 != 0; }   // the published value: off, an old one
    bool indicator = false;
    bool CitySituationIndicatorVisible() override { return !platform::OwnsCityLock() || indicator; }     // ... on
    void SetCitySituationIndicatorVisible(bool visible) override { platform::AssertCityOwner("the indicator"); indicator = visible; }
    cSC4View3DWin* acceleratorView = nullptr;   // the window that the signs' key goes to
    ITerrainEditor* TerrainEditor() override { return &terrain; }
    bool GraphicsSystemAllowsSelfScroll() override { return gsSelfScroll; }
    void RunChangeTerrainDialog(int& type) override {
        ++terrainDialogs;
        if (!dialogResult.empty()) type = dialogResult[0];
    }
    cSC4ViewInputControl* CreateZoningTool(std::uint32_t type) override {
        toolTypes.push_back(type);
        return toolToCreate;
    }
    cSC4ViewInputControl* CreateTerrainScrubberTool(std::uint32_t type, bool flag) override {
        toolTypes.push_back(type);
        toolFlags.push_back(flag);
        return toolToCreate;
    }
    cSC4ViewInputControl* CreateLevelTerrainTool() override { return toolToCreate; }
    bool scrolls = false;   // the game's own scroll control (TestPan)
    cSC4ViewInputControl* CreateCityScrollTool() override { return scrolls ? new cSC4ViewInputControlCityScroll() : toolToCreate; }
    void CityScrollSetMouseScroll(cSC4ViewInputControl* control, int x, int y) override {
        if (scrolls) static_cast<cSC4ViewInputControlCityScroll*>(control)->SetMouseScroll(x, y);
        ++cityScrollSets;
        lastScrollX = x;
        lastScrollY = y;
    }
    void PlayGlobalTerrainEffectSound() override { ++globalTerrainSounds; }
    int AddContourCallback() override { ++contourAdds; return nextContour; }
    void RemoveContourCallback(int handle) override { ++contourRemoves; lastContourRemoved = handle; }
    bool ProjectPointToViewport(cS3DVector3& point) override {
        if (projectResult) point = projectedPoint;
        return projectResult;
    }
    void ShutdownProgressScreen(cIGZUnknown*) override { ++progressShutdowns; }
    void ShutdownValidationWindow(cIGZUnknown*) override { ++validationShutdowns; }
    void ShutdownLotConfigurationEditors() override { ++lotConfigShutdowns; }
    void ShutdownModelMaker(cIGZUnknown*) override { ++modelMakerShutdowns; }
    cIGZUnknown* CreateModelMaker() override { return nullptr; }
    void InitModelMaker(cIGZUnknown*) override {}
    void ShutdownCameraObject(cIGZUnknown*) override { ++cameraShutdowns; }
    void StartAnimationTicks() override { native::StartAnimationTicks(); }   // the game's own
    void StopAnimationTicks() override { native::StopAnimationTicks(); }
    bool PopupModalDialogsSafe() override { return popupSafe; }
    std::optional<std::pair<int, int>> freeView;   // zoom, rotation
    bool showsCityView = true;
    bool ShowsCityView() override { return showsCityView; }
    bool viewWaits = false;
    bool ViewWaits() override { return viewWaits; }
    bool awaitsPicture = false;
    bool AwaitsPicture() override { return awaitsPicture; }
    bool AskedView(int& zoom, int& rotation) override {
        if (freeView) zoom = freeView->first, rotation = freeView->second;
        return freeView.has_value();
    }
    void AskView(int zoom, int rotation) override { freeView = {zoom, rotation}; }
    int NewestZoom() override { return freeView ? freeView->first : 0; }
    std::optional<platform::ToolEvent> cityPlace;   // where the city's view is, with the picture's at (100, 50)
    std::int64_t shownView = 7;
    void ViewPlace(platform::ToolEvent& event) override {
        if (!cityPlace) return;
        const bool city = platform::OnSimThread();
        event.view = city ? cityPlace->view : shownView;
        event.viewX = city ? cityPlace->viewX : 100.0f, event.viewY = city ? cityPlace->viewY : 50.0f;
    }
    void DrawnNear(platform::ToolEvent& event) override { event.drawn.emplace_back().number = static_cast<std::uint32_t>(event.x + 1); }
    bool modernCamera = false;
    std::vector<moderncamera::Ask> freeCameras;
    bool ModernCameraOn() override { return modernCamera; }
    bool AskCamera(const moderncamera::Ask& ask) override { return freeView && (freeCameras.push_back(ask), true); }
    bool withoutCity = false, freeScroll = false;
    std::vector<float> freeScrolls;
    bool PaintsFreely() override { return withoutCity; }
    bool ScrollsFreely() override { return freeScroll; }
    bool ScrollView(float, float distance) override { freeScrolls.push_back(distance); return true; }
    int drawnZoom = 0;
    int DrawnZoom() override { return drawnZoom; }
    bool holdCityWork = false;
    std::vector<std::function<void()>> cityWork;
    void AskCity(std::function<void()> call) override { holdCityWork ? cityWork.push_back(std::move(call)) : call(); }
    bool PopupModalDialogsEnabled() override { return popupEnabled; }
    std::uint32_t DoAnimationTick() override { return frameCounter; }
    bool FilterUiCommandMessage(cGZMessage&) override { ++uiFilters; return true; }
    int tutorialCatalogs = 0;
    bool TutorialCatalogOpened(cISC4WinCatalogView*) override { ++tutorialCatalogs; return false; }
    bool HandleUrl(cIGZString*) override { ++urlHandles; return urlResult; }
    void ProcessCheatCode(std::uint32_t id, const char* cmdLine) override {
        cheatRuns.push_back(id);
        cheatTexts.push_back(cmdLine ? cmdLine : "");
    }
    void InvokeCatalogItemCommand(std::uint32_t item, std::uint32_t param, bool flag) override {
        ++catalogInvokes; catalogItem = item; catalogParam = param; catalogFlag = flag;
    }
    int placeLots = 0;
    std::uint32_t lastPlaceLot = 0;
    int lastFacing = -1;
    // ours, "Search": what the menus list together (a building's type is its place here, from 1), read `searchPart` at a time
    std::vector<BuildingRow> searchable;
    std::size_t searchPart = SIZE_MAX;
    int searchReads = 0;
    bool unlocked = false, searchedUnlocked = false;   // the reward cheat, and what the last read was asked with
    bool RewardsUnlocked() override { return unlocked; }
    std::function<void(cSC4View3DWin&)> openSearch;
    void SearchRows(SearchRead& read, bool rewards) override {
        ++searchReads, searchedUnlocked = rewards;
        if (read.types.empty())
            for (const BuildingRow& row : searchable) read.types.push_back(row.type);
        read.rows.clear();
        for (std::size_t n = 0; read.next < read.types.size() && n < searchPart; ++n)
            if (const BuildingRow& row = searchable[read.types[read.next++] - 1]; row.id) read.rows.push_back(row);
    }
    void OpenSearch(cSC4View3DWin& view) override { if (openSearch) openSearch(view); }
    std::function<void(cSC4View3DWin&)> toggleFigures;   // ours, "Figures": the N key, and a city view that is up
    void ToggleFigures(cSC4View3DWin& view) override { if (toggleFigures) toggleFigures(view); }
    int figureRestores = 0;
    void RestoreFigures(cSC4View3DWin&) override { ++figureRestores; }
    cSC4ViewInputControl* CreatePlaceLotTool(std::uint32_t lot, int facing) override { ++placeLots; lastPlaceLot = lot; lastFacing = facing; return toolToCreate; }
    Picked picked;   // the "Pick" key: what stands under the pointer, asked with the city
    int pickAsks = 0, pickX = 0;
    Picked PickedAt(int x, int) override { platform::AssertCityOwner("the look-up under the pointer"); ++pickAsks; pickX = x; return picked; }
    std::vector<std::uint32_t> uiSounds;
    void PlayUISound(std::uint32_t sound) override { uiSounds.push_back(sound); }
    cSC4ViewInputControl* CreateDemolishTool() override { return toolToCreate; }
    std::vector<int> buttonTools;   // a network tool's type as 100 + type, a dispatch tool's as it is
    cSC4ViewInputControl* CreateNetworkTool(int type) override { buttonTools.push_back(100 + type); return toolToCreate; }
    cSC4ViewInputControl* CreateQueryTool(int, std::uint32_t) override { return toolToCreate; }
    cSC4ViewInputControl* CreateLabelTool() override { return toolToCreate; }
    cSC4ViewInputControl* CreateSignLabelDemolishTool() override { return toolToCreate; }
    int cursorX = 33;
    bool CursorOverView(cIGZWin*, int& x, int& y) override { x = cursorX; y = 44; return true; }
    int signTools = 0, saves = 0, regionRequests = 0;
    bool lastSaveAnnounce = false, lastSaveAlternate = false;
    cSC4ViewInputControl* CreateSignTool() override { ++signTools; return toolToCreate; }
    void RequestSaveCity(bool announce, bool alternate) override { ++saves; lastSaveAnnounce = announce; lastSaveAlternate = alternate; }
    bool savesBeside = false;
    bool SavesBeside() override { CHECK(platform::OnSimThread() && platform::OwnsCityLock()); return savesBeside; }
    bool lastRegionAsk = true;
    void RequestGoToRegionView(bool ask) override { ++regionRequests; lastRegionAsk = ask; }
    std::uint32_t lastAcceleratorParams[3] = {};
    void ExecuteAcceleratorCommand(std::uint32_t command, std::uint32_t p1, std::uint32_t p2, std::uint32_t p3) override {
        ++acceleratorCommands; lastAcceleratorCommand = command;
        if (onAccelerator) onAccelerator();
        if (acceleratorView) acceleratorView->ProcessViewCommand(command, false);
        lastAcceleratorParams[0] = p1; lastAcceleratorParams[1] = p2; lastAcceleratorParams[2] = p3;
    }
    void Update24HourClockHover() override { ++hoverUpdates; }
    void SetDrawContextFrameMarker(void* context, std::uint32_t frame) override {
        ++frameMarkers;
        lastFrameMarker = frame;
        if (context) *static_cast<std::uint32_t*>(context) = frame;
    }
    void OnView3DCreate(cISC4View3DWin* view) override { ++onView3DCreate; lastView = view; }
    void OnView3DShutdown() override { ++onView3DShutdown; }
    void OnView3DInit() override {}
    cISC4View3DWin* lastView = nullptr;
};

// ------------------------------------------------------------------------------------------------ tool double
struct ControlLog {
    int inits = 0, shutdowns = 0, activations = 0, deactivations = 0, mouseExits = 0;
    int characters = 0, keysDown = 0, keysUp = 0, wheels = 0;
    int downL = 0, downR = 0, upL = 0, upR = 0, moves = 0, lastX = 0;
    std::vector<std::pair<int, int>> points;   // of the left button and the moves
    std::vector<std::uint32_t> keys;
    bool handleCharacter = false, handleKeyDown = false, handleKeyUp = false, handleWheel = false;
    bool handleDownL = false, handleDownR = false, handleUpL = false, handleUpR = false, handleMove = false;
    bool selfScrolling = false;
    bool initResult = true;
    bool captures = false, hearsChars = false, takesRight = false, canRestart = false;
    std::uint32_t cursor = 0;
    std::string heard;   // of the left button, and from which thread
    std::vector<std::uint32_t> drawn;   // the automaton that was drawn there, with each
    bool tellsKeys = false;  // ... and with which modifier keys and mouse buttons
    void Hear(const char* what) {
        constexpr std::uint32_t kNow = 9;
        heard += std::string(platform::OnMainThread() ? "m:" : "s:") + what;
        const auto* const near = platform::ToolEventQueue().Drawn();
        drawn.push_back(near ? near->front().number : 0);
        if (tellsKeys) heard += '/' + std::to_string(native::InputMods()) + '.' + std::to_string(native::InputButtons(kNow));
        heard += ' ';
    }
    std::function<bool()> pick;   // asked at the release
    std::function<void()> pressed, keyed;
    int held = 0;   // activations and deactivations while the data view was held
};
struct TestControl final : cSC4ViewInputControl {
    explicit TestControl(ControlLog& log) : log_(log) { cursorId_ = log.cursor; }
    bool Init() override {
        ++log_.inits;
        if (!log_.initResult) return false;
        return cSC4ViewInputControl::Init();   // sets winMgr_, which AmCapturing needs
    }
    bool IsSelfScrollingView() override { return log_.selfScrolling; }
    bool Shutdown() override { ++log_.shutdowns; return true; }
    void Activate() override { ++log_.activations; log_.held += gDataViewHolds; }
    void Deactivate() override { ++log_.deactivations; log_.held += gDataViewHolds; }
    bool OnCharacter(char c) override { ++log_.characters; if (log_.hearsChars) log_.Hear(c < 0x20 ? "control" : std::string(1, c).c_str()); return log_.handleCharacter; }
    bool HearsCharacters() override { return log_.hearsChars; }
    bool TakesRightButton() override { return log_.takesRight; }
    bool OnKeyDown(std::uint32_t key, std::uint32_t) override {
        ++log_.keysDown; log_.keys.push_back(key); log_.Hear("key"); if (log_.keyed) log_.keyed(); return log_.handleKeyDown;
    }
    bool OnKeyUp(std::uint32_t key, std::uint32_t) override {
        ++log_.keysUp; log_.keys.push_back(key); log_.Hear("keyup"); return log_.handleKeyUp;
    }
    bool OnMouseWheel(int, int, std::uint32_t, int) override { ++log_.wheels; return log_.handleWheel; }
    bool OnMouseDownL(int x, int y, std::uint32_t) override {
        ++log_.downL;
        log_.points.emplace_back(x, y);
        log_.Hear("down");
        if (log_.pressed) log_.pressed();
        if (log_.captures && x < 300) SetCapture();   // beyond: nothing picked
        return log_.handleDownL;
    }
    bool OnMouseDownR(int, int, std::uint32_t) override { ++log_.downR; return log_.handleDownR; }
    bool OnMouseUpL(int x, int y, std::uint32_t) override {
        ++log_.upL;
        log_.points.emplace_back(x, y);
        log_.Hear("up");
        if (log_.pick) log_.Hear(log_.pick() ? "hit" : "miss");
        if (log_.captures) ReleaseCapture();
        return log_.handleUpL;
    }
    bool OnMouseUpR(int, int, std::uint32_t) override { ++log_.upR; return log_.handleUpR; }
    bool OnMouseMove(int x, int y, std::uint32_t) override { ++log_.moves; log_.points.emplace_back(x, y); log_.lastX = x; log_.Hear("move"); return log_.handleMove; }
    bool OnMouseExit() override { if (!platform::OnMainThread()) log_.Hear("exit"); ++log_.mouseExits; return true; }
    bool CapturesOnPress() override { return log_.captures; }
    bool CanRestart() const override { return log_.canRestart; }
    ControlLog& log_;
};

// A text control (gz::cIGZWinText) that records the caption and colour the refresh functions set.
struct FakeTextControl final : cGZWin, gz::cIGZWinText {
    explicit FakeTextControl(cIGZWinMgr* mgr) : cGZWin(mgr) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == gz::kGZIID_cIGZWinText) { *out = static_cast<gz::cIGZWinText*>(this); AddRef(); return true; }
        return cGZWin::QueryInterface(iid, out);
    }
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }
    std::uint32_t Release() override { return cGZWin::Release(); }
    cIGZWin* AsIGZWin() override { return static_cast<cIGZWin*>(static_cast<cGZWin*>(this)); }
    void SetCaption(const cIGZString& value) override { caption = value.ToChar(); ++captions; }
    bool FitWindowToText(bool, bool) override { return true; }
    bool GetWinTextFlag(int) override { return false; }
    bool SetWinTextFlag(int, bool) override { return true; }
    void SetTextColor(std::uint32_t native) override { SetTextColor(kColorText, native); }
    void GetTextColor(std::uint32_t& native) override { native = colors[0]; }
    void ClearTextColor() override { colors[0] = colors[1] = 0; }
    bool SetTextColor(tFontColorIdx index, std::uint32_t native) override {
        colors[index & 1] = native; ++colorSets; return true;
    }
    bool GetTextColor(tFontColorIdx index, std::uint32_t& native) const override {
        native = colors[index & 1]; return true;
    }
    bool SetTextColor(tFontColorIdx index, gz::cRZColor color) override {
        return SetTextColor(index, color.rgb);
    }
    bool GetTextColor(tFontColorIdx index, gz::cRZColor& color) const override {
        color.rgb = colors[index & 1]; return true;
    }
    bool ClearTextColor(tFontColorIdx index) override { colors[index & 1] = 0; return true; }
    void SetBackgroundOpaque(bool) override {}
    bool IsBackgroundOpaque() override { return false; }
    bool SetFont(gz::IWinFont*) override { return true; }
    bool SetFontStyle(std::uint32_t) override { return true; }
    bool GetFontStyle(std::uint32_t& style) override { style = 0; return true; }
    bool SetAlignment(std::uint32_t) override { return true; }
    bool GetAlignment(std::uint32_t& alignment) const override { alignment = 0; return true; }
    bool SetGutters(std::int8_t x, std::int8_t y) override { gutters[0] = x; gutters[1] = y; return true; }
    bool GetGutters(std::int8_t& x, std::int8_t& y) override { x = gutters[0]; y = gutters[1]; return true; }
    bool SetTextOffsets(std::int8_t, std::int8_t) override { return true; }
    bool GetTextOffsets(std::int8_t& x, std::int8_t& y) override { x = y = 0; return true; }
    void SetOutlineUse(bool, std::uint32_t) override {}
    void GetOutlineUse(bool& on, std::uint32_t& color) const override { on = false; color = 0; }
    std::string caption;
    std::uint32_t colors[2] = {0, 0};
    std::int8_t gutters[2] = {0, 0};
    int captions = 0, colorSets = 0;
};

}  // namespace
cGZFramework* native::BootFramework() { return nullptr; }
// ... and app/NativeGamePause.cpp: the simulator is all that pauses here.
static cSC4Simulator* g_simulator = nullptr;
cSC4Simulator* native::CitySimulatorObject() { return g_simulator; }
cSC4City* native::HostCity() { return nullptr; }
bool cGZFramework::GetSystemService(std::uint32_t, std::uint32_t, void**) { return false; }   // there is none
// What app/NativeToolEvents.cpp asks of the app. The renderer is not linked: its camera mail is these two (cSC43DRender::TakeCameraMail).
namespace native {
void TakeCameraMail();
ShownCity g_shownCity([](CityFigures&) {});
}
cSC4View3DWin* g_toolView = nullptr;
float g_camera = 0, g_mailed = 0;   // the city's camera, and where the drawing's has scrolled to meanwhile (0: nowhere)
cSC4View3DWin* native::CityView3DWin() { return g_toolView; }
void native::TakeCameraMail() {
    if (g_mailed != 0) g_camera = std::exchange(g_mailed, 0.0f);
}

// The image behind a catalog's frame.
struct FrameImageHost final : ISLBufferHost {
    FakeBuffer image;
    bool GetBufferResource(const cGZPersistResourceKey&, std::int32_t, bool, cIGZBuffer** out) override { image.AddRef(); *out = &image; return true; }
    bool HasResource(const cGZPersistResourceKey&) override { return false; }
    bool PreferOpaque() override { return false; }
    bool LoadBufferFromFile(const std::string&, std::int32_t, cIGZBuffer**) override { return false; }
    cIGZBuffer* CreateBuffer() override { return nullptr; }
};
// What the catalog builder asks of nSC4UI: the window manager.
struct CatalogUiHost : nSC4UI::INSC4UIHost {
    cIGZWinMgr* mgr;
    explicit CatalogUiHost(cIGZWinMgr* m) : mgr(m) {}
    bool PopupModalDialogsEnabled() override { return false; }
    bool LoadExemplarString(cIGZString&, sc4::cISCPropertyHolder*, std::uint32_t, sc4::cSCStringDetokenizer*) override { return false; }
    void MakeNumberString(std::int64_t, cIGZString&) override {}
    cIGZWinMgr* WindowManager() override { return mgr; }
    cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t) override { return nullptr; }
    bool CreateWindowFromScriptAs(const cGZPersistResourceKey&, cIGZWin*, std::uint32_t, std::uint32_t, void**) override { return false; }
    cSLWinLocationSaver* WindowLocationSaver() override { return nullptr; }
    void BeginGamePause() override {}
    void EndGamePause() override {}
};

// The left button over the city with the simulation thread (built-in mod "simthread"): the tools hear of it there, in order; the main thread
// has the capture from the press to the release, and what the tools show reaches the windows without the city.
struct ToolThread final : platform::CityWorkerHooks {
    cSC4View3DWin* view = nullptr;
    std::atomic<bool> stops{false};   // the simulation thread takes nothing: all waits for the main thread
    std::atomic<bool> app{false};     // the app's own entry for them (TestToolEventEntry)
    std::atomic<int> presses{0};      // ... and how often it asked for the step that shows a press
    std::atomic<int> steps{0};        // TestToolTicks: the tools' part of a step (app/NativeSimThread.cpp), and how many were made
    std::atomic<bool> ticking{false};
    std::function<void()> step;       // with the city: made once by the simulation thread, outside of any event, as what a step sends
    void Step() override {
        if (!ticking) return;
        native::PumpStepTicks(16);
        native::TickAnimation(&native::IsMainSide);
        ++steps;
    }
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 0; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
    void HandleToolEvents() override {
        if (stops && !platform::OnMainThread()) return;
        if (app) {
            bool& pressed = platform::CityLockData().pace.pressed;
            const bool before = std::exchange(pressed, false);
            native::HandleToolEvents();
            presses += !platform::OnMainThread() && pressed;
            pressed = pressed || before;
            return;
        }
        if (platform::OnMainThread()) platform::ToolReplyQueue().Run();
        else if (const auto sends = std::exchange(step, nullptr)) sends();
        const auto call = [](const platform::ToolEvent& e) { return e.kind == platform::ToolEventKind::Call; };   // a command with one is the view's
        platform::ToolEventQueue().Drain([&](const platform::ToolEvent& e) { if (call(e)) e.call(); else view->ToolsHandle(e); });
    }
};
// The same through the real window manager: a drag that began in the city and ends over a panel. The tool has the release before the panel hears
// of the mouse, and a tool that the drag's middle replaced hears nothing more.
struct RealMgr final : gz::cGZWinMgrBase {
    std::vector<int> posted;   // the mouse's, for a turn, as the native manager keeps them
    void PostWinMessage(std::uint32_t, std::uint64_t, std::uint64_t, std::uint64_t) override {}
    void GZWinMsgPost_Mouse(std::uint32_t, int x, int, std::uint32_t) override { posted.push_back(x); }
    std::function<void()> modal;
    std::uint64_t RunModalLoop(cIGZWin*, cIGZFrameWork*, std::uint32_t, std::uint32_t) override {
        if (modal) modal();
        return 0;
    }
    void Mouse(std::uint32_t type, int x, std::uint64_t buttons = 0) { cGZMessage m{type, std::uint64_t(x), 10, buttons << 16}; ProcessMouseMessage(m); }
};
struct HoverPanel final : cGZWin {
    ControlLog& log;
    ~HoverPanel() override { log.Hear("gone"); }
    HoverPanel(cIGZWinMgr* mgr, ControlLog& l) : cGZWin(mgr), log(l) {}
    bool GZOnMouseMove(int, int, std::uint32_t) override { log.Hear("panel"); return true; }
};
void TestDragOverPanel(ToolThread& hooks, IView3DWinHost* host) {
    RealMgr mgr;
    CHECK(mgr.Init());
    mgr.GetMainWindow()->SetArea(0, 0, 800, 600);
    SetView3DWinHost(nullptr);
    auto* city = new cSC4View3DWin(&mgr);
    SetView3DWinHost(host);
    ControlLog log;
    auto* panel = new HoverPanel(&mgr, log);
    CHECK(city->Init() && panel->Init());
    city->SetArea(0, 0, 800, 600);
    panel->SetArea(600, 0, 800, 600);
    CHECK(mgr.GetMainWindow()->ChildAdd(city->AsIGZWin()) && city->ChildAdd(panel));
    auto* const before = std::exchange(hooks.view, city);
    hooks.stops = true;   // so that the release still waits when the turn comes
    log.captures = true;
    CHECK(city->SetCurrentViewInputControl(new TestControl(log), 0));
    platform::ToolEventQueue().Publish(city->ToolsNow());
    {
        const WithoutCity free;
        mgr.Mouse(kGZMsgMouseDownL, 10);
        mgr.Mouse(kGZMsgMouseMove, 700, 0x10);
        CHECK(mgr.GZGetCapture() == city->AsIGZWin());
        mgr.Mouse(kGZMsgMouseUpL, 700);
        CHECK(!mgr.GZGetCapture() && mgr.posted.size() == 1 && log.heard.empty());   // the panel's move is posted, for a turn
    }
    hooks.HandleToolEvents();
    for (const int x : std::exchange(mgr.posted, {})) mgr.Mouse(kGZMsgMouseMove, x);
    CHECK(log.heard == "m:down m:move m:up m:panel ");
    log.heard.clear();
    log.pressed = [&] { city->GZSetCapture(); };
    log.captures = false;
    platform::ToolEventQueue().Publish(city->ToolsNow());
    log.captures = true;   // a tool of this turn: not published yet
    mgr.Mouse(kGZMsgMouseDownL, 10);   // heard with the city: the tool takes the mouse itself ...
    CHECK(log.heard == "m:down " && mgr.GZGetCapture() == city->AsIGZWin());
    {
        const WithoutCity free;
        mgr.Mouse(kGZMsgMouseUpL, 20);   // ... and is let go without it
        CHECK(!mgr.GZGetCapture());
    }
    hooks.HandleToolEvents();
    city->GZSetCapture();   // a pan's: the left button's press and release leave it
    mgr.Mouse(kGZMsgMouseDownL, 10);
    {
        const WithoutCity free;
        mgr.Mouse(kGZMsgMouseUpL, 20);
        CHECK(mgr.GZGetCapture() == city->AsIGZWin());
    }
    log.pressed = nullptr;
    hooks.HandleToolEvents();
    city->GZReleaseCapture();
    platform::ToolEventQueue().Publish(city->ToolsNow());
    mgr.posted.clear();
    {
        const WithoutCity free;
        mgr.Mouse(kGZMsgMouseDownL, 10);
    }
    ControlLog nextLog;
    log.heard.clear();
    CHECK(city->SetCurrentViewInputControl(new TestControl(nextLog), 2) && log.heard == "m:down ");
    mgr.Mouse(kGZMsgMouseUpL, 700);
    hooks.HandleToolEvents();
    CHECK(log.heard == "m:down " && nextLog.downL == 0);
    CHECK(city->RemoveCurrentViewInputControl(false));
    hooks.stops = false;
    hooks.view = before;
    platform::ToolReplyQueue().Drop();
    log.heard.clear();
    CHECK(mgr.Shutdown() && log.heard == "m:gone ");
}
// The tools' ticks with the simulation thread: in its step, so the main thread takes no city for them. Not those of what is the main thread's.
template <class Side>
struct Ticked final : Side, cIGZMessageTarget2 {
    std::atomic<int> ticks{0}, inTurn{0}, mods{0};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2*) override {
        ++ticks;
        mods = native::InputMods();
        if (platform::OnMainThread()) ++inTurn;
        return true;
    }
};
// A tool that ends itself in a step (the obliterate tool's last tick; the MySim's call box takes all tools with it): behind the step, by the
// simulation thread. An event that waited is made first, and the tool that it chose stays.
struct EndingTool final : cSC4ViewInputControl, cIGZMessageTarget2 {
    std::atomic<int> asked{0}, ended{0};
    std::function<void()> end;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return cSC4ViewInputControl::AddRef(); }
    std::uint32_t Release() override { return cSC4ViewInputControl::Release(); }
    bool DoMessage(cIGZMessage2*) override {
        if (++asked == 1) end();
        return true;
    }
    bool Shutdown() override {
        if (initialized_) ended = platform::OnMainThread() ? 1 : 2;
        return cSC4ViewInputControl::Shutdown();
    }
};
void TestToolEndsItself(cSC4View3DWin& view, ToolThread& hooks) {
    for (int round = 0; round < 3; ++round) {
        const cRZAutoRefCount<EndingTool> tool(new EndingTool);
        const cRZAutoRefCount<cSC4ViewInputControl> under(new cSC4ViewInputControl), chosen(new cSC4ViewInputControl);
        CHECK(view.SetCurrentViewInputControl(under, 2) && view.SetCurrentViewInputControl(tool, 0));
        tool->end = [&] {
            if (round == 2) platform::CityCall([&] { view.SetCurrentViewInputControl(chosen, 2); }, true);
            if (round == 1) view.RemoveAllViewInputControls(false);
            else view.RemoveCurrentViewInputControl(false);
        };
        native::StartStepTick(tool, 0xff);
        const int from = hooks.steps;
        hooks.ticking = true;
        CHECK(LetTheOwner([&] { return hooks.steps >= from + 3; }));
        hooks.ticking = false;
        native::StopStepTick(tool);
        cSC4ViewInputControl* const left[] = {under, nullptr, chosen};
        CHECK(tool->asked >= 1 && tool->ended == 2 && view.GetCurrentViewInputControl() == left[round]);
    }
    CHECK(view.RemoveCurrentViewInputControl(false));
    platform::ToolReplyQueue().Run();
}
void TestToolTicks(cSC4View3DWin& view, ToolThread& hooks) {
    native::StopAnimationTicks();   // a manager of this test's own
    CHECK(native::StartAnimationTicks());
    static Ticked<cSC4ViewInputControl> tool, listed;   // on the manager; on the list the port pumps
    static Ticked<platform::MainSide> hud;              // on the manager
    native::AnimationTickManager()->AddTickableObject(&tool, 0xc0);
    native::AnimationTickManager()->AddTickableObject(&hud, 0xc0);
    native::StartStepTick(&listed, 0xff);
    CHECK(!native::IsMainSide(&tool) && native::IsMainSide(&hud));
    const auto steps = [&](int count) {   // the city is the simulation thread's until it has made so many: this thread never takes it
        const int from = hooks.steps;
        CHECK(LetTheOwner([&] { return hooks.steps >= from + count; }));
    };
    hooks.ticking = true;
    fakeinput::Live(1);   // Shift is held: a tick asks for it too (the power line's straight poles)
    g_toolView = &view;
    fakeinput::Pump();
    g_toolView = nullptr;
    steps(3);
    CHECK(tool.mods == 1);
    fakeinput::Live(0);
    CHECK(tool.ticks >= 3 && listed.ticks >= 3 && hud.ticks == 0 && tool.inTurn == 0 && listed.inTurn == 0);
    native::AnimationTickManager()->RemoveTickableObject(&tool, 0xffffffffu);   // removed between two ticks: not ticked again
    native::StopStepTick(&listed);
    const int last = tool.ticks, lastListed = listed.ticks;
    steps(3);
    hooks.ticking = false;
    CHECK(tool.ticks == last && listed.ticks == lastListed);
    TestToolEndsItself(view, hooks);
    native::StopAnimationTicks();
}
// A save that the simulation thread writes (app/SaveBeside.h) sends its two messages there: the tools are off before it goes on, and the view's
// record is written while there is a file.
void TestSaveBeside(cSC4View3DWin& view, FakeHost& host) {
    ControlLog log;
    const cRZAutoRefCount<TestControl> tool(new TestControl(log));
    CHECK(view.SetCurrentViewInputControl(tool, 0) && view.ToolsNow().depth == 1);
    int depth = -1;
    std::thread::id saved, sim;
    host.viewSavedOn = {};
    platform::BehindStep([&] {
        sim = std::this_thread::get_id();
        cRZMessage2Standard message;
        message.AddRef();
        message.SetType(0x26c63343);
        CHECK(view.Needs(&message) == platform::ListenerNeeds::Need::City && view.DoMessage(&message));
        depth = view.ToolsNow().depth;
        message.SetType(0x26c63344);
        CHECK(view.Needs(&message) == platform::ListenerNeeds::Need::City && view.DoMessage(&message));
        saved = host.viewSavedOn;
    });
    CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
    CHECK(sim != std::this_thread::get_id() && saved == sim && depth == 0 && !platform::CityLockData().asking);
    // ... but the auto save, which puts a tool aside first, leaves it: there too, and not one in the middle of a drag. A drag whose release was lost
    // outside the window is over at the first move without the button, also for a tool that does not look for that
    enum class Drag { None, Held, Lost };
    for (const Drag drag : {Drag::None, Drag::Held, Drag::Lost}) {
        ControlLog kept;
        kept.canRestart = kept.captures = true;
        const cRZAutoRefCount<TestControl> chosen(new TestControl(kept));
        CHECK(view.SetCurrentViewInputControl(chosen, 0));
        platform::BehindStep([&] {
            if (drag != Drag::None) {
                view.ToolsHandle({platform::ToolEventKind::DownL, 10, 10, 0x10});
                view.ToolsHandle({platform::ToolEventKind::Move, 20, 10, 0x10});
                CHECK(platform::ToolEventQueue().Captured());
            }
            if (drag == Drag::Lost) view.ToolsHandle({platform::ToolEventKind::Move, 30, 10});
            CHECK(platform::ToolEventQueue().Captured() == (drag == Drag::Held));
            view.SuspendViewInputControls();
            cRZMessage2Standard message;
            message.AddRef();
            message.SetType(0x26c63343);
            view.DoMessage(&message);
            depth = view.ToolsNow().depth;
            view.ResumeViewInputControls();
        });
        CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
        CHECK(depth == 0 && view.ToolsNow().depth == (drag == Drag::Held ? 0 : 1) && kept.inits == (drag == Drag::Held ? 1 : 2) && !platform::ToolEventQueue().Captured());
        view.RemoveAllViewInputControls(false);
    }
    // A pan keeps the mouse, which it has by the right button, when a tool is chosen in it
    {
        ControlLog pan, over;
        pan.selfScrolling = true;
        const cRZAutoRefCount<TestControl> below(new TestControl(pan)), chosen(new TestControl(over));
        CHECK(view.SetCurrentViewInputControl(below, 2) && view.SetCurrentViewInputControl(chosen, 0) && view.ToolsNow().depth == 2);
        platform::BehindStep([&] {
            platform::ToolEventQueue().SetCaptured(true);
            view.ToolsHandle({platform::ToolEventKind::Move, 30, 10});
            CHECK(platform::ToolEventQueue().Captured());
        });
        CHECK(LetTheOwner([] { return platform::ToolEventQueue().Empty(); }));
        view.RemoveAllViewInputControls(false);
    }
}
// The one entry for the tools' events as the app has it (app/NativeToolEvents.cpp), over this view.
void TestToolEventEntry(cSC4View3DWin& view, ToolThread& hooks) {
    const auto call = [](std::function<void()> what) { platform::ToolEventQueue().Push({.kind = platform::ToolEventKind::Call, .call = std::move(what)}); };
    g_toolView = &view;
    hooks.app = true;
    // the view has scrolled while this thread had no city: the caller finds the camera there
    g_mailed = 640;
    native::HandleToolEvents();
    CHECK(g_camera == 640);
    // ... and so does a click that comes, with its scroll, while the events are handed on
    float picked = 0;
    call([&] {
        g_mailed = 1280;
        call([&] { picked = g_camera; });
    });
    native::HandleToolEvents();
    CHECK(picked == 1280);
    hooks.app = false;
    g_toolView = nullptr;
}
// The one line of input (platform/ToolEvents.h) through the game's own pump (native::InputPump), line, gate, window manager, dialog loop, view,
// teardown and simulation thread. The window system's queue is the test's (input_pump_fake.h).
bool Same(const std::string& got, const std::string& want) { return got == want || (std::printf("got \"%s\", want \"%s\"\n", got.c_str(), want.c_str()), false); }
// The host's PumpEvents and Frame: what an event left for this thread, with the city taken by its name.
void InputFrame() {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    fakeinput::Pump();
    platform::CityHandOver([] {});
    native::ShowAskedDialogs(&native::HandleToolEvents, nullptr, &native::PublishToolState);
    if (const platform::CityName city = platform::ToolEventQueue().AwaitsMain(); city && !platform::OwnsCityLock())
        native::TakeCityFor(city, &native::HandleToolEvents, nullptr, [] {}, &native::PublishToolState);
    if (platform::OwnsCityLock()) native::HandleToolEvents();
    else platform::ToolReplyQueue().Run();
}
// The right button's drag over a tool in hand: `off`, without the simulation thread; the same steps beside it are to come to the same.
struct PanRun final : ICityScrollHost, IViewInputHost, IViewInputView {
    struct Tool final : cSC4ViewInputControl {   // as the game's: Escape ends the drag of the one on top, and the tool if there is none
        std::string& heard;
        bool drags = false;
        explicit Tool(std::string& log) : heard(log) {}
        bool Say(const char* what) { heard += what; return false; }
        bool Shutdown() override { if (initialized_) Say("end "); return cSC4ViewInputControl::Shutdown(); }
        void Activate() override { Say("on "); }
        void Deactivate() override { Say("off "); }
        bool OnMouseExit() override { return Say("exit "); }
        bool OnMouseDownL(int, int, std::uint32_t) override { drags = SetCapture(); Say("down "); return true; }
        bool OnMouseMove(int, int, std::uint32_t mods) override { if (drags && (mods & 0x30) == 0) Say("lost "); return true; }
        bool OnMouseUpL(int, int, std::uint32_t) override { ReleaseCapture(); drags = false; Say("up "); return true; }
        bool OnKeyDown(std::uint32_t key, std::uint32_t) override {
            if (key != 0x1b) return false;
            Say(IsOnTop() ? drags ? "stop " : "close " : "under ");
            return drags ? !(drags = false) : (EndInput(), true);
        }
        bool CapturesOnPress() override { return true; }
    };
    native::WinMgr mgr;
    cSC4View3DWin* city = nullptr;
    std::string heard;
    bool button = false, marker = false, scrolling = false;
    static inline int takes = 0;
    IViewInputHost* const before = ViewInputHost();
    std::optional<WithoutCity> loop;

    bool RightButtonDown() override { return button; }
    bool ReadTunables(std::uint32_t&, std::uint32_t&) override { return false; }
    void SetScrolling(bool on, float angle, float speed) override { scrolling = on; city->SetScrolling(on, angle, speed); }
    void ScrollStop() override { scrolling = false; city->ScrollStop(); }
    bool ShowPressPoint(int, int) override { return marker = platform::OnMainThread(); }
    void RemovePressPoint() override { marker = !platform::OnMainThread(); }
    IViewInputView* View3D() override { return this; }
    cIGZWinMgr* WindowManager() override { return &mgr; }
    void PlaySound(int, std::uint32_t) override {}
    void EndInput(int) override { city->RemoveCurrentViewInputControl(false); }
    cSC4ViewInputControl* TopControl() override { return city->GetCurrentViewInputControl(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }

    PanRun(ToolThread* hooks) {
        SetViewInputHost(this);
        SetCityScrollHost(this);
        mgr.AddRef();   // no reference is the last: it is here
        CHECK(mgr.Init());
        native::SetActiveWinMgr(&mgr);
        mgr.GetMainWindow()->SetArea(0, 0, 800, 600);
        g_toolView = city = new cSC4View3DWin(&mgr);
        CHECK(city->Init());
        city->SetArea(0, 0, 600, 600);
        CHECK(mgr.GetMainWindow()->ChildAdd(city->AsIGZWin()));
        mgr.GZSetFocus(city->AsIGZWin());
        const cRZAutoRefCount<cSC4ViewInputControl> tool(new Tool(heard));
        CHECK(city->SetCurrentViewInputControl(tool.get(), 0));
        if (!hooks) return;
        hooks->app = true;
        native::PublishToolState();
        loop.emplace();
        InputFrame();
        platform::CityLockData().beforeHook = [] { takes += platform::OnMainThread(); };
    }
    // All that came is handled: what the tool heard, the stack, the marker, the scroll and the cursor.
    std::string Now(bool capture = true) {
        const int took = takes;
        if (!loop) fakeinput::Pump(), mgr.Pump();
        else for (const double limit = platform::PerfNowMs() + 5000; (InputFrame(), native::InputPending()) && platform::PerfNowMs() < limit;) {}
        if (loop) InputFrame();   // what the last one answered
        CHECK(takes == took);     // nobody took the city for any of it
        const platform::CityExclusive own("script");
        std::string out = std::exchange(heard, {}) + "| ";
        for (cSC4ViewInputControl* tool : View3DWinTestAccess::Tools(*city)) out += tool->GetID() == 0x48e2a1f8 ? "pan " : "tool ";
        if (capture) out += mgr.GZGetCapture() ? "held" : "free";
        return out + (marker ? " marked" : "") + (scrolling ? " scrolls" : "");
    }
    void Press(bool down, int x) { button = down; fakeinput::Right(down, x); }
    ~PanRun() {
        platform::CityLockData().beforeHook = nullptr;
        loop.reset();
        CHECK(city->Shutdown() && !marker && !scrolling && mgr.Shutdown());   // also in the middle of a pan: the city is left
        platform::ToolReplyQueue().Run();
        native::SetActiveWinMgr(nullptr);
        native::g_buttons = 0;
        fakeinput::Reset();
        g_toolView = nullptr;
        SetCityScrollHost(nullptr);
        SetViewInputHost(before);
    }
};
std::vector<std::string> Pans(FakeHost& host, ToolThread* hooks) {
    constexpr std::uint32_t kLeft = 1, kRight = 4;   // SDL's
    host.scrolls = true;
    std::vector<std::string> out;
    {
        PanRun run(hooks);
        const auto drag = [&] { run.Press(true, 100); fakeinput::Move(200, kRight); out.push_back(run.Now()); };
        drag();
        run.Press(false, 200);
        out.push_back(run.Now());
        drag();
        run.button = false;   // let go where nobody saw it
        fakeinput::Move(210);
        out.push_back(run.Now(false));
        fakeinput::Right(false, 210);
        out.push_back(run.Now());
        drag();   // a click of the tool's in the middle
        fakeinput::Left(true, 210);
        fakeinput::Left(false, 210);
        out.push_back(run.Now(false));
        run.Press(false, 210);
        out.push_back(run.Now());
        fakeinput::Left(true, 20);   // Escape in it, with a drag of the tool's below, and without: the pan goes, or the tool's drag
        drag();
        fakeinput::Key(true, 0x1b);
        out.push_back(run.Now(false));
        run.Press(false, 210);
        fakeinput::Move(210, kLeft);
        fakeinput::Left(false, 210);
        out.push_back(run.Now());
        drag();
        fakeinput::Key(true, 0x1b);
        out.push_back(run.Now(false));
        run.Press(false, 210);
        out.push_back(run.Now());
        // a dialog in a drag of the tool's: it takes the mouse, and the release; the tool hears that the mouse left, and by the next move that the button is up
        fakeinput::Left(true, 20);
        out.push_back(run.Now());
        run.mgr.modalPump = [&, pumps = 0]() mutable {
            if (pumps++ == 0) fakeinput::Left(false, 750);
            native::HandleToolEvents(), fakeinput::Pump();
            if (pumps > 2) run.mgr.EndModal(nullptr, 1);
        };
        auto* dialog = new cGZWin(&run.mgr);
        CHECK(dialog->Init());
        dialog->SetArea(700, 0, 800, 600);
        CHECK(run.mgr.DoModalWin(dialog) == 1);
        out.push_back(run.Now());
        CHECK(Same(out.back(), "exit | tool free"));
        fakeinput::Move(210);
        out.push_back(run.Now());
        CHECK(Same(out.back(), "lost | tool free"));
        if (hooks) {   // beside the simulation thread the pan has an end where another window takes the mouse
            fakeinput::Left(true, 20);   // and a drag of the tool's around it has the mouse again after it, to its own release
            run.Press(true, 100);
            fakeinput::Move(200, kLeft | kRight);
            run.Press(false, 200);
            fakeinput::Move(210, kLeft);
            CHECK(Same(run.Now(), "down exit off | tool held"));   // no move without the button: "lost"
            fakeinput::Left(false, 210);
            CHECK(Same(run.Now(), "up | tool free"));
            fakeinput::Left(true, 20);   // the same where the main thread has the city at the pan's end and takes the mark away itself
            run.Press(true, 100);
            fakeinput::Move(200, kLeft | kRight);
            CHECK(Same(run.Now(), "down exit off | tool pan held marked scrolls"));
            run.Press(false, 200);
            {
                const platform::CityExclusive own("script");
                InputFrame();
                CHECK(run.city->GetCurrentViewInputControl()->GetID() != 0x48e2a1f8 && run.mgr.GZGetCapture());
            }
            fakeinput::Move(210, kLeft);
            CHECK(Same(run.Now(), "| tool held"));
            fakeinput::Left(false, 210);
            CHECK(Same(run.Now(), "up | tool free"));
            drag();
            run.mgr.GZSetCapture(run.mgr.GetMainWindow());
            CHECK(Same(run.Now(), "| tool held") && run.mgr.GZGetCapture() == run.mgr.GetMainWindow());
            out.pop_back();
            run.mgr.GZReleaseCapture(run.mgr.GetMainWindow());
            run.Press(false, 210);
            run.Now();
        }
        drag();   // ... and the city is left in the middle
    }
    if (hooks) hooks->app = false;
    host.scrolls = false;
    return out;
}
// A key that picks a tool, right behind a click, goes the way of the tool's button: made there, and nobody takes the city. `above`: the command that a
// window above the view has for all keys.
template <class Stalls, class GoesOn, class Frames>
void TestToolKeys(cSC4View3DWin& city, TestControl& tool, ControlLog& log, FakeHost& host, std::uint32_t& above, int& takes, Stalls& stalls, GoesOn& goesOn, Frames& frames) {
    using fakeinput::Key, fakeinput::Left, fakeinput::Pump;
    auto& queue = platform::ToolEventQueue();
    const auto own = [&](auto&& what) {   // the test's own takes do not count
        const int before = takes;
        { const platform::CityExclusive whole("script"); what(); native::PublishToolState(); }
        takes = before;
    };
    const auto waits = [&](auto&& until) {
        for (const double limit = platform::PerfNowMs() + 5000; !until() && platform::PerfNowMs() < limit;) std::this_thread::yield();
        return until();
    };
    const auto done = [] { return !native::InputPending(); };
    constexpr std::uint32_t kZone = 0x6a935d0b, kZoomIn = 0x6a935cb7, kContours = 0x2a94a04b;
    ControlLog zone;
    host.toolToCreate = new TestControl(zone);
    host.toolToCreate->AddRef();
    const bool zones = std::exchange(host.canZone, true);
    host.acceleratorCommands = takes = 0;
    host.commands.clear();
    for (const int way : {0, 1, 2}) {   // the view's own key, one of a window above, and the same while another window has the focus (cWinSC4App)
        own([&] { log.heard.clear(), zone.heard.clear(); });
        host.accelerator.found = way == 0;
        host.accelerator.command = kZone;
        above = way == 1 ? kZone : 0;
        stalls();
        Left(true, 20); Left(false, 20);
        if (way < 2) Key(true, 0x43), Key(false, 0x43);
        Pump();
        if (way == 2) CHECK(!cSC4View3DWin::TakesCityAs(kZone) && !city.ProcessViewCommand(kZone, false));
        CHECK(goesOn() && takes == 0 && host.commands.empty() && host.acceleratorCommands == 0);
        own([&] {
            CHECK(city.GetCurrentViewInputControl() == host.toolToCreate && (way == 2 || (log.heard.ends_with("s:key/0.0 ") && zone.heard == "s:keyup ")));
            CHECK(city.SetCurrentViewInputControl(&tool, 2));
        });
    }
    host.accelerator.found = true;
    // a zoom by wheel, command and key: asked for, whatever the drawing keeps (cSC43DRender::AsksFreely), and where there is no renderer nothing
    host.accelerator.command = kZoomIn;
    host.acceleratorCommands = takes = 0;
    for (const bool render : {true, false}) {
        if (render) host.freeView = {1, 0};
        stalls();
        CHECK(native::WhyHeld(*native::ActiveWinMgr(), &city, cGZMessage{kGZMsgMouseWheel, 20, 10, 0}).empty() && city.GZOnMouseWheel(20, 10, 0, 120));
        CHECK(!city.ProcessViewCommand(kZoomIn, false) && (!render || host.freeView == std::pair(3, 0)));
        Key(true, 0x43); Pump();
        CHECK(goesOn() && waits([&] { return queue.Empty(); }) && frames(done) && takes == 0 && host.acceleratorCommands == 0);
        CHECK(render ? host.freeView == std::pair(4, 0) : !host.freeView);
        host.freeView.reset();
    }
    {   // the simulation thread asks the window manager for the pointer (an effect's tick): that of the last event heard, not the main thread's own
        fakeinput::Move(33, 0);
        Pump();
        int x = 0, y = 0;
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] {
            const cRZPoint heard = cSC4View3DWin::ToolsPointer();
            native::ActiveWinMgr()->GetMousePosition(x, y);
            CHECK(x == heard.x && y == heard.y && x == 33);
            queue.pointerX = 7;
            native::ActiveWinMgr()->GetMousePosition(x, y);
        }});
        CHECK(frames(done) && x == 7);
        native::ActiveWinMgr()->GetMousePosition(x, y);
        CHECK(x == 33);
    }
    // ... and the contours need none
    host.contourAdds = takes = 0;
    const int removed = host.contourRemoves;
    stalls();
    city.ProcessViewCommand(kContours, false);
    CHECK(host.contourAdds + host.contourRemoves == removed);   // the city's owner makes it
    CHECK(goesOn() && waits([&] { return queue.Empty(); }) && frames(done) && host.contourAdds + host.contourRemoves - removed == 1 && takes == 0);
    host.canZone = zones;
    host.toolToCreate->Release();
    host.toolToCreate = nullptr;
}
void TestLineOfInput(ToolThread& hooks, FakeHost& host) {
    struct App final : cGZWin, platform::KeyCommands {
        std::string& heard;
        std::function<void(std::uint64_t)> onKey;
        std::function<void()> onMove;
        App(cIGZWinMgr* mgr, std::string& log) : cGZWin(mgr), heard(log) {}
        bool InputFree(const cGZMessage&) const override { return true; }
        bool KeyFree(const cGZMessage&) const override { return true; }
        std::uint32_t command = 0x6a935e45;   // of all keys down, and of Q up: the photo album, for which the city is taken
        std::uint32_t Command(std::uint32_t key, std::uint32_t, bool down) override { return down || key == 0x51 ? command : 0; }
        bool GZOnMouseMove(int, int, std::uint32_t) override {
            heard += "app:move/" + std::to_string(native::InputMods()) + " ";
            if (onMove) onMove();
            return true;
        }
        bool DoMessage(cGZMessage& m) override {
            if (m.type == kGZMsgCommand) heard += "app:command ";
            if (m.type != kMsgViewKey) return cGZWin::DoMessage(m);
            const platform::CityExclusive whole("command");   // as the application's window: it may have the focus itself
            const std::uint64_t key = reinterpret_cast<const cGZMessage*>(m.param3)->param1;
            heard += (m.param2 == kGZMsgKeyDown ? "app:down" : "app:up") + std::to_string(key) + "/" + std::to_string(native::InputMods()) + " ";
            if (onKey) onKey(key);
            return true;
        }
    };
    struct Dialog final : cGZWin {
        std::string& heard;
        Dialog(cIGZWinMgr* mgr, std::string& log) : cGZWin(mgr), heard(log) {}
        bool DoMessage(cGZMessage& m) override {
            if (m.type == kGZMsgKeyDown || m.type == kGZMsgCharacter) heard += "dialog:" + std::to_string(m.param1) + "/" + std::to_string(native::InputMods()) + " ";
            if (m.type == kGZMsgCharacter) static_cast<gz::cGZWinMgrBase*>(GetWindowManager())->EndModal(this, 1);
            return m.type == kGZMsgKeyDown || m.type == kGZMsgCharacter || cGZWin::DoMessage(m);
        }
    };
    using fakeinput::Key, fakeinput::Left, fakeinput::Live, fakeinput::Move, fakeinput::Pump, fakeinput::Text;
    auto& queue = platform::ToolEventQueue();
    native::WinMgr mgr;
    CHECK(mgr.Init());
    native::SetActiveWinMgr(&mgr);
    mgr.GetMainWindow()->SetArea(0, 0, 800, 600);
    std::string heard;
    ControlLog log;
    auto* city = new cSC4View3DWin(&mgr);
    auto* app = new App(&mgr, heard);
    CHECK(city->Init() && app->Init());
    app->SetArea(0, 0, 800, 600);
    app->SetID(0x2988bc85);
    city->SetArea(0, 0, 600, 600);
    CHECK(mgr.GetMainWindow()->ChildAdd(app) && app->ChildAdd(city->AsIGZWin()));
    mgr.GZSetFocus(city->AsIGZWin());
    log.tellsKeys = true;
    auto* tool = new TestControl(log);
    tool->AddRef();   // the change's message lets go of it
    CHECK(city->SetCurrentViewInputControl(tool, 0));
    g_toolView = city;
    hooks.app = true;
    queue.dropInput = &native::DropHeldInput;
    native::PublishToolState();
    const auto pump = [] { Pump(); };
    const auto frame = [] { InputFrame(); };
    const auto frames = [&](auto&& until) {
        const double limit = platform::PerfNowMs() + 5000;
        do frame(); while (!until() && platform::PerfNowMs() < limit);
        return until();
    };
    const auto done = [] { return !native::InputPending(); };
    const auto took = [&](std::string& what) {   // what was heard since the last time; the tool's is the simulation thread's
        const platform::CityExclusive own("script");
        return std::exchange(what, {});
    };
    std::atomic<bool> stall{false};
    const auto stalls = [&] { stall = true; queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] { while (stall) std::this_thread::yield(); }}); };
    const auto goesOn = [&] { stall = false; return frames(done); };
    mgr.modalPump = [&] { const platform::InputScope live(nullptr); CHECK(platform::OwnsCityLock() && !platform::CityStepsNow()); pump(); };
    {
        const WithoutCity loop;
        frame();   // from here on the city is free between frames
        CHECK(!platform::OwnsCityLock());
        auto& lock = platform::CityLockData();
        const std::uint64_t unnamed = lock.unnamedTakes;
        // a command that a window posted comes before the key behind it, and nobody takes the city for it
        mgr.PostMessageToTarget(app, kGZMsgCommand, 1, 0, 0);
        Key(true, 0x43);
        pump();
        CHECK(!platform::OwnsCityLock() && heard.starts_with("app:command "));
        CHECK(frames(done) && Same(took(heard), "app:command app:down67/0 ") && Same(took(log.heard), "s:key/0.0 "));
        // a key heard while another window has the focus can reach the application's shortcuts at once
        struct Field final : cGZWin {
            using cGZWin::cGZWin;
            bool KeyFree(const cGZMessage&) const override { return true; }
        };
        auto* field = new Field(&mgr);
        CHECK(field->Init() && app->ChildAdd(field));
        field->SetID(0x4000);
        mgr.GZSetFocus(field);
        Key(true, 0x43);
        CHECK(frames(done) && took(heard) == "app:down67/0 ");
        {   // keys without the city and without the city, also with the focus on a button in the view: one that nobody has a command for, a scroll's,
            // the pause and a speed, which are made before the click behind them
            static int takes;
            takes = 0;
            lock.beforeHook = [] { takes += platform::OnMainThread(); };
            auto* button = new gz::cGZWinBtn(&mgr);
            CHECK(button->Init() && city->ChildAdd(button));
            mgr.GZSetFocus(button);
            const std::uint32_t options = std::exchange(app->command, 0);
            took(log.heard);
            takes = 0;
            Key(true, 0x43); Key(false, 0x43);
            CHECK(frames(done) && takes == 0 && heard.empty() && Same(took(log.heard), "s:key/0.0 s:keyup/0.0 "));
            mgr.GZSetFocus(city->AsIGZWin());
            city->SetKeyAccelerator(&host.accelerator);
            host.accelerator.found = true;
            host.commands.clear();
            host.onCommand = [&] { log.heard += "command/" + std::to_string(platform::OwnsCityLock()) + ' '; };
            log.captures = true;
            queue.Push({.kind = platform::ToolEventKind::Call, .call = [] {}});
            CHECK(frames([&] { return queue.State().captures; }) && frames(done));
            took(log.heard);
            takes = 0;
            stalls();
            for (const std::uint32_t command : {0x6a935cd8u, 0x6a935cadu, 0x6a935cb2u, 0x6a935e1eu, 0x6a935e3fu, 0x6a9753eau, 0xcab22c64u, 0xac1f0449u}) {
                host.accelerator.command = command;
                Left(true, 20); Key(true, 0x43); Left(false, 20); pump();
                CHECK(goesOn() && takes == 0 && host.commands.back() == command);
                CHECK(took(log.heard).starts_with("s:down/0.1 s:key/0.1 command/0 s:up/0.0 "));   // and a move, if that has come
                takes = 0;
                stalls();
            }
            CHECK(goesOn());
            // what a reply sends to the tools is done too before the next input
            std::atomic<bool> answered{false};
            queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] {
                platform::ToolReplyQueue().Make([&] { stalls(), queue.Push({.kind = platform::ToolEventKind::KeyUp, .id = 0x43}); });
                answered = true;
            }});
            while (!answered) std::this_thread::yield();
            CHECK(native::WhyHeld(mgr, city, cGZMessage{kGZMsgKeyDown, 0x43, 0, 0}) == native::kWaitsForEarlier);
            CHECK(goesOn());
            // the grid, the contours, the drawing anew: the simulation thread's
            takes = host.acceleratorCommands = host.contourAdds = 0;
            host.commands.clear();
            for (const std::uint32_t command : {0x2a94a04bu, 0x6a935ce8u, 0x6a9391a0u}) {
                host.accelerator.command = command;
                Key(true, 0x43);
                CHECK(frames(done) && takes == 0);
            }
            CHECK(host.commands.empty() && host.acceleratorCommands == 0 && host.contourAdds == 1);
            // the options: a dialog, for which the city is taken by its name; the photos: by theirs
            host.accelerator.command = 0x6a935e2a;
            Key(true, 0x43); pump();
            for (const double limit = platform::PerfNowMs() + 5000; !queue.Asks() && platform::PerfNowMs() < limit;) std::this_thread::yield();
            CHECK(queue.Asks() && !queue.AwaitsMain() && takes == 0 && frames(done) && takes == 1 && std::exchange(host.acceleratorCommands, 0) == 1);
            takes = 0;
            host.accelerator.command = 0x6a935e45;
            Key(true, 0x43); pump();
            for (const double limit = platform::PerfNowMs() + 5000; !queue.AwaitsMain() && platform::PerfNowMs() < limit;) std::this_thread::yield();
            CHECK(queue.AwaitsMain() == "photo" && takes == 0);
            CHECK(frames(done) && takes == 1 && host.acceleratorCommands == 1);
            // one line, in the order in which it was made: all of this comes at once, and the photo in the middle takes the city by its name
            took(log.heard);
            takes = host.acceleratorCommands = 0;
            host.onAccelerator = [&] { CHECK(platform::OwnsCityLock() && platform::CityLockData().parkDepth == 1); log.heard += "photo "; };
            Left(true, 20); Move(21, 1); Left(false, 22); Key(true, 0x43); Left(true, 23); Move(24, 1); Left(false, 25); pump();
            CHECK(frames(done) && takes == 1 && host.acceleratorCommands == 1);
            const std::string line = took(log.heard);
            const std::size_t photo = line.find("s:key/0.0 photo "), first = line.find("s:down/0.1 s:move/0.1 s:up/0.0 "), second = line.rfind("s:down/0.1 s:move/0.1 s:up/0.0 ");
            CHECK(first == 0 && photo != std::string::npos && first < photo && photo < second && second != std::string::npos);
            // Ctrl+S between two clicks: the simulation thread writes the save, behind the first and ahead of the second, and nobody takes the city. For a
            // save that is the main thread's (a city without pictures) that one has it by its name. (`save`: app/SaveBeside.h's Ask.)
            const auto save = [&] { platform::BehindStep([&] { log.heard += platform::OnMainThread() ? "main " : "sim "; }); };
            const auto onCommand = std::exchange(host.onCommand, save);
            host.onAccelerator = save;
            for (const std::uint32_t command : {0x6a935e36u, 0x6a935e37u})
                for (const bool beside : {true, false}) {
                    host.accelerator.command = command;
                    host.savesBeside = beside;
                    takes = 0;
                    Left(true, 20); Left(false, 20); Key(true, 0x43); Left(true, 23); Left(false, 23); pump();
                    CHECK(frames(done) && takes == !beside);
                    const std::string heard = took(log.heard);
                    const std::size_t at = heard.find(beside ? "s:key/0.0 sim s:down/0.1 " : "s:key/0.0 main s:down/0.1 ");   // (a move may come behind the first)
                    CHECK((at != std::string::npos && heard.find("s:up/0.0 ") < at) || Same(heard, "the save between the clicks"));
                }
            host.onCommand = onCommand;
            takes = host.acceleratorCommands = 1;
            host.onAccelerator = nullptr;
            host.accelerator.command = 0x6a935e4b;   // the photo's frame: windows only
            Key(true, 0x43);
            CHECK(frames(done) && takes == 1 && host.acceleratorCommands == 1 && !host.commands.empty() && host.commands.back() == 0x6a935e4bu);
            host.onCommand = nullptr;
            TestToolKeys(*city, *tool, log, host, app->command, takes, stalls, goesOn, frames);
            host.accelerator.found = false;
            host.accelerator.command = 0x4242;
            city->SetKeyAccelerator(nullptr);
            app->command = options;
            log.captures = false;
            lock.beforeHook = nullptr;
            CHECK(city->ChildRemove(button));
        }
        mgr.GZSetFocus(city->AsIGZWin());
        CHECK(app->ChildRemove(field) && frames(done));
        took(log.heard);
        // each event has the keys and buttons it came with, whatever came with it in one pump, or after it while it waited
        log.captures = true;
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [] {}});
        CHECK(frames([&] { return queue.State().captures; }) && frames(done));
        const int presses = hooks.presses;
        Move(24);
        CHECK(frames(done) && hooks.presses == presses);
        took(log.heard);
        Key(true, 0x10, 1); Left(true, 20); Key(false, 0x10);
        CHECK(frames(done) && mgr.GZGetCapture() == city->AsIGZWin());
        CHECK(hooks.presses > presses);   // the next step comes for it
        CHECK(Same(took(log.heard), "s:key/1.0 s:down/1.1 s:keyup/0.1 "));
        // a drag: a move does not wait for a move, the release waits for all of them
        stalls();
        Live(4); pump();
        Move(21, 1); Live(0); pump();
        Move(22, 1); Left(false, 700); pump();
        CHECK(native::g_heldFor == native::kWaitsForEarlier && mgr.GZGetCapture());
        heard.clear();
        CHECK(goesOn() && took(heard) == "app:move/0 ");
        CHECK(took(log.heard).starts_with("s:move/4.1 s:move/0.1 s:up/0.0 "));   // and that the mouse left, if that has come
        // the first click after a load: this thread has the city until the frame's end hands it over, and the click's other half is of after that
        { const platform::CityExclusive load("load"); platform::SetCityUp(true); }
        Left(true, 20);
        pump();
        CHECK(platform::OwnsCityLock() && !native::InputPending());
        frame();
        CHECK(!platform::OwnsCityLock());
        Left(false, 20);
        CHECK(frames(done) && !mgr.GZGetCapture() && took(log.heard) == "m:down/0.1 s:up/0.0 ");
        // a posted press is one more in the line
        stalls();
        mgr.GZWinMsgPost_Mouse(kGZMsgMouseDownL, 20, 10, 0x10);
        Left(false, 20);
        pump();
        CHECK(native::g_heldFor == native::kWaitsForEarlier && mgr.GZGetCapture() && !mgr.MessagesWait());
        CHECK(goesOn());
        // the move that the release posts for the window under the mouse comes after it, with its keys, and nobody takes the city for that
        Move(20); Left(true, 20);
        CHECK(frames(done));
        took(heard);
        stalls();
        Live(2); pump();
        Left(false, 700); Live(0); pump();
        CHECK(!mgr.GZGetCapture() && !mgr.PumpBefore() && mgr.MessagesWait());
        mgr.Pump();   // nor in a frame's own pump
        CHECK(heard.empty());
        CHECK(goesOn() && took(heard) == "app:move/2 ");
        // a flush that the event before it asked for: what it takes is not sent, also the oldest, and what stays keeps its place
        took(log.heard);
        stalls();
        Left(true, 20); pump();
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [] { platform::ToolReplyQueue().Make([] { native::FlushInputMessageQueue(); }); }});
        Key(true, 0x41); Key(false, 0x41); Text("a"); Move(21, 1); Key(true, 0x42); Left(false, 20); pump();
        stall = false;
        for (const double limit = platform::PerfNowMs() + 5000; queue.Unfinished() && platform::PerfNowMs() < limit;) std::this_thread::yield();   // no frame: the gate has the reply
        CHECK(frames(done) && took(log.heard).starts_with("s:down/0.1 s:move/0.1 s:key/0.1 s:up/0.0 "));   // and a move, if that has come
        // a held key's repeat adds nothing behind its press; behind its release, for which no window has a command, it does
        stalls();
        Left(true, 20); pump();
        Key(true, 0x41); Key(false, 0x41); Key(true, 0x41); Key(true, 0x41, 0, true); Key(true, 0x42); Key(false, 0x42); Key(true, 0x42, 0, true); Left(false, 20); pump();
        heard.clear();
        CHECK(goesOn() && Same(took(heard), "app:down65/0 app:down65/0 app:down66/0 app:down66/0 "));
        // a key goes to the windows above, which open a dialog; the keys behind it are the dialog's, and Alt is down until it is there
        app->onKey = [&](std::uint64_t key) {
            if (key != 0x52) return;
            auto* dialog = new Dialog(&mgr, heard);
            dialog->AddRef();
            CHECK(dialog->Init() && mgr.DoModalWin(dialog) == 1);
            app->ChildRemove(dialog);
            mgr.GetMainWindow()->ChildRemove(dialog);
            dialog->Release();
            heard += "closed/" + std::to_string(native::InputMods()) + " ";
            Key(false, 0x51, 1);   // the pump that ends a dialog gives it all it has, as without the simulation thread
        };
        took(log.heard);
        Key(true, 0x52, 4); Key(false, 0x12); Key(true, 0x41, 8); Text("a");
        CHECK(frames([&] { return heard.find("app:up") != std::string::npos && done(); }));
        CHECK(took(heard) == "app:down82/4 dialog:65/8 dialog:97/8 closed/4 app:up81/1 " && took(log.heard) == "s:key/4.0 s:keyup/1.0 ");
        // the characters of a tool that hears them, in order with the keys: Windows sends the key's behind it
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [&log] { log.hearsChars = true; }});
        CHECK(frames([&] { return queue.State().chars; }) && frames(done));
        took(log.heard);
        static int takes;
        takes = 0;
        lock.beforeHook = [] { takes += platform::OnMainThread(); };
        Key(true, 0x10); Text("ab"); Key(false, 0x10); Text("c");
        CHECK(frames(done) && takes == 0 && took(log.heard) == "s:key/0.0 s:a/0.0 s:b/0.0 s:keyup/0.0 s:c/0.0 ");
        // the moves with the right or the middle button held need nobody; a middle press behind an event that waits keeps its place
        takes = 0;
        stalls();
        Left(true, 20); fakeinput::Middle(true, 21); Move(22, 3); fakeinput::Middle(false, 22); Left(false, 23); Move(24, 4); Move(25, 2); Move(26);
        pump();
        CHECK(native::g_heldFor == native::kWaitsForEarlier && native::g_buttons == 1);
        stall = false;
        CHECK(frames(done) && takes == 0 && Same(took(log.heard), "s:down/0.1 s:move/0.3 s:up/0.0 s:move/0.0 s:move/0.4 s:move/0.2 s:move/0.0 "));
        // what a window posts goes at once
        takes = 0;
        mgr.PostMessageToTarget(app, 0x77, 0, 0, 0);
        CHECK(mgr.MessagesWait() && mgr.PumpBefore() && !mgr.MessagesWait());
        // the focus of the game's window: one that pauses the game does so in its place in the line, and nobody takes the city for that
        fakeinput::Focus(false);
        pump();
        CHECK(!native::InputHeld());
        cSC4Simulator simulator;
        g_simulator = &simulator;
        native::InstallGamePauseServices();
        fakeinput::pause = [] { SC4GamePause(true, true, true, true, true); };
        const auto resumed = [&] {   // with the city: at once
            const platform::CityExclusive own("script");
            const bool paused = simulator.IsHiddenPaused() && native::GraphicsDrawPaused();
            SC4GamePause(false, true, true, true, true);
            return paused && !simulator.IsHiddenPaused() && !native::GraphicsDrawPaused();
        };
        const auto drained = [&] { return queue.Empty(); };
        stalls();
        Left(true, 20); pump();   // a press that is not finished: the focus waits for it
        fakeinput::Focus(true); pump();
        CHECK(native::g_heldFor == native::kWaitsForEarlier && !native::GraphicsDrawPaused());
        CHECK(goesOn() && frames(drained) && resumed());
        bool before = true, behind = false;
        const auto look = [&](bool& paused) { queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] { paused = simulator.IsHiddenPaused(); }}); };
        stalls();
        takes = 0;
        look(before);
        fakeinput::Focus(true); pump();
        look(behind);
        CHECK(!native::InputHeld() && native::GraphicsDrawPaused());
        stall = false;
        CHECK(frames(drained) && takes == 0 && resumed() && !before && behind);
        fakeinput::pause = nullptr;
        GetGamePauseServices() = {};
        g_simulator = nullptr;
        Left(false, 20);
        CHECK(frames(done));
        took(log.heard);
        // the right click that centres the view, with a key held too: the main thread takes no city
        const auto rightUp = [&](std::uint32_t flags) { return native::WhyHeld(mgr, city, cGZMessage{kGZMsgMouseUpR, 20, 10, std::uint64_t{flags} << 16}); };
        takes = 0;
        fakeinput::Right(true, 20);
        CHECK(frames(done) && rightUp(0).empty() && rightUp(2).empty());
        fakeinput::Right(false, 20);
        CHECK(frames(done) && !mgr.GZGetCapture() && takes == 0);
        {   // A click behind a zoom's or a turn's key waits for the new view's picture, and all that comes after it: nobody takes the city for that.
            Move(20);
            CHECK(frames(done));
            const auto own = [&](auto&& what) {   // the test's own takes do not count
                const int before = takes;
                { const platform::CityExclusive city("script"); what(); }
                takes = before;
            };
            own([&] { log.hearsChars = false; });
            const auto told = [&](std::string& what) { std::string all; own([&] { all.swap(what); }); return all; };
            const auto asked = [&](bool city = false) { host.viewWaits = true, host.showsCityView = !city; };   // ... and the city has it, not the picture
            const auto shown = [&] { host.viewWaits = false, host.showsCityView = true; };
            const auto waits = [&] {
                for (int i = 0; i < 3; ++i) frame();
                return native::InputHeld() && native::g_heldFor == native::kWaitsForView && queue.Empty();
            };
            const auto click = [] { Left(true, 20); Left(false, 20); };
            own([&] {
                log.handleKeyDown = true;
                host.cityPlace = platform::ToolEvent{.view = 8, .viewX = 100, .viewY = 50};
                native::PublishToolState();
            });
            told(log.heard), told(heard);
            // After a load all input waits for the first picture, a key and a move too; and should that not come, it goes on after a while.
            const cGZMessage key{kGZMsgKeyDown, 0x41, 0, 0}, move{kGZMsgMouseMove, 20, 10, 0};
            host.awaitsPicture = true;
            CHECK(native::WhyHeld(mgr, city, key) == native::kWaitsForView && native::WhyHeld(mgr, city, move) == native::kWaitsForView);
            CHECK(native::WhyHeld(mgr, city, move, 5001.0) != native::kWaitsForView);
            host.awaitsPicture = false;
            CHECK(native::WhyHeld(mgr, city, key) != native::kWaitsForView);
            // with its place on the picture that comes, not on the one it was made on; what was posted before it goes on, and wants no turn
            asked();
            Left(true, 20); Move(21, 1); Left(false, 22);
            CHECK(waits());
            asked(true);
            mgr.GZWinMsgPost_Mouse(kGZMsgMouseMove, 20, 10, 0);
            CHECK(waits() && !mgr.MessagesWait() && !mgr.GZGetCapture());
            own([&] {   // nor does it go with the city, or in a save; lockstep has no such wait
                fakeinput::Release();
                platform::FinishCityCalls();
                CHECK(native::InputHeld() && native::g_heldFor == native::kWaitsForView && log.heard.empty());
                const cGZMessage press{kGZMsgMouseDownL, 20, 10, 0x100000};
                CHECK(native::WhyHeld(mgr, city, press) == native::kWaitsForView);
                lock.mode = platform::SimThreadMode::Lockstep;
                CHECK(native::WhyHeld(mgr, city, press).empty());
                lock.mode = platform::SimThreadMode::Normal;
            });
            host.shownView = 8;
            shown();
            CHECK(frames(done) && Same(told(log.heard), "s:down/0.1 s:move/0.1 s:up/0.0 s:move/0.0 "));
            // not one over a panel
            asked(true);
            Left(true, 700); Left(false, 700); Move(20);
            CHECK(frames(done));
            // a pane over the view that is not enabled is none: the click goes through it (cGZWin::ProcessCursorMessage)
            auto* pane = new cGZWin(&mgr);
            CHECK(pane->Init() && app->ChildAdd(pane));
            pane->SetArea(0, 0, 600, 600);
            pane->SetFlag(kWinEnabled, false);
            pane->PullToFront();
            told(log.heard);
            click();
            CHECK(waits());
            shown();
            CHECK(frames(done) && app->ChildRemove(pane) && Same(told(log.heard), "s:down/0.1 s:up/0.0 s:move/0.0 "));
            asked(true);
            // the right click that centres the view waits too; the end of a pan does not, nor that button where a tool has it (the driving tool)
            fakeinput::Right(true, 20); fakeinput::Right(false, 20);
            CHECK(waits() && mgr.GZGetCapture() == city->AsIGZWin());
            shown();
            CHECK(frames(done) && !mgr.GZGetCapture());
            // ... nor one with Shift, which never centres it, though that key is up by now
            asked(true);
            Key(true, 0x10, 1); fakeinput::Right(true, 20); fakeinput::Right(false, 20); Key(false, 0x10);
            CHECK(frames(done) && !mgr.GZGetCapture());
            const auto takesRight = [&](bool on) { own([&] { log.takesRight = on; native::PublishToolState(); }); };
            takesRight(true);
            const int rights = log.upR;
            fakeinput::Right(true, 20); fakeinput::Right(false, 20);
            CHECK(frames(done) && log.upR == rights + 1);
            click();   // its left click does
            CHECK(waits());
            shown();
            CHECK(frames(done));
            takesRight(false);
            asked(true);
            fakeinput::Right(true, 20); Move(60, 4); fakeinput::Right(false, 60);
            CHECK(frames(done) && !mgr.GZGetCapture());
            shown();
            // a drag that was under way goes on, and ends
            Left(true, 20);
            CHECK(frames(done));
            told(log.heard);
            asked(true);
            Move(23, 1); Left(false, 24);
            CHECK(frames(done) && Same(told(log.heard), "s:up/0.0 "));
            // zoom, click, zoom, click: the second waits for the second picture. Zoom, click, Escape: the click is before the Escape
            log.keyed = [&] { host.viewWaits = true; };
            click(); Key(true, 0x5a); click(); Key(true, 0x1b);
            CHECK(waits());
            shown();
            CHECK(frames([&] { return native::g_heldFor == native::kWaitsForView; }) && waits() && Same(told(log.heard), "s:down/0.1 s:up/0.0 s:move/0.0 s:key/0.0 "));
            log.keyed = nullptr;
            shown();
            CHECK(frames(done) && Same(told(log.heard), "s:down/0.1 s:up/0.0 s:move/0.0 s:key/0.0 "));
            // so are the shortcuts, with a window's command that was posted before the click and a key for the windows above
            const auto shortcut = [&](std::uint32_t command) { own([&] { host.accelerator.found = command != 0; if (command) host.accelerator.command = command; }); };
            city->SetKeyAccelerator(&host.accelerator);
            own([&] { log.handleKeyDown = false; });
            host.commands.clear();
            host.onCommand = [&] { told(log.heard).swap(heard); };
            for (const std::uint32_t command : {0x6a935cadu, 0x6a935cb2u}) {   // the pause, a speed
                asked(true);
                shortcut(command);
                click(); Key(true, 0x43); Left(true, 30); Left(false, 30);
                CHECK(waits() && host.commands.empty() && told(log.heard).empty());
                shown();
                CHECK(frames(done) && host.commands == std::vector<std::uint32_t>{command} && Same(told(heard), "s:down/0.1 s:up/0.0 s:move/0.0 s:key/0.0 "));
                CHECK(Same(told(log.heard), "s:down/0.1 s:up/0.0 s:move/0.0 "));
                host.commands.clear();
            }
            host.onCommand = nullptr;
            shortcut(0);
            city->SetKeyAccelerator(nullptr);
            own([&] { log.handleKeyDown = true; });
            {   // an advice's link asked before the click has its tool in hand first: that tool hears the click
                ControlLog chosen;
                chosen.tellsKeys = true;
                const cRZAutoRefCount<TestControl> made(new TestControl(chosen));
                own([&] { host.toolToCreate = made; });
                asked(true);
                std::atomic<bool> ran{false};
                queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] { city->HearLink({kMsgViewCommand, kCmdViewCatalogItem, 0x6a2b245f, 5}); ran = true; }});
                while (!ran) std::this_thread::yield();
                click();
                CHECK(waits() && !mgr.MessagesWait() && chosen.downL == 0);
                shown();
                CHECK(frames(done) && told(log.heard).empty() && told(chosen.heard).find("down/0.1 ") != std::string::npos);
                own([&] {
                    host.toolToCreate = nullptr;
                    CHECK(city->SetCurrentViewInputControl(tool, 2));
                });
                CHECK(frames(done));
                told(log.heard);
            }
            // a picture that does not come: what is behind the click goes on after five seconds
            // (nobody hears that one, also while the city has not taken the wish, and shows the view it was not meant for)
            for (const bool city : {true, false}) {
                asked(city);
                click(); Key(true, 0x43);
                fakeinput::Later(4900);
                CHECK(waits());
                fakeinput::Later(200);
                CHECK(frames(done) && Same(told(log.heard), "s:key/0.0 "));
            }
            // the player goes to another window: that is not kept waiting, and the click before it is nobody's; one after it waits
            click(); fakeinput::Focus(false); Left(true, 30); Left(false, 30);
            CHECK(waits() && told(log.heard).empty());
            shown();
            CHECK(frames(done) && Same(told(log.heard), "s:down/0.1 s:up/0.0 s:move/0.0 "));
            asked(true);
            // the city is left: nobody hears of it
            click(); Key(true, 0x43);
            CHECK(waits());
            own([&] { queue.Drop(); native::PublishToolState(); });
            CHECK(!native::InputHeld());
            // a dialog comes up: that one hears what the player does from then on, and at once. A drag that waited to end does so, and the release
            // of a press that is given up is nobody's either
            shown();
            Left(true, 20);
            CHECK(frames(done));
            told(log.heard);
            asked(true);
            fakeinput::Right(true, 20); fakeinput::Right(false, 20); Left(false, 21); Key(true, 0x41); Left(true, 22); fakeinput::Right(true, 22);
            CHECK(waits());
            told(heard);
            own([&] {
                int pumps = 0;
                const auto before = std::exchange(mgr.modalPump, [&] {
                    pump();
                    if (pumps++ == 0) Text("a");
                    if (pumps > 20) mgr.EndModal(nullptr, 1);
                });
                auto* dialog = new Dialog(&mgr, heard);
                dialog->AddRef();
                CHECK(dialog->Init() && mgr.DoModalWin(dialog) == 1);
                app->ChildRemove(dialog);
                mgr.GetMainWindow()->ChildRemove(dialog);
                dialog->Release();
                mgr.modalPump = before;
                CHECK(pumps == 2);
            });
            shown();
            CHECK(frames(done) && Same(told(heard), "dialog:97/0 ") && native::g_buttons == 5);
            asked(true);   // the right button's centres nothing then, so it waits for no picture
            fakeinput::Right(false, 22);
            CHECK(frames(done) && native::g_buttons == 1);
            shown();
            Move(23, 1); Left(false, 24);
            CHECK(frames(done) && Same(told(log.heard), "m:up/0.0 ") && native::g_buttons == 0);
            CHECK(takes == 0);
            own([&] { host.cityPlace.reset(), host.shownView = 7, log.handleKeyDown = false; });
        }
        lock.beforeHook = nullptr;
        Live(1), pump();   // as before these
        CHECK(frames(done));
        took(log.heard);
        CHECK(lock.unnamedTakes == unnamed);   // no click and no key of all these took the city but by a name
    }
    // a script's steps of a drag (the verb viewdrag), each in its place behind what still waits
    queue.Push({.kind = platform::ToolEventKind::Call, .call = [] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }});
    {
        const WithoutCity outside;
        const native::ScriptRuns script;
        for (const auto& [type, x, flags] : {std::tuple{kGZMsgMouseMove, 20, 0u}, {kGZMsgMouseDownL, 20, 0x10u}, {kGZMsgMouseMove, 30, 0x10u}, {kGZMsgMouseUpL, 30, 0u}}) {
            native::PlayScriptInput(frame, &native::InputPending, [&] { mgr.GZWinMsgPost_Mouse(type, x, 10, flags); });
            CHECK(!native::InputPending());
        }
    }
    const std::string dragged = took(log.heard);
    CHECK(dragged.starts_with("s:move/1.0 s:down/1.0 s:move/1.0 s:up/1.0 ") || Same(dragged, "s:move/1.0 s:down/1.0 s:move/1.0 s:up/1.0 ..."));
    // also with the city: while the end of the one before is still to come
    queue.AwaitMain([&] { heard += "step "; }, "photo");
    CHECK(native::WhyHeld(mgr, city, cGZMessage{kGZMsgKeyDown, 0x41, 0, 0}) == native::kWaitsForEarlier);
    native::HandleToolEvents();
    CHECK(took(heard) == "step ");
    CHECK(native::WhyHeld(mgr, city, cGZMessage{kGZMsgKeyDown, 0x41, 0, 0}).empty());
    // ... and what was posted comes first there too, while the next is still in the line: what it flushes is not sent
    app->onMove = [] { native::FlushInputMessageQueue(); };
    mgr.GZWinMsgPost_Mouse(kGZMsgMouseMove, 700, 10, 0);
    Key(true, 0x41); Key(false, 0x41);
    pump();
    CHECK(done() && took(log.heard).find("key") == std::string::npos);
    app->onMove = nullptr;
    // the city is left with a key, and with a click made in it behind that: what comes after the city hears nothing of it, and its input does not wait
    app->onKey = [&](std::uint64_t) { queue.Drop(); };
    took(heard);
    {
        const WithoutCity loop;
        frame();
        Key(true, 0x53); Move(700); Left(true, 700);
        CHECK(frames(done) && took(heard) == "app:down83/0 " && !queue.Unfinished());
        CHECK(native::g_buttons == 1);   // nobody heard of that press, but the button is down
        Left(false, 700);
        CHECK(frames(done) && native::g_buttons == 0);
        // ... and the other way round: a press that was handled, whose release goes with the city
        Left(true, 700);
        CHECK(frames(done) && native::g_buttons == 1);
        Key(true, 0x53); Left(false, 700);
        CHECK(frames(done) && native::g_buttons == 0);
    }
    queue.dropInput = nullptr;
    hooks.app = false;
    g_toolView = nullptr;
    CHECK(city->RemoveCurrentViewInputControl(false) && mgr.Shutdown());
    native::SetActiveWinMgr(nullptr);
    platform::ToolReplyQueue().Drop();
    tool->Release();
}
// The view's hidden pause with the game's own simulator and its seam (app/SimulatorView.h). Beside the simulation thread a turn, a zoom or a
// scroll makes none. One from before (here of a hidden worker, as in a tutorial city) still ends in its time, also when the view moves meanwhile:
// a paint asks the simulation thread for it and takes nothing. While a dialog is up it waits: behind a parked one until that is gone, behind a
// tool's one until its answer is in.
void TestHiddenPauseEnds(cSC4View3DWin& view, ToolThread& hooks, FakeHost& host) {
    view.DoTemporarySimHiddenResume();   // of before
    cSC4Simulator simulator;   // never started: paused by nobody
    static cSC4Simulator* city;
    city = &simulator;
    native::SimulatorView sink([] { return city; });
    ISimulatorPauseSink* const before = std::exchange(View3DWinTestAccess::PauseSink(view), &sink);
    const bool painted = std::exchange(View3DWinTestAccess::PaintEnabled(view), true), without = host.withoutCity;
    g_toolView = &view;
    hooks.app = true;
    platform::ToolEvents& queue = platform::ToolEventQueue();
    static int takes;
    platform::CityLockData().beforeHook = [] { takes += platform::OnMainThread(); };
    const auto held = [&] {
        platform::CityHideWorker(true);
        view.DoTemporarySimHiddenPause();
        platform::CityHideWorker(false);
        g_ticks += 2100;
        view.RotateLeft();   // does not hold it longer
        CHECK(simulator.IsHiddenPaused());
    };
    const auto paint = [&] {
        const platform::PaintScope scope(true);
        host.withoutCity = platform::PaintsFreely();
        CHECK(view.GZPaint() && !View3DWinTestAccess::SimHidden(view));
    };
    const auto done = [&] { return LetTheOwner([&] { return queue.Empty(); }); };
    CHECK(view.RotateLeft() && view.SetZoom(1) && !simulator.IsHiddenPaused() && !View3DWinTestAccess::SimHidden(view));   // the city runs on
    const bool scrollsFreely = std::exchange(host.freeScroll, true);
    host.freeScrolls.clear();
    view.SetScrolling(true, 0.0f, 2.0f);
    g_ticks += 20;
    {
        const WithoutCity free;
        paint();   // it checks that no pause is left
    }
    CHECK(done() && host.freeScrolls.size() == 1 && !simulator.IsHiddenPaused());   // ... after a scroll
    View3DWinTestAccess::Scrolling(view) = false;
    host.freeScrolls.clear();
    host.freeScroll = scrollsFreely;
    held();
    {
        const WithoutCity free;
        takes = 0;
        paint();
        CHECK(takes == 0);
    }
    CHECK(done() && !simulator.IsHiddenPaused());
    held();
    {
        const platform::CityExclusive dialog("dialog");
        paint();
        CHECK(!queue.Empty() && simulator.IsHiddenPaused());
    }
    CHECK(done() && !simulator.IsHiddenPaused());
    held();
    bool heldAtAnswer = false;
    queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] { platform::AskPlayer([] { return true; }, [&](bool) { heldAtAnswer = simulator.IsHiddenPaused(); }); }});
    CHECK(LetTheOwner([] { return platform::CityLockData().asking.load(); }));
    {
        const WithoutCity free;
        paint();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(!queue.Empty());
    }
    CHECK(simulator.IsHiddenPaused());
    queue.ShowAsked();
    CHECK(done() && heldAtAnswer && !simulator.IsHiddenPaused());
    platform::CityLockData().beforeHook = nullptr;
    hooks.app = false;
    g_toolView = nullptr;
    host.withoutCity = without;
    View3DWinTestAccess::PaintEnabled(view) = painted;
    View3DWinTestAccess::PauseSink(view) = before;
}
// The camera moves on in the city's step while the mouse rests: the tools hear of the mouse from the simulation thread.
void TestViewMovesUnderMouse(cSC4View3DWin& view, ToolThread& hooks, std::uint32_t type) {
    ControlLog log;
    auto* const tool = new TestControl(log);
    tool->AddRef();
    view.SetCurrentViewInputControl(tool, 2);
    auto* const server = new cGZMessageServer2();
    server->AddRef();
    server->HoldForWindows(&native::IsMainSide);
    for (const std::uint32_t heard : {0xa6b79612u, 0xa6b79602u}) server->AddNotification(&view, heard);
    SL::spMS2 = server;
    g_toolView = &view;
    hooks.app = true;
    platform::ToolEvents& queue = platform::ToolEventQueue();
    const std::uint8_t focus = std::exchange(View3DWinTestAccess::FocusState(view), 1);
    const auto references = [&] { view.AddRef(); return view.Release(); };
    queue.Publish(view.ToolsNow());
    const std::uint32_t before = references();
    queue.Push({.kind = platform::ToolEventKind::Call, .call = [&] {   // a step's send, and its end
        cRZMessage2Standard moved;
        moved.SetVoid1(&log);   // as the camera sends it (cSC4CameraControl)
        moved.SetType(type);
        server->MessageSend(&moved);
        server->ReleaseFree();
    }});
    CHECK(LetTheOwner([&] { return queue.Empty(); }));
    {
        const WithoutCity free;
        server->SendFree();
    }
    CHECK(LetTheOwner([&] { return queue.Empty(); }) && references() == before && log.heard == "s:move " && log.drawn == std::vector{static_cast<std::uint32_t>(log.lastX + 1)});   // the count is no atomic one
    log.heard.clear();   // several while the city is busy, in a drag: the tools hear the last, and the next click waits for none of them then
    queue.Push({.kind = platform::ToolEventKind::Call, .call = [] {}});
    for (int x = 0; x < 3; ++x) queue.Push({.x = x, .mods = 0x10, .resting = true});
    CHECK(LetTheOwner([&] { return !queue.Unfinished(); }) && log.heard == "s:move " && log.lastX == 2);
    view.DoTemporarySimHiddenResume();
    View3DWinTestAccess::FocusState(view) = focus;
    hooks.app = false;
    g_toolView = nullptr;
    SL::spMS2 = nullptr;
    for (const std::uint32_t heard : {0xa6b79612u, 0xa6b79602u}) server->RemoveNotification(&view, heard);
    server->Release();
    CHECK(view.RemoveCurrentViewInputControl(false));
    tool->Release();
    platform::ToolReplyQueue().Run();
    queue.Publish(view.ToolsNow());
}
// What is no figure of the simulation thread's: it hears the view's message at once and asks the main thread for the dialog, or for what a
// script's command does. A failed budget that finds dialogs unsafe is posted again by a paint without the city.
void TestViewAsksMainThread(cSC4View3DWin& view, ToolThread& hooks, FakeHost& host) {
    auto* const server = new cGZMessageServer2();
    server->AddRef();
    server->HoldForWindows(&native::IsMainSide);
    platform::ToolEvents& queue = platform::ToolEventQueue();
    const auto send = [&](cIGZMessage2* message) {
        server->AddNotification(&view, message->GetType());
        const int requests = host.regionRequests;
        hooks.step = [&] { server->MessageSend(message); };
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [] {}});
        CHECK(LetTheOwner([&] { return queue.Asks(); }) && host.regionRequests == requests);
        queue.ShowAsked();
        CHECK(LetTheOwner([&] { return queue.Empty(); }));
        server->RemoveNotification(&view, message->GetType());
        return host.regionRequests - requests;
    };
    const auto& deferred = View3DWinTestAccess::Deferred(view);
    cRZMessage2Standard failed;
    failed.AddRef();
    failed.SetType(0xaa5cf1e3);
    host.popupSafe = host.popupEnabled = true;
    CHECK(send(&failed) == 1 && deferred.empty());
    // no dialog now: the main thread hears of it, and is not asked to take the city
    const auto hears = [&](cIGZMessage2* message, auto&& done) {
        server->AddNotification(&view, message->GetType());
        hooks.step = [&] { server->MessageSend(message); };
        queue.Push({.kind = platform::ToolEventKind::Call, .call = [] {}});
        CHECK(LetTheOwner(done) && !queue.Asks());
        server->RemoveNotification(&view, message->GetType());
    };
    host.popupSafe = false;
    hears(&failed, [&] { return queue.Empty(); });
    CHECK(deferred.empty() && !queue.AwaitsMain());
    platform::ToolReplyQueue().Run();
    CHECK(deferred.size() == 1);
    const bool painted = std::exchange(View3DWinTestAccess::PaintEnabled(view), true), without = std::exchange(host.withoutCity, true);
    host.server.posted.clear();
    CHECK(view.GZPaint() && deferred.size() == 1 && host.server.posted.empty());   // not in every picture
    View3DWinTestAccess::DeferredAt(view) = 0;
    CHECK(view.GZPaint() && deferred.empty() && host.server.posted == std::vector<std::uint32_t>{0xaa5cf1e3});
    host.withoutCity = without;
    View3DWinTestAccess::PaintEnabled(view) = painted;
    host.popupEnabled = false;
    struct Command final : cRZMessage2Standard {   // as the command dispatcher's (gz/CommandServer.h), without parameters
        bool QueryInterface(std::uint32_t iid, void** out) override {
            if (iid != 0x4b99446a) return cRZMessage2Standard::QueryInterface(iid, out);
            *out = this;
            return true;
        }
    } command;
    command.AddRef();
    // a script's command: to the region by its name, the contours by the simulation thread, the tool tips by the main one without the city
    command.SetType(0x6a935e39);
    const int requests = host.regionRequests, contours = host.contourAdds + host.contourRemoves;
    hears(&command, [&] { return static_cast<bool>(queue.AwaitsMain()); });
    CHECK(queue.AwaitsMain() == "leave" && host.regionRequests == requests);
    queue.Drain([](const auto&) {});
    CHECK(!queue.AwaitsMain() && host.regionRequests == requests + 1);
    command.SetType(0x2a94a04b);
    for (int made = 1; made <= 2; ++made) {   // and back
        hears(&command, [&] { return queue.Empty(); });
        CHECK(!queue.AwaitsMain() && host.contourAdds + host.contourRemoves == contours + made);
    }
    command.SetType(0x6aa9fe51);
    const std::uint8_t tips = host.preferences[0xf0a];
    hears(&command, [&] { return queue.Empty(); });
    CHECK(!queue.AwaitsMain() && host.preferences[0xf0a] == tips);
    platform::ToolReplyQueue().Run();
    CHECK(std::exchange(host.preferences[0xf0a], tips) == (tips == 0));
    cRZMessage2Standard shown;
    for (const std::uint32_t type : {0x0ab99380u, 0xca1b1e64u, 0xaa1b2002u}) {
        shown.SetType(type);
        CHECK(view.Needs(&shown) == platform::ListenerNeeds::Need::Free);
    }
    server->Release();
}

// The leftover buttons (P5 slice 12), each without the city. The day / night palette shows the choice at once, before the city has it.
void TestLeftoverButtons(cSC4View3DWin& view, FakeMgr& mgr, ToolThread& hooks, FakeHost& host) {
    const auto button = [](std::uint32_t id) { return cGZMessage{kGZMsgCommand, gz::kBtnCmdActivated, id, 0}; };
    const auto settle = [] {
        for (const double limit = platform::PerfNowMs() + 5000; !platform::ToolEventQueue().Empty() && platform::PerfNowMs() < limit;) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return platform::ToolEventQueue().Empty();
    };
    platform::ToolEventQueue().Publish(view.ToolsNow());
    for (const std::uint32_t id : {0x4992046au, 0xe9920494u, 0x2a4fbb08u, 0x8a4fbaeau}) CHECK(view.HearsFree(button(id)));   // zoom and turn
    // the toolbar away and back, the date, which nothing hears
    for (const std::uint32_t id : {0x44u, 0x43u, 0xaa75ca06u}) CHECK(view.HearsFree(button(id)));

    auto* const palette = new cGZWin(&mgr);
    palette->AddRef();
    host.scriptWindows[0xca35cbed] = palette;
    FakePanelButton* choices[3];
    constexpr std::uint32_t kChoices[3] = {0xca35cb74, 0xca35cb76, 0xca35cb78};
    for (int i = 0; i < 3; ++i) {
        choices[i] = new FakePanelButton(&mgr);
        choices[i]->SetID(kChoices[i]);
        palette->ChildAdd(choices[i]);
    }
    const auto shown = [&](int mode) { return choices[0]->IsOn() == (mode == 0) && choices[1]->IsOn() == (mode == 1) && choices[2]->IsOn() == (mode == 2); };
    const auto click = [&](std::uint32_t id) {
        cGZMessage message = button(id);
        CHECK(view.HearsFree(message));
        view.DoMessage(palette, message);
    };
    host.visualTimeMode = 0;
    hooks.stops = true;
    {
        const WithoutCity free;
        click(0xa9ed5617);
        CHECK(View3DWinTestAccess::SecondaryMenu(view) == palette && shown(0));
        for (const int mode : {2, 1}) {
            click(kChoices[mode]);
            CHECK(host.visualTimeMode == 0 && shown(mode));
        }
    }
    hooks.stops = false;
    hooks.HandleToolEvents();
    CHECK(host.visualTimeMode == 1 && shown(1));
    click(kChoices[2]);   // with the city: at once
    CHECK(host.visualTimeMode == 2 && shown(2) && platform::ToolEventQueue().Empty());
    host.visualTimeMode = 0;
    view.CloseSecondaryMenu();

    host.cityWorks.clear();
    {
        const WithoutCity free;
        click(0x0992fd36);
        click(0xebf9e342);
        CHECK(settle());
    }
    CHECK(host.cityWorks == "s:disaster s:street ");
    click(0x0992fd36);
    click(0xebf9e342);
    CHECK(host.cityWorks == "s:disaster s:street m:disaster m:street ");
    host.scriptWindows.erase(0xca35cbed);
    palette->Release();
    platform::ToolReplyQueue().Run();
    // the keys that stop the animation and take it a picture on (a cheat's): the city's work, as with the mod off in the same order
    const std::uint16_t cheat = std::exchange(View3DWinTestAccess::Unknown1c8(view), std::uint16_t{0x0101});
    host.cityWorks.clear();
    {
        const WithoutCity free;
        for (const std::uint32_t command : {0x6a9753edu, 0x6a9753eau, 0x6a9753eau}) CHECK(!cSC4View3DWin::TakesCityAs(command) && !view.ProcessViewCommand(command, false));
        CHECK(settle());
    }
    CHECK(host.cityWorks == "s:picture s:animation s:goes on ");
    View3DWinTestAccess::Unknown1c8(view) = cheat;

    // the options and the obliterate dialog: the click takes the city for them, behind what waits, and the simulation stands
    struct AskingUi final : CatalogUiHost {
        FakeHost& host;
        AskingUi(cIGZWinMgr* m, FakeHost& h) : CatalogUiHost(m), host(h) {}
        bool PopupModalDialogsEnabled() override { host.CityWork("obliterate "); return false; }
    } ui(&mgr, host);
    nSC4UI::INSC4UIHost* const before = nSC4UI::Host();
    nSC4UI::SetHost(&ui);
    const bool allowed = std::exchange(host.canZone, true);
    constexpr std::pair<std::uint32_t, std::uint32_t> kDialogs[] = {{0xca58ebb7, 0x6a935e2a}, {0x098f4f6c, 0x6a935e2d}, {0xa98f4f88, 0x6a935e34}, {0xaa5543a1, 0x2a94a5b6}};
    host.cityWorks.clear();
    hooks.stops = true;
    const int parked = platform::CityLockData().parkDepth;
    for (const auto& [id, command] : kDialogs) {
        CHECK(view.HearsFree(button(id)));
        const WithoutCity free;
        platform::CityCall([&host] { host.CityWork("before "); });
        view.ProcessViewCommand(command, false);
        CHECK(!platform::OwnsCityLock());
    }
    hooks.stops = false;
    CHECK(host.cityWorks == "m:before m:game m:before m:video m:before m:audio m:before m:obliterate " && platform::CityLockData().parkDepth == parked);
    host.canZone = allowed;
    nSC4UI::SetHost(before);
}
// The global terrain tools and the edges' work: the click takes the city for them, behind what waits. The mission panel's Escape: a call.
void TestPlayersWork(cSC4View3DWin& view, ToolThread& hooks, FakeHost& host) {
    const auto button = [&](std::uint32_t id) { return cGZMessage{kGZMsgCommand, gz::kBtnCmdActivated, id, 0}; };
    ControlLog log;
    auto* const tool = new TestControl(log);
    tool->AddRef();
    CHECK(view.SetCurrentViewInputControl(tool, 0));
    platform::ToolEventQueue().Publish(view.ToolsNow());
    hooks.stops = true;
    host.terrain.alone = 0;
    const int parked = platform::CityLockData().parkDepth;
    for (const std::uint32_t id : {0x0aa44504u, 0x0aa44505u, 0x4a551a6bu, 0u}) {   // two buttons, the edges, a catalog's item
        cGZMessage click = id ? button(id) : cGZMessage{kMsgViewCommand, kCmdViewCatalogItem, 0x6a5ac478, 3};
        CHECK(id ? view.HearsFree(click) : view.InputFree(click));
        log.heard.clear();
        const int before = host.terrain.alone + host.reconciled;
        const WithoutCity free;
        CHECK(view.GZOnMouseMove(20, 20, 0));
        id ? view.DoMessage(&view, click) : view.DoMessage(click);
        CHECK(log.heard == "m:move " && host.terrain.alone + host.reconciled == before + 1 && !platform::OwnsCityLock());
    }
    CHECK(host.terrain.alone == 3 && host.reconciled == 1 && platform::CityLockData().parkDepth == parked);
    CHECK(view.HearsFree(button(0x0aa44502)) && view.HearsFree(button(0x0aa44503)));

    hooks.stops = false;
    const auto wait = [](auto&& until) {
        for (const double limit = platform::PerfNowMs() + 5000; !until(); std::this_thread::sleep_for(std::chrono::milliseconds(1)))
            if (platform::PerfNowMs() > limit) return false;
        return true;
    };
    cGZMessage escape = button(0x4bb92c1f);
    CHECK(view.HearsFree(escape));
    log.heard.clear();
    {   // another tool: nothing, and no turn
        const WithoutCity free;
        view.DoMessage(&view, escape);
        CHECK(wait([] { return platform::ToolEventQueue().Empty(); }));
    }
    CHECK(log.heard.empty());
    tool->SetID(0x2b709676);   // the drive's
    {
        const WithoutCity free;
        view.DoMessage(&view, escape);
        CHECK(wait([] { return platform::ToolEventQueue().Empty(); }));
    }
    CHECK(log.heard == "s:key " && log.keys.back() == 0x1b);
    CHECK(view.RemoveCurrentViewInputControl(false));
    tool->Release();
    platform::ToolReplyQueue().Run();
    platform::ToolEventQueue().Publish(view.ToolsNow());
}
// Port (simulation thread): a mission's message needs no city; both texts are read with the city, by call.
void TestMissionTexts(cSC4View3DWin& view, FakeMgr& mgr, FakeHost& host) {
    auto* panel = new cGZWin(&mgr);
    auto* condition = new cGZWin(&mgr);
    auto* progress = new cGZWin(&mgr);
    panel->AddRef();
    condition->SetID(0x8c087e51);
    progress->SetID(0x6c3cb626);
    panel->ChildAdd(condition);
    panel->ChildAdd(progress);
    cIGZWin* const before = std::exchange(View3DWinTestAccess::MissionPanel(view), panel);
    const auto state = std::exchange(host.missionState, {.active = true, .hasCondition = true, .condition = cRZString("Reach Target"),
                                                          .progress = cRZString("Target 2 of 3")});
    const bool manager = std::exchange(host.missionManager, true);
    cRZMessage2Standard next;   // the next target, as a copy of the message: without its situation
    next.SetType(0xac083d7d);
    {
        const WithoutCity free;
        CHECK(view.Needs(&next) == platform::ListenerNeeds::Need::Free && view.DoMessage(&next));
        CHECK(std::strcmp(condition->GetCaption().ToChar(), "Reach Target") != 0);   // not read here
        for (const double limit = platform::PerfNowMs() + 5000;
             std::strcmp(progress->GetCaption().ToChar(), "Target 2 of 3") != 0 && platform::PerfNowMs() < limit;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            platform::ToolReplyQueue().Run();
        }
        CHECK(std::strcmp(condition->GetCaption().ToChar(), "Reach Target") == 0);
        CHECK(std::strcmp(progress->GetCaption().ToChar(), "Target 2 of 3") == 0);
    }
    View3DWinTestAccess::MissionPanel(view) = before;
    host.missionState = state;
    host.missionManager = manager;
    host.missionTexts = 0;
    panel->Release();
}

// Ours, the "Pick" key's command (J), with the city in hand: what the host finds under the pointer becomes the tool, a lot turned as it stands.
constexpr std::uint32_t kPick = 0x0cbc4f06u, kPickText = 0x0cbc4f07u, kNoSound = 0x495a6d86u;
void TestPick(cSC4View3DWin& view, FakeMgr& mgr, FakeHost& host) {
    // which tool: a piece of road and rail is a road, a pole a power line; a building of the menus its lot, on cells that kept a zone too; a house
    // (no menu has it: lot 0) and an empty cell give their zone, a farm 7, a landfill 0xe; a tree, water, bare ground and a zone without a tool nothing
    const auto of = [](std::uint32_t networks, std::uint32_t zone, std::uint32_t lot) { const Picked p = PickedOf(networks, zone, lot, 6); return std::tuple(p.kind, p.id, p.facing); };
    CHECK(of(1u << 0 | 1u << 1, 0, 0) == std::tuple(Picked::kNetwork, 0u, 0) && of(1u << 5, 2, 9) == std::tuple(Picked::kNetwork, 5u, 0));
    CHECK(of(0, 1, 0) == std::tuple(Picked::kZone, 1u, 0) && of(0, 5, 0) == std::tuple(Picked::kZone, 5u, 0) && of(0, 7, 0) == std::tuple(Picked::kZone, 7u, 0));
    CHECK(of(0, 0xe, 0) == std::tuple(Picked::kZone, 0xeu, 0) && of(0, 0xf, 9) == std::tuple(Picked::kLot, 9u, 2));
    CHECK(of(0, 6, 9) == std::tuple(Picked::kLot, 9u, 2));   // a clinic placed on cells that were zoned
    for (const std::uint32_t taken : {0x4au, 0x4fu, 0x0003004fu, 0x4eu, 0x0003004eu, 0u}) {   // a key pack's J or O stays its own; with modifiers (the game has one on O) it is another key
        host.accelerator.taken = taken;
        host.accelerator.registered.clear();
        auto* const other = new cSC4View3DWin(&mgr);
        other->AddRef();
        View3DWinTestAccess::Coverage(*other) = &host.coverage;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> ours = {{0x4au, kPick}, {0x4fu, 0x0cbc4f08u}, {0x4eu, 0x0cbc4f09u}};
        std::erase_if(ours, [&](const auto& bound) { return bound.first == taken; });
        CHECK(other->Init() && host.accelerator.registered == ours);
        CHECK(other->Shutdown());
        other->Release();
    }
    CHECK(of(0, 0, 0) == std::tuple(Picked::kNone, 0u, 0) && of(0, 0xa, 0) == std::tuple(Picked::kNone, 0u, 0));
    struct { int placeLots, zoningAsks, pickAsks; std::uint32_t lastPlaceLot; std::vector<int> buttonTools; std::vector<std::uint32_t> toolTypes; } const before{
        host.placeLots, host.zoningAsks, host.pickAsks, host.lastPlaceLot, host.buttonTools, host.toolTypes};
    const bool zones = std::exchange(host.canZone, true);
    cSC4ViewInputControl* const made = std::exchange(host.toolToCreate, nullptr);
    const int panel = std::exchange(View3DWinTestAccess::CurrentPanel(view), 1);
    for (int facing = 0; facing < 4; ++facing) {   // a plug-in's lot has a number as any other
        host.picked = {.kind = Picked::kLot, .id = 0x8bd88057u, .facing = facing};
        view.ProcessViewCommand(kPick);
        CHECK(host.lastPlaceLot == 0x8bd88057u && host.lastFacing == facing && host.pickX == 33 && host.pickAsks == before.pickAsks + facing + 1);
    }
    host.picked = {.kind = Picked::kNetwork, .id = 3};
    view.ProcessViewCommand(kPick);
    CHECK(!host.buttonTools.empty() && host.buttonTools.back() == 103);
    {   // a road with a turning lane: the road tool, and one Tab
        struct Tool final : cSC4ViewInputControl {
            std::vector<std::uint32_t> keys;
            bool OnKeyDown(std::uint32_t key, std::uint32_t) override { return keys.push_back(key), true; }
        };
        cSC4ViewInputControl* const inHand = view.GetCurrentViewInputControl();
        inHand->AddRef();
        for (const bool lane : {false, true}) {
            auto* const road = new Tool;
            road->AddRef();
            host.toolToCreate = road;
            host.picked = {.kind = Picked::kNetwork, .id = 0, .turningLane = lane};
            view.ProcessViewCommand(kPick);
            CHECK(host.buttonTools.back() == 100 && road->keys == (lane ? std::vector<std::uint32_t>{0x09} : std::vector<std::uint32_t>{}));
            host.toolToCreate = nullptr;
            road->Release();
        }
        CHECK(view.SetCurrentViewInputControl(inHand, 2));
        inHand->Release();
    }
    host.picked = {.kind = Picked::kZone, .id = 7};
    view.ProcessViewCommand(kPick);
    CHECK(!host.toolTypes.empty() && host.toolTypes.back() == 7);
    // nothing to pick: the "no" sound and no tool. A reward that stands: its menu item's name and text at the cursor, no tool either
    const int lots = host.placeLots, asks = host.pickAsks;
    const std::size_t sounds = host.uiSounds.size();
    host.picked = {};
    view.ProcessViewCommand(kPick);
    CHECK(host.uiSounds.size() == sounds + 1 && host.uiSounds.back() == kNoSound && host.placeLots == lots);
    host.picked = {.kind = Picked::kLot, .id = 0x77, .enabled = false, .name = "City hall", .text = "Seat.\n\nOne in Oakville only."};
    view.ProcessViewCommand(kPick);
    auto& texts = View3DWinTestAccess::CursorText(view);
    CHECK(host.placeLots == lots && host.uiSounds.size() == sounds + 1 && !texts.empty() && texts.back().key == kPickText);
    CHECK(!texts.empty() && std::string(texts.back().line1.ToChar()) == "City hall" && std::string(texts.back().line2.ToChar()) == "Seat.\n\nOne in Oakville only.");
    host.picked = {.kind = Picked::kZone, .id = 2};   // the next one takes the text away
    view.ProcessViewCommand(kPick);
    CHECK(texts.empty() || texts.back().key != kPickText);
    // not in the god panels nor in My Sim's, not while a press has the mouse, and not in a city that has no mayor yet
    CHECK(host.pickAsks == asks + 3);
    for (const int other : {0, 2, 4}) {
        View3DWinTestAccess::CurrentPanel(view) = other;
        view.ProcessViewCommand(kPick);
    }
    View3DWinTestAccess::CurrentPanel(view) = 1;
    cIGZWin* const capture = std::exchange(mgr.capture, view.AsIGZWin());
    view.ProcessViewCommand(kPick);
    mgr.capture = capture;
    host.canZone = false;
    view.ProcessViewCommand(kPick);
    CHECK(host.pickAsks == asks + 3 && host.toolTypes.back() == 2);
    View3DWinTestAccess::CurrentPanel(view) = panel;
    host.canZone = zones;
    host.toolToCreate = made;
    host.placeLots = before.placeLots, host.lastPlaceLot = before.lastPlaceLot, host.zoningAsks = before.zoningAsks;
    host.buttonTools = before.buttonTools, host.toolTypes = before.toolTypes;
}

void TestToolsOnSimThread(cSC4View3DWin& view, FakeMgr& mgr, FakeHost& host, ControlLog& log) {
    const auto wait = [](auto&& until) {
        for (const double limit = platform::PerfNowMs() + 5000; !until(); std::this_thread::sleep_for(std::chrono::milliseconds(1)))   // asked once: a second wake has the city again
            if (platform::PerfNowMs() > limit) return false;
        return true;
    };
    const auto done = [&] {   // the last one is off the queue before it is handled: whoever handles it has the city until then
        if (!platform::ToolEventQueue().Empty()) return false;
        if (platform::OwnsCityLock()) return true;
        const std::unique_lock handled(platform::CityLockData().city, std::try_to_lock);
        return handled.owns_lock();
    };
    auto* const self = view.AsIGZWin();
    const bool routed = std::exchange(host.router.active, false);
    log.captures = true;
    platform::ToolEventQueue().Publish(view.ToolsNow());
    CHECK(platform::ToolEventQueue().State().captures);
    const std::vector<std::string> pans = Pans(host, nullptr);   // with the mod off
    ToolThread hooks;
    hooks.view = &view;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
    log.heard.clear();
    mgr.capture = nullptr;
    {
        const WithoutCity free;
        CHECK(view.GZOnMouseDownL(10, 10, 0x10) && mgr.capture == self);   // at once: the moves after it are the view's
        CHECK(view.GZOnMouseMove(900, 10, 0x10) && view.GZOnMouseUpL(900, 10, 0) && mgr.capture == nullptr);
        CHECK(wait(done));
        // nothing picked: the tool did not capture, so the main thread lets go
        CHECK(view.GZOnMouseDownL(310, 10, 0x10) && mgr.capture == self && wait(done));
    }
    CHECK(log.heard == "s:down s:move s:up s:down ");
    {   // the mouse leaves the view: the tools hear of it there too, after the move before it
        const auto takes = [&](std::uint32_t type, std::uint32_t flags) { return view.InputFree(cGZMessage{type, 20, 20, std::uint64_t{flags} << 16}); };
        moderncamera::SetOn(true);   // the tilt adds up in the view until a picture is kept
        CHECK(takes(kGZMsgMouseMove, 0x40));
        moderncamera::SetOn(false);
        CHECK(takes(kGZMsgMouseExit, 0) && takes(kGZMsgMouseMove, 0x10) && takes(kGZMsgMouseMove, 0x20) && takes(kGZMsgMouseWheel, 0) && takes(kGZMsgMouseDownR, 0));
        host.freeView = {2, 0};
        {   // so do the tilt and the wheel of the mod "moderncamera": they are asked for, and the city's camera is not touched
            CHECK(takes(kGZMsgMouseMove, 0x40));
            moderncamera::SetOn(true);
            CHECK(takes(kGZMsgMouseMove, 0x40) && takes(kGZMsgMouseMove, 0x20));
            const float pitch = moderncamera::g_state.pitch;
            {
                const WithoutCity free;
                CHECK(view.GZOnMouseMove(20, 20, 0x40) && view.GZOnMouseMove(20, 60, 0x40) && view.GZOnMouseWheel(20, 60, 0, 240));
            }
            const std::vector<moderncamera::Ask>& asks = host.freeCameras;
            CHECK(asks.size() == 2 && std::fabs(asks[0].tilt - 40.0f * moderncamera::kMouseRotationSensitivity) < 1e-6f && asks[1].notches == 2.0f);
            CHECK(host.freeView == (std::pair<int, int>{2, 0}) && moderncamera::g_state.pitch == pitch);
            // The keys go behind the wheel's notches, each as one ask: a level with its magnification, a step from the zoom there is then.
            const auto key = [&](std::uint32_t command, int level, int zoomBy, int turnBy) {
                const std::size_t before = asks.size();
                return !view.ProcessViewCommand(command) && asks.size() == before + 1 && asks.back().level == level && asks.back().zoomBy == zoomBy &&
                       asks.back().turnBy == turnBy && asks.back().notches == 0.0f && host.freeView == (std::pair<int, int>{2, 0});
            };
            CHECK(key(0x6a935cbf, 1, 0, 0) && key(0x6a935cb7, -1, 1, 0) && key(0x6a935cba, -1, -1, 0) && key(0x6a935cc9, -1, 0, 1) && key(0x6a935ccc, -1, 0, -1));
            {
                const WithoutCity free;
                CHECK(view.GZOnMouseWheel(20, 60, 0, 120) && view.GZOnMouseWheel(20, 60, 0, 120) && view.GZOnMouseWheel(20, 60, 0, -120));
            }
            CHECK(asks.size() == 10 && asks[7].notches == 1.0f && asks[8].notches == 1.0f && asks[9].notches == -1.0f);   // behind the last key, each turn of the wheel by itself
            const std::uint32_t switched = moderncamera::g_switched;
            moderncamera::SetOn(false);
            CHECK(moderncamera::g_switched == switched + 1);   // by which the renderer drops what was asked before
            host.freeCameras.clear();
            host.freeView = {2, 0};
        }
        host.freeView.reset();
        const WithoutCity free;
        log.heard.clear();
        CHECK(view.GZOnMouseMove(20, 20, 0x10) && view.GZOnMouseExit(nullptr) && wait(done));
    }
    CHECK(view.ToolsPointer().x == 33 && view.ToolsPointer().y == 44);   // where it left the view: a tool that asks then picks there
    CHECK(log.heard == "s:move s:exit ");
    {   // the toolbar's clicks: the speed and the pause go to the simulation thread, a zoom is asked for
        const auto hears = [&](std::uint64_t command, std::uint32_t button) { return view.HearsFree(cGZMessage{kGZMsgCommand, command, button, 0}); };
        CHECK(hears(gz::kBtnCmdActivated, 0x4a4fbb60) && hears(gz::kBtnCmdActivated, 0xc998bb81) && hears(gz::kBtnCmdHoverChanged, 0xa994824d));
        CHECK(hears(gz::kBtnCmdActivated, 0x4992046a));
        // the speed selector's arrows and the mission panel's less / more
        CHECK(hears(gz::kBtnCmdActivated, 0x0cbc4f11) && hears(gz::kBtnCmdActivated, 0x0cbc4f13));
        CHECK(hears(gz::kBtnCmdActivated, 0x4bb92c20) && hears(gz::kBtnCmdActivated, 0x4bb92c21));
        // the four panel toggles, which are at work in the change of their state (a button is free if all its commands are); the mayor's sub-panels,
        // the graphs' buttons, the mayor panel's close
        for (const std::uint32_t id : {0x2988bc85u, 0x4988bc6au, 0xc988bc79u, 0x8988bc94u}) CHECK(hears(gz::kBtnCmdOnChanged, id) && hears(gz::kBtnCmdActivated, id));
        for (const std::uint32_t id : {0x99887755u, 0xabc54125u, 0x49edf9b7u, 0x41u, 0x15200002u, 0x15200003u, 0x29d27ec0u, 0x49d27ed0u, 0x09d27eb0u, 0xaa9211b3u, 0xea6fa936u})
            CHECK(hears(gz::kBtnCmdActivated, id));
        // the My Sims panel's sims, pages, dialogs, tools and drive, which its own procedure judges
        for (const std::uint32_t id : {0x2bbaaa68u, 0x8a1f1dccu, 0xaa1f1e85u, 0x6a57da68u, 0xea57da69u, 0xca1f1e9bu, 0x2bbaaa79u, 0x4bbaaa50u, 0x8bbaaa80u, 0x6bbaaa5du}) CHECK(hears(gz::kBtnCmdActivated, id));
    }
    platform::ToolReplyQueue().Run();
    CHECK(mgr.capture == nullptr);
    // the answer to an earlier press does not end the capture of a later one
    log.heard.clear();
    hooks.stops = true;
    {
        const WithoutCity free;
        CHECK(view.GZOnMouseDownL(310, 10, 0x10) && view.GZOnMouseUpL(310, 10, 0) && view.GZOnMouseDownL(11, 10, 0x10));
        CHECK(log.heard.empty());
    }
    // a change of the tools: what waits is the old tool's
    ControlLog nextLog;
    auto* next = new TestControl(nextLog);
    next->AddRef();
    CHECK(view.SetCurrentViewInputControl(next, 0));
    CHECK(log.heard == "m:down m:up m:down " && nextLog.heard.empty() && done());
    CHECK(view.RemoveCurrentViewInputControl(false) && mgr.capture == nullptr);
    next->Release();
    hooks.stops = false;
    // the cost and the text at the pointer, from the simulation thread: nothing until the main thread's next frame
    host.funds = 100;
    host.projectResult = true;
    host.projectedPoint = {12.0f, 34.0f, 0.0f};
    std::atomic<bool> said{false};
    struct Says final : cSC4ViewInputControl {
        cSC4View3DWin& view;
        std::atomic<bool>& said;
        Says(cSC4View3DWin& v, std::atomic<bool>& s) : view(v), said(s) {}
        bool OnMouseMove(int, int, std::uint32_t) override {
            const cRZString text("12 buildings");
            view.SetCursorText(77, 0, nullptr, &text, 0);
            view.SetCostIndicator(400);
            view.SetCursorTextPosition3D({});
            said = true;
            return true;
        }
    };
    auto* says = new Says(view, said);
    says->AddRef();
    CHECK(view.SetCurrentViewInputControl(says, 0));
    {
        const WithoutCity free;
        CHECK(view.GZOnMouseMove(20, 20, 0) && wait([&] { return said.load(); }));
        CHECK(View3DWinTestAccess::CostState(view) == 0 && View3DWinTestAccess::CursorTextX(view) != 12);
        platform::ToolReplyQueue().Run();
        CHECK(View3DWinTestAccess::CursorTextX(view) == 12);
        CHECK(View3DWinTestAccess::CostState(view) == 1 && View3DWinTestAccess::CostColorState(view) == 1 && View3DWinTestAccess::CursorText(view).size() == 1);
    }
    host.projectResult = false;
    view.ClearCursorText(77);
    view.ClearCostIndicator(false);
    CHECK(view.RemoveCurrentViewInputControl(false));
    says->Release();
    // keys, without the city, in order with the mouse: the simulation thread has the tools hear them. What ends at a shortcut or the windows goes
    // on to the main thread, all behind it waiting.
    const auto key = [&](std::uint32_t code, bool down) {
        std::uint32_t record[5] = {0, 0, code, 0, 0};
        cGZMessage message;
        message.type = kMsgViewKey;
        message.param2 = down ? 5 : 6;
        message.param3 = reinterpret_cast<std::uint64_t>(record);
        return view.DoMessage(message);
    };
    platform::ToolEventQueue().Publish(view.ToolsNow());
    CHECK(!view.GetKeyAccelerator());
    log.heard.clear();
    log.keys.clear();
    log.characters = 0;
    host.acceleratorCommands = 0;
    view.SetKeyAccelerator(&host.accelerator);
    log.handleKeyDown = true;   // the tool takes what it is given
    {
        const WithoutCity free;
        CHECK(view.GZOnMouseMove(20, 20, 0) && key(0x09, true) && key(0x09, false) && key(0x10, true) && view.GZOnMouseMove(21, 20, 0) && wait(done));
        CHECK(!view.GZOnCharacter('a'));
    }
    CHECK(log.heard == "s:move s:key s:keyup s:key s:move " && log.keys == std::vector<std::uint32_t>({0x09, 0x09, 0x10}) && log.characters == 0);
    log.handleKeyDown = false;
    host.accelerator.found = true;
    {
        host.accelerator.only = 0x53;
        // a shortcut that only zooms is the simulation thread's where a step can make the view
        host.accelerator.command = 0x6a935cb7;
        host.freeView = {4, 0};
        {
            const WithoutCity free;
            CHECK(key(0x53, true) && wait(done));
        }
        CHECK(host.freeView == std::pair(5, 0));
        {   // so is the zoom that a tool sets there (a drive)
            const WithoutCity free;
            platform::CityCall([&] { view.SetZoom(1); }, true);
            CHECK(wait(done));
        }
        CHECK(host.freeView == std::pair(1, 0));   // read with the city: the queue is empty before its last call has run
        host.freeView.reset();
        host.accelerator.command = 0x4242;
        host.accelerator.only = 0;
    }
    host.accelerator.found = false;
    view.SetKeyAccelerator(nullptr);
    // a command that changes the tools, without the city: behind the mouse's events, and those behind it are the new tool's
    ControlLog zoneLog;
    host.toolToCreate = new TestControl(zoneLog);
    host.toolToCreate->AddRef();
    const bool zones = std::exchange(host.canZone, true);
    log.heard.clear();
    {
        const WithoutCity free;
        CHECK(view.GZOnMouseMove(20, 20, 0) && !view.ProcessViewCommand(0x6a935d0b, false) && view.GZOnMouseMove(21, 20, 0));
        CHECK(wait(done));
    }
    CHECK(log.heard == "s:move " && zoneLog.heard == "s:move " && zoneLog.inits == 1 && view.GetCurrentViewInputControl() == host.toolToCreate);
    mgr.cursors.lastLoaded = 0;
    {
        const WithoutCity free;
        CHECK(!view.ProcessViewCommand(0x6a935d0b, false) && view.GZOnMouseMove(22, 20, 0) && !view.ProcessViewCommand(0x6a935cf1, false) && wait(done));
    }
    CHECK(zoneLog.heard == "s:move s:move " && zoneLog.inits == 2 && zoneLog.shutdowns == 2 && !view.GetCurrentViewInputControl());
    CHECK(mgr.cursors.lastLoaded == 0);   // the cursors are the main thread's
    platform::ToolReplyQueue().Run();
    CHECK(mgr.cursors.lastLoaded == kView3DCursorId);
    // the bulldozer, the pipes, the subway, the query, a dispatch, a sign, a label, their bulldozer and a lot (at once where the mouse is), as
    // commands and as shortcut keys
    view.SetKeyAccelerator(&host.accelerator);
    host.accelerator.found = true;
    host.acceleratorCommands = 0;
    for (const std::uint32_t command : {0x6a935d36u, 0x6a935deeu, 0x6a935de3u, 0x6a935cf3u, 0x6a935d39u, 0x0b980581u, 0x0b980587u, 0xabcdee11u, 0x6a935dfdu})
        for (const bool shortcut : {false, true}) {
            const bool lot = command == 0x6a935dfdu;
            host.accelerator.command = command;
            zoneLog.heard.clear();
            zoneLog.lastX = zoneLog.inits = 0;
            platform::ToolEventQueue().Publish(view.ToolsNow());
            {
                const WithoutCity free;
                CHECK(view.GZOnMouseMove(50, 20, 0) && (shortcut ? key(0x42, true) : !view.ProcessViewCommand(command, false)) && wait(done));
            }
            CHECK(zoneLog.inits == 1 && zoneLog.lastX == (lot ? 33 : 0) && zoneLog.heard == (lot ? "s:move " : ""));
            {
                const WithoutCity free;
                CHECK(view.GZOnMouseMove(51, 20, 0) && !view.ProcessViewCommand(0x6a935cf1, false) && wait(done));
            }
            CHECK(zoneLog.lastX == 51 && !view.GetCurrentViewInputControl());
        }
    {   // ... and the lot that the shortcut itself names (Ctrl+M): the main thread sends it on, as a catalog's
        host.accelerator.command = 0xec3e82f8;
        host.lastPlaceLot = zoneLog.inits = 0;
        platform::ToolEventQueue().Publish(view.ToolsNow());
        {
            const WithoutCity free;
            CHECK(key(0x4d, true) && wait(done));
            platform::ToolReplyQueue().Run();
            CHECK(wait(done));
        }
        CHECK(host.lastPlaceLot == 7 && zoneLog.inits == 1);
        const WithoutCity free;
        CHECK(!view.ProcessViewCommand(0x6a935cf1, false) && wait(done) && !view.GetCurrentViewInputControl());
    }
    {   // ours, the "Pick" key (J): the main thread hears the shortcut and sends the look-up into the tools' line, where the city's owner makes it and the tool
        host.accelerator.command = kPick;
        const int panel = std::exchange(View3DWinTestAccess::CurrentPanel(view), 1);
        const auto press = [&](bool hold = false) {   // the key, and the main thread's part of it; hold: its step in the tools' line waits
            CHECK(key(0x4a, true) && wait(done));
            hooks.stops = hold;
            platform::ToolReplyQueue().Run();
        };
        host.picked = {.kind = Picked::kLot, .id = 0x8bd88057u, .facing = 3};
        const int asks = host.pickAsks;
        zoneLog.inits = 0;
        platform::ToolEventQueue().Publish(view.ToolsNow());
        host.cityPlace = platform::ToolEvent{.view = 7, .viewX = 100.0f, .viewY = 50.0f};
        {   // the place is the key's: the mouse has moved on before the main thread hears of it, and the city's view by 5 points before the step
            const WithoutCity free;
            host.cursorX = 61;
            CHECK(key(0x4a, true) && wait(done));
            host.cursorX = 70;
            host.cityPlace->viewX = 105.0f;
            platform::ToolReplyQueue().Run();
            CHECK(wait(done));
        }
        CHECK(host.pickAsks == asks + 1 && host.pickX == 56 && host.lastPlaceLot == 0x8bd88057u && host.lastFacing == 3);
        CHECK(zoneLog.inits == 1);
        {   // ... and on a view that the city has left (zoomed, turned) there is nothing to point at
            const WithoutCity free;
            host.cityPlace->view = 8;
            press();
            CHECK(wait(done));
        }
        CHECK(host.pickAsks == asks + 1);
        host.cityPlace.reset();
        host.cursorX = 33;
        CHECK(view.GetCurrentViewInputControl() == host.toolToCreate);
        // pulled down between the key and its turn: nothing is found, the "no" sound, and the tool in hand stays
        const std::size_t sounds = host.uiSounds.size();
        {
            const WithoutCity free;
            press(true);
            CHECK(!platform::ToolEventQueue().Empty());
        }
        host.picked = {};
        hooks.stops = false;
        {
            const WithoutCity free;
            CHECK(wait(done));
        }
        CHECK(host.pickAsks == asks + 2 && host.uiSounds.size() == sounds + 1 && zoneLog.inits == 1 && view.GetCurrentViewInputControl() == host.toolToCreate);
        // another tool taken behind the key, before its turn: both in the player's order, so the later one is in hand
        host.picked = {.kind = Picked::kNetwork, .id = 3};
        host.buttonTools.clear();
        {
            const WithoutCity free;
            press(true);
            CHECK(!view.ProcessViewCommand(0x6a935dc0, false));   // the road tool
        }
        hooks.stops = false;
        {
            const WithoutCity free;
            CHECK(wait(done));
        }
        CHECK(host.buttonTools == std::vector<int>({103, 100}));
        // a tool (or a text field) that takes the key keeps it: no shortcut is asked for
        zoneLog.handleKeyDown = true;
        {
            const WithoutCity free;
            press();
            CHECK(wait(done));
        }
        zoneLog.handleKeyDown = false;
        CHECK(host.pickAsks == asks + 3 && !zoneLog.keys.empty() && zoneLog.keys.back() == 0x4a);
        View3DWinTestAccess::CurrentPanel(view) = panel;
        const WithoutCity free;
        CHECK(!view.ProcessViewCommand(0x6a935cf1, false) && wait(done) && !view.GetCurrentViewInputControl());
    }
    CHECK(host.acceleratorCommands == 0);
    {   // Escape without a tool needs no turn either
        const WithoutCity free;
        CHECK(!view.ProcessViewCommand(0x6a935cf1, false) && wait(done));
    }
    CHECK(done() && !view.GetCurrentViewInputControl());
    host.accelerator.found = false;
    host.accelerator.command = 0x4242;
    view.SetKeyAccelerator(nullptr);
    host.toolToCreate->Release();
    host.toolToCreate = nullptr;
    // a catalog's click and a tool's button, without the city: the tool is made with the city, and a press behind the click is that tool's
    ControlLog lotLog;
    lotLog.captures = true;
    host.toolToCreate = new TestControl(lotLog);
    host.toolToCreate->AddRef();
    const auto button = [&](std::uint32_t id) { return view.HearsFree(cGZMessage{kGZMsgCommand, gz::kBtnCmdActivated, id, 0}); };
    CHECK(button(0xe999c820) && button(0x8b96b73e));   // the bulldozer, the routes' query
    cGZMessage lot{kMsgViewCommand, kCmdViewCatalogItem, 0x6a2b245f, 5};
    CHECK(view.InputFree(lot) && view.InputFree(cGZMessage{kMsgViewCommand, kCmdViewCatalogItem, 0x6a5ac478, 5}));   // a global terrain tool
    CHECK(view.InputFree(cGZMessage{kMsgViewCommand, kCmdViewCatalogItem, 0x6a5ac478, 7}));   // but level terrain, a terrain brush, a disaster
    CHECK(view.InputFree(cGZMessage{kMsgViewCommand, kCmdViewCatalogItem, 0x4a2b2462, 5}) && view.InputFree(cGZMessage{kMsgViewCommand, kCmdViewCatalogItem, 0x4a2b2464, 5}));
    platform::ToolEventQueue().Publish(view.ToolsNow());
    CHECK(!platform::ToolEventQueue().Unfinished());
    hooks.stops = true;
    mgr.capture = nullptr;
    {
        const WithoutCity free;
        CHECK(view.DoMessage(lot) && platform::ToolEventQueue().Unfinished());   // the next click waits: the tools that there are say nothing of a capture
    }
    CHECK(!view.GetCurrentViewInputControl() && lotLog.inits == 0);
    hooks.HandleToolEvents();
    CHECK(view.GetCurrentViewInputControl() == host.toolToCreate && host.lastPlaceLot == 5 && lotLog.heard == "m:move ");
    platform::ToolEventQueue().Publish(view.ToolsNow());
    CHECK(!platform::ToolEventQueue().Unfinished() && platform::ToolEventQueue().State().captures);
    hooks.stops = false;
    CHECK(view.RemoveCurrentViewInputControl(false));
    platform::ToolEventQueue().Publish(view.ToolsNow());
    lotLog.heard.clear();
    {   // ... and on the simulation thread
        const WithoutCity free;
        CHECK(view.DoMessage(lot) && view.GZOnMouseDownL(11, 10, 0x10) && wait(done));
    }
    CHECK(view.GetCurrentViewInputControl() == host.toolToCreate && lotLog.heard == "s:move s:down ");
    platform::ToolReplyQueue().Run();
    CHECK(view.RemoveCurrentViewInputControl(false));
    // a panel's own change of the tools goes the same way, and is counted as a choice once
    mgr.capture = nullptr;
    platform::ToolEventQueue().Publish(view.ToolsNow());
    lotLog.heard.clear();
    int made = 0;
    const auto make = [&made, &view, tool = host.toolToCreate] { ++made, view.SetCurrentViewInputControl(tool, 2); };
    const std::uint32_t choices = View3DWinTestAccess::ToolChoices(view);
    {
        const WithoutCity free;
        view.ChangeTools(make);
        CHECK(platform::ToolEventQueue().Unfinished() && View3DWinTestAccess::ToolChoices(view) == choices + 1);
        CHECK(view.GZOnMouseDownL(11, 10, 0x10) && wait(done));
    }
    CHECK(view.GetCurrentViewInputControl() == host.toolToCreate && lotLog.heard.ends_with("s:down ") && View3DWinTestAccess::ToolChoices(view) == choices + 1);
    platform::ToolReplyQueue().Run();
    CHECK(view.RemoveCurrentViewInputControl(false));
    view.ChangeTools(make);   // with the city: at once
    CHECK(made == 2 && view.GetCurrentViewInputControl() == host.toolToCreate && platform::ToolEventQueue().Empty());
    CHECK(view.RemoveCurrentViewInputControl(false));
    platform::ToolEventQueue().Publish(view.ToolsNow());
    mgr.capture = nullptr;
    host.toolToCreate->Release();
    host.toolToCreate = nullptr;
    host.canZone = zones;
    {   // a menu made of a script shows at once: the tool goes with the city, and a press behind the button is not that tool's
        ControlLog menuLog;
        auto* const tool = new TestControl(menuLog);
        tool->AddRef();
        view.SetCurrentViewInputControl(tool, 2);
        auto* const menu = new cGZWin(&mgr);
        menu->AddRef();
        menu->SetArea(0, 0, 10, 10);
        host.scriptWindows[0xc99237a0] = menu;
        platform::ToolEventQueue().Publish(view.ToolsNow());
        CHECK(button(0xa994824d) && button(0x8991ee08));   // a mayor menu, a landscape one
        CHECK(button(0x1) && button(0x09de87ae) && button(0xe9de87a7) && button(0xabb27b91));   // the emergency palette's menu; no work at all
        menuLog.heard.clear();
        {
            const WithoutCity free;
            cGZMessage click{kGZMsgCommand, gz::kBtnCmdActivated, 0xa994824d, 0};
            CHECK(view.DoMessage(self, click));
            CHECK(View3DWinTestAccess::SecondaryMenuState(view) == 0xc99237a0 && platform::ToolEventQueue().Unfinished());
            CHECK(view.GZOnMouseDownL(11, 10, 0x10) && wait(done));
        }
        CHECK(!view.GetCurrentViewInputControl() && menuLog.heard.empty());
        platform::ToolReplyQueue().Run();
        platform::ToolEventQueue().Publish(view.ToolsNow());
        {   // Escape closes it, the window on this thread
            const WithoutCity free;
            CHECK(!view.ProcessViewCommand(0x6a935cf1, false) && wait(done));
            CHECK(View3DWinTestAccess::SecondaryMenuState(view) == 0xc99237a0);
            platform::ToolReplyQueue().Run();
            CHECK(View3DWinTestAccess::SecondaryMenuState(view) == 0);
        }
        host.scriptWindows.erase(0xc99237a0);
        menu->Release();
        tool->Release();
        mgr.capture = nullptr;
    }
    {   // the landscape palette's brushes: the simulation thread looks the default one up, and makes the tool
        ControlLog brushLog;
        host.toolToCreate = new TestControl(brushLog);
        host.toolToCreate->AddRef();
        host.toolTypes.clear();
        host.terrain.brushCalls = 0;
        CHECK(button(0xea32ddbb) && button(0x899231e6));
        for (const std::uint32_t id : {0xea32ddbbu, 0x899231e6u}) {
            {
                const WithoutCity free;
                cGZMessage click{kGZMsgCommand, gz::kBtnCmdActivated, id, 0};
                CHECK(view.DoMessage(self, click) && wait(done));
            }
            CHECK(view.GetCurrentViewInputControl() == host.toolToCreate);
            platform::ToolReplyQueue().Run();
            CHECK(view.RemoveCurrentViewInputControl(false));
        }
        CHECK((host.toolTypes == std::vector<std::uint32_t>{0xea33e2fdu, 0x77u}) && host.terrain.brushCalls == 1 && host.terrain.brush == 6);
        // the de-zone button: its tool too is made there, and it is one more choice of the player's
        const std::uint32_t chosen = View3DWinTestAccess::ToolChoices(view);
        CHECK(button(0x30));
        {
            const WithoutCity free;
            cGZMessage click{kGZMsgCommand, gz::kBtnCmdActivated, 0x30, 0};
            CHECK(view.DoMessage(self, click));
            std::this_thread::sleep_for(std::chrono::milliseconds(50));   // by now it runs there, and nothing here has heard so
            View3DWinTestAccess::KeyboardScrollX(view) = 0;   // as at the view's focus: a held scroll key is this thread's (SAN=thread)
            CHECK(wait(done));
        }
        CHECK(view.GetCurrentViewInputControl() == host.toolToCreate && host.toolTypes.back() == 0 && View3DWinTestAccess::ToolChoices(view) == chosen + 1);
        platform::ToolReplyQueue().Run();
        CHECK(view.RemoveCurrentViewInputControl(false));
        host.toolToCreate->Release();
        host.toolToCreate = nullptr;
        mgr.capture = nullptr;
    }
    {   // the speed of a scroll goes by the zoom that is seen, while the city's camera is another thread's
        host.drawnZoom = view.CameraControl()->Zoom() + 1;
        View3DWinTestAccess::KeyboardScrollX(view) = 1;
        view.RecalcScrollVelocity();
        const float speed = View3DWinTestAccess::ScrollSpeed(view);
        {
            const WithoutCity free;
            view.RecalcScrollVelocity();
        }
        CHECK(speed > 0 && std::fabs(View3DWinTestAccess::ScrollSpeed(view) - speed * kScrollSpeedBase) < 1e-5f);
        View3DWinTestAccess::KeyboardScrollX(view) = 0;
        View3DWinTestAccess::Scrolling(view) = false;
    }
    {   // a scroll that begins and ends at the edge, and one of the keyboard that a tool's press ends: no turn, and what is of the window here
        const std::uint8_t edges = std::exchange(host.preferences[kPrefsEdgeScrollEnabled], std::uint8_t{1});
        ControlLog pressLog;
        pressLog.cursor = 77;
        pressLog.pressed = [&view] { view.KillKeyboardScrolling(); };   // as the zone, road and terrain tools
        auto* const tool = new TestControl(pressLog);
        tool->AddRef();
        view.SetCurrentViewInputControl(tool, 2);
        platform::ToolEventQueue().Publish(view.ToolsNow());
        const auto free = [&](std::uint32_t type, int x) { return view.InputFree(cGZMessage{type, std::uint64_t(x), 20, 0}); };
        {
            const WithoutCity city;
            CHECK(free(kGZMsgMouseMove, 0) && view.GZOnMouseMove(0, 20, 0) && View3DWinTestAccess::Scrolling(view));
            CHECK(free(kGZMsgMouseMove, 30) && free(kGZMsgMouseDownL, 0) && free(kGZMsgMouseExit, 0));
            CHECK(view.GZOnMouseMove(30, 20, 0) && View3DWinTestAccess::EdgeScrollX(view) == 0 && View3DWinTestAccess::Stopping(view) && wait(done));
            View3DWinTestAccess::Stopping(view) = false;
            View3DWinTestAccess::KeyboardScrollX(view) = 1;
            view.RecalcScrollVelocity();
            CHECK(View3DWinTestAccess::Scrolling(view) && free(kGZMsgMouseDownL, 30));
            CHECK(view.GZOnMouseDownL(30, 20, 0x10) && view.GZOnMouseMove(31, 20, 0x10));
            CHECK(wait(done) && View3DWinTestAccess::KeyboardScrollX(view) == 1);
            platform::ToolReplyQueue().Run();
            CHECK(View3DWinTestAccess::KeyboardScrollX(view) == 0 && View3DWinTestAccess::Stopping(view));
            View3DWinTestAccess::Scrolling(view) = View3DWinTestAccess::Stopping(view) = false;
            CHECK(view.GZOnMouseUpL(31, 20, 0) && wait(done));
        }
        CHECK(pressLog.heard == "s:move s:move s:down s:move s:up ");
        {   // a tool that comes on top in the middle of a pan stays there, and shows its cursor when the pan is over
            host.scrolls = true;
            ControlLog overLog;
            overLog.cursor = 78;
            const cRZAutoRefCount<cSC4ViewInputControl> over(new TestControl(overLog));
            {
                const WithoutCity city;
                CHECK(view.GZOnMouseDownR(30, 20, 0x20));
                platform::CityCall([&] { view.SetCurrentViewInputControl(over.get(), 0); });
                CHECK(wait(done));
                const int loads = mgr.cursors.loadCount;
                platform::ToolReplyQueue().Run();
                CHECK(mgr.cursors.loadCount == loads && view.GZOnMouseUpR(30, 20, 0) && wait(done));
                platform::ToolReplyQueue().Run();
                CHECK(mgr.cursors.lastLoaded == 78 && mgr.capture == nullptr);
                platform::CityCall([&] { CHECK(view.GetCurrentViewInputControl() == over.get() && view.RemoveCurrentViewInputControl(false)); });
                CHECK(wait(done));
                platform::ToolReplyQueue().Run();
                CHECK(mgr.cursors.lastLoaded == 77);
            }
            CHECK(View3DWinTestAccess::Tools(view).back() == tool);
            host.scrolls = false;
        }
        CHECK(view.RemoveCurrentViewInputControl(false));
        tool->Release();
        host.preferences[kPrefsEdgeScrollEnabled] = edges;
        platform::ToolEventQueue().Publish(view.ToolsNow());
        mgr.capture = nullptr;
    }
    {   // a tool's data view switches the filter on the simulation thread: that draws all of the view anew itself, and this window, which
        // hears of it only with the city, asks for no city
        cRZMessage2Standard changed;
        changed.SetType(kMsgViewFilterInfoDone);
        CHECK(view.Needs(&changed) == platform::ListenerNeeds::Need::No);
        auto* renderer = static_cast<FakeRenderer*>(view.GetRenderer());
        static FakeOccupant counted;   // any counted object; the view holds it to its own end
        auto* filter = &counted;
        filter->AddRef();
        const int redraws = renderer->redraws;
        {
            const WithoutCity free;
            platform::ToolEvent call{platform::ToolEventKind::Call};
            call.call = [&] {
                cSC4ViewFilterInformation info;
                info.filter = filter;
                CHECK(view.SetCurrentViewFilterInfo(info));
            };
            platform::ToolEventQueue().Push(std::move(call));
            CHECK(wait(done));
        }
        CHECK(renderer->redraws == redraws + 1);
    }
    {   // the city has a zoomed or turned view and the picture not yet: what the mouse points at is elsewhere, no tool hears it. The release of a
        // press from before still does, and the view's own move after the change
        ControlLog zoomLog;
        zoomLog.captures = true;
        zoomLog.pick = [&view] { float at[3]; return view.PickTerrain(12, 10, at, false); };
        auto* const tool = new TestControl(zoomLog);
        tool->AddRef();
        view.SetCurrentViewInputControl(tool, 2);
        platform::ToolEventQueue().Publish(view.ToolsNow());
        mgr.capture = nullptr;
        // there is ground under every point: a miss is of the earlier view's picture alone, queued or with the city
        auto* const renderer = static_cast<FakeRenderer*>(view.GetRenderer());
        const bool ground = std::exchange(renderer->pickTerrainResult, true);
        {
            const WithoutCity free;
            host.showsCityView = false;
            CHECK(view.GZOnMouseDownL(10, 10, 0x10) && mgr.capture == nullptr);
            CHECK(view.GZOnMouseMove(20, 10, 0x10) && view.GZOnMouseMove(21, 10, 0) && platform::ToolEventQueue().Empty());
            host.showsCityView = true;
            CHECK(view.GZOnMouseMove(22, 10, 0x10) && view.GZOnMouseUpL(22, 10, 0) && platform::ToolEventQueue().Empty());   // the lost press's drag
            CHECK(view.GZOnMouseDownL(11, 10, 0x10) && mgr.capture == self);
            host.showsCityView = false;
            CHECK(view.GZOnMouseMove(12, 10, 0x10) && view.GZOnMouseUpL(12, 10, 0) && mgr.capture == nullptr && wait(done));
        }
        CHECK(zoomLog.heard == "s:down s:up s:miss ");   // let go on the picture of the earlier view: nothing is there, the tool takes what it showed last
        zoomLog.heard.clear();
        {
            const WithoutCity free;
            host.showsCityView = true;
            CHECK(view.GZOnMouseDownL(11, 10, 0x10) && view.GZOnMouseUpL(12, 10, 0) && wait(done));
            host.showsCityView = false;
        }
        CHECK(zoomLog.heard == "s:down s:up s:hit ");
        zoomLog.heard.clear();
        CHECK(view.GZOnMouseDownL(10, 10, 0x10) && view.GZOnMouseMove(20, 10, 0x10) && view.GZOnMouseUpL(20, 10, 0) && zoomLog.heard.empty());   // in a turn
        const std::uint8_t focus = std::exchange(View3DWinTestAccess::FocusState(view), 1);
        cRZMessage2Standard moved;
        moved.SetType(0xa6b79612);
        CHECK(view.DoMessage(&moved) && zoomLog.heard == "m:move ");
        // ... but not in a drag, let go with the city too
        zoomLog.heard.clear();
        host.showsCityView = true;
        CHECK(view.GZOnMouseDownL(11, 10, 0x10));
        host.showsCityView = false;
        CHECK(view.DoMessage(&moved) && view.GZOnMouseUpL(12, 10, 0) && zoomLog.heard == "m:down m:up m:miss ");
        View3DWinTestAccess::FocusState(view) = focus;
        {   // The city moves its camera itself between a click and the tools: they get the point that has the same ground now.
            host.showsCityView = true;
            const auto drag = [&](std::int64_t cityView) {
                host.cityPlace = platform::ToolEvent{.view = cityView, .viewX = 110.4f, .viewY = 46.0f};
                zoomLog.heard.clear();
                zoomLog.points.clear();
                zoomLog.drawn.clear();
                mgr.capture = nullptr;
                const WithoutCity free;
                CHECK(view.GZOnMouseDownL(52, 60, 0x10) && view.GZOnMouseMove(62, 60, 0x10) && view.GZOnMouseUpL(72, 60, 0) && wait(done));
                CHECK(view.GZOnMouseMove(80, 60, 0) && wait(done));
            };
            using Points = std::vector<std::pair<int, int>>;
            drag(7);
            CHECK(zoomLog.heard == "s:down s:move s:up s:hit s:move " && (zoomLog.points == Points{{42, 56}, {52, 56}, {62, 56}, {70, 56}}));
            CHECK((zoomLog.drawn == std::vector<std::uint32_t>{53, 63, 73, 73, 81}));   // each with what was drawn where the player clicked
            CHECK(view.ToolsPointer().x == 80 && view.ToolsPointer().y == 60);   // the pointer is where it is
            drag(8);   // it has zoomed itself: the click was on a view that is no more
            CHECK(zoomLog.heard.empty());
            drag(7);
            CHECK(zoomLog.heard == "s:down s:move s:up s:hit s:move ");
            {   // ... and so has it in the middle of a drag: the release alone, on nothing
                const auto part = [&](std::int64_t cityView, auto&& event) {
                    host.cityPlace->view = cityView;
                    const WithoutCity free;
                    CHECK(event() && wait(done));
                };
                zoomLog.heard.clear();
                part(7, [&] { return view.GZOnMouseDownL(52, 60, 0x10); });
                part(8, [&] { return view.GZOnMouseMove(62, 60, 0x10) && view.GZOnMouseUpL(72, 60, 0); });
                CHECK(zoomLog.heard == "s:down s:up s:miss ");
                // A zoom is shown ahead of its step (cSC43DRender::ShowAskedZoom), and the city has the old view still: no move reaches a tool, a press
                // waits, a release is late, and what a key notes there is nowhere.
                zoomLog.heard.clear();
                part(7, [&] { return view.GZOnMouseDownL(52, 60, 0x10); });
                host.showsCityView = false, host.viewWaits = true;
                const std::int64_t before = std::exchange(host.shownView, std::int64_t{~0u});
                cGZMessage press{kGZMsgMouseDownL, 52, 60, 0};
                mgr.capture = self;
                CHECK(view.PressWaits(press, 5000.0));
                view.CameraControl()->SetViewTargetPosition({});
                part(7, [&] { return view.GZOnMouseMove(62, 60, 0x10) && view.GZOnMouseUpL(72, 60, 0) && key(0x42, true); });
                CHECK(zoomLog.heard == "s:down s:up s:miss s:key " && view.CameraControl()->ViewTarget().x == 0.0f);
                host.shownView = before, host.showsCityView = true;
                // Only asked for, and it does not come: after five seconds the press is given up. No tool hears it, the next one is heard again.
                zoomLog.heard.clear();
                mgr.capture = self;
                CHECK(view.PressWaits(press, 5000.0) && !view.PressWaits(press, 5001.0));
                mgr.capture = nullptr;
                const auto pressed = [&] { return view.GZOnMouseDownL(52, 60, 0x10) && view.GZOnMouseUpL(52, 60, 0); };
                part(7, pressed);
                CHECK(zoomLog.heard.empty());
                host.viewWaits = false;
                part(7, pressed);
                CHECK(zoomLog.heard == "s:down s:up s:hit ");
            }
            // The right click right after a scroll: the city's owner centres on what is under the shown point. Not on another view, nor by a drag.
            // So does its key (to: 0), on what is under the pointer.
            const auto centred = [&](std::int64_t cityView, int to) {
                host.cityPlace->view = cityView;
                view.CameraControl()->SetViewTargetPosition({});
                renderer->terrainPicks = 0;
                {
                    const WithoutCity free;
                    CHECK(to ? view.GZOnMouseDownR(52, 60, 0x20) && view.GZOnMouseMove(to, 60, 0x20) && view.GZOnMouseUpR(to, 60, 0) : key(0x42, true));
                    CHECK(wait(done));
                }
                CHECK(mgr.capture == nullptr);
                return view.CameraControl()->ViewTarget().x == 1.5f && renderer->terrainPicks == 1 && renderer->pickedOnSim;
            };
            CHECK(centred(7, 52) && renderer->lastPickX == 42 && renderer->lastPickY == 56);
            CHECK(!centred(8, 52) && !centred(7, 70) && renderer->terrainPicks == 0);
            {   // A tool that takes the right button (the driving tool) hears it by the queue, with the moves between, and no pan begins.
                const int downs = zoomLog.downR, ups = zoomLog.upR, exits = zoomLog.mouseExits;
                host.scrolls = zoomLog.takesRight = zoomLog.handleDownR = true;
                platform::ToolEventQueue().Publish(view.ToolsNow());
                zoomLog.heard.clear();
                {
                    const WithoutCity free;
                    CHECK(view.GZOnMouseDownR(52, 60, 0x20) && view.GZOnMouseMove(70, 60, 0x20) && view.GZOnMouseUpR(70, 60, 0) && wait(done));
                }
                CHECK(zoomLog.downR == downs + 1 && zoomLog.upR == ups + 1 && zoomLog.heard == "s:move " && zoomLog.mouseExits == exits && mgr.capture == nullptr);
                host.scrolls = zoomLog.takesRight = zoomLog.handleDownR = false;
                platform::ToolEventQueue().Publish(view.ToolsNow());
            }
            {   // A save makes the city's calls that wait. A click, and the pan and the right click behind it, stay as they came: none overtakes another.
                host.scrolls = hooks.stops = true;
                bool called = false;
                {
                    const WithoutCity free;
                    CHECK(view.GZOnMouseDownL(52, 60, 0x10) && view.GZOnMouseUpL(52, 60, 0));
                    CHECK(view.GZOnMouseDownR(52, 60, 0x20) && view.GZOnMouseUpR(52, 60, 0));
                    platform::CityCall([&] { called = true; });
                }
                zoomLog.heard.clear();
                const int exits = zoomLog.mouseExits, picks = renderer->terrainPicks;
                platform::FinishCityCalls();
                CHECK(called && zoomLog.heard.empty() && zoomLog.mouseExits == exits && renderer->terrainPicks == picks && view.GetCurrentViewInputControl() == tool);
                zoomLog.pressed = [&] { CHECK(zoomLog.mouseExits == exits); };
                hooks.HandleToolEvents();
                platform::ToolReplyQueue().Run();
                zoomLog.pressed = nullptr;
                CHECK(done() && zoomLog.heard == "m:down m:up m:hit " && zoomLog.mouseExits > exits && view.GetCurrentViewInputControl() == tool);
                CHECK(mgr.capture == nullptr);   // the main thread made and ended the pan's mark after the button was up
                CHECK(renderer->terrainPicks == picks + 2 && renderer->lastPickX == 52);   // the release's own, and the right click's
                platform::ToolEventQueue().Publish(view.ToolsNow());
                host.scrolls = hooks.stops = false;
            }
            host.accelerator.found = true;
            host.accelerator.command = 0x6a935ce5;
            view.SetKeyAccelerator(&host.accelerator);
            platform::ToolEventQueue().Publish(view.ToolsNow());
            CHECK(centred(7, 0) && renderer->lastPickX == 23 && renderer->lastPickY == 40 && !centred(8, 0) && renderer->terrainPicks == 0);
            view.SetKeyAccelerator(nullptr);
            host.accelerator.found = false;
            host.accelerator.command = 0x4242;
            host.cityPlace.reset();
        }
        renderer->pickTerrainResult = ground;
        host.showsCityView = true;
        CHECK(view.RemoveCurrentViewInputControl(false));
        tool->Release();
        platform::ToolReplyQueue().Run();
        platform::ToolEventQueue().Publish(view.ToolsNow());
        mgr.capture = nullptr;
    }
    {   // the catalogs made of resources alone, and a tertiary menu: they show at once, the tool goes with the city, a tutorial hears with the city
        for (const std::uint32_t id : {0x29920899u, 0xa998af42u, 0xc998af00u, 0xc99231dau, 0x152231f3u, 0x6a3d638cu, 0x29923215u, 0x4a22ea06u, 0x69b9324au})
            CHECK(button(id));
        auto* const sender = new cGZWin(&mgr);
        sender->AddRef();
        ControlLog menuLog;
        auto* const tool = new TestControl(menuLog);
        tool->AddRef();
        auto* const signs = new cGZWin(&mgr);
        signs->AddRef();
        host.scriptWindows[0xab954023] = signs;
        CatalogUiHost ui(&mgr);
        nSC4UI::INSC4UIHost* const before = nSC4UI::Host();
        nSC4UI::SetHost(&ui);
        FrameImageHost images;
        ISLBufferHost* const imagesBefore = SLBufferHost();
        SetSLBufferHost(&images);
        hooks.stops = true;   // the simulation thread takes nothing
        const struct { std::uint32_t id; bool tutorial; } menus[] = {{0xa998af42, true}, {0x69b9324a, true}, {0xab9537b7, false}};
        for (const auto& menu : menus) {   // a zone's catalog, the disasters' (the other slot), a tertiary menu made of a script
            auto* const child = new cGZWin(&mgr);
            child->SetID(menu.id);
            child->SetArea(0, 0, 10, 10);
            sender->ChildAdd(child);
            const auto click = [&] {
                cGZMessage message{kGZMsgCommand, gz::kBtnCmdActivated, menu.id, 0};
                view.DoMessage(sender, message);
            };
            CHECK(view.SetCurrentViewInputControl(tool, 2));
            const int shutdowns = menuLog.shutdowns, tutorials = host.tutorialCatalogs;
            const auto open = [&] { return View3DWinTestAccess::SecondaryMenuState(view) + view.TertiaryMenuState(); };
            {
                const WithoutCity free;
                click();
                CHECK(open() != 0 && menuLog.shutdowns == shutdowns && view.GetCurrentViewInputControl() == tool);
                CHECK(platform::ToolEventQueue().Unfinished() && host.tutorialCatalogs == tutorials);
            }
            hooks.HandleToolEvents();
            CHECK(menuLog.shutdowns == shutdowns + 1 && !view.GetCurrentViewInputControl());
            platform::ToolEventQueue().Publish(view.ToolsNow());
            view.CloseTertiaryMenu();
            view.CloseSecondaryMenu();
            click();   // with a turn
            CHECK(open() != 0 && host.tutorialCatalogs == tutorials + (menu.tutorial ? 1 : 0) && platform::ToolEventQueue().Empty());
            view.CloseTertiaryMenu();
            view.CloseSecondaryMenu();
        }
        hooks.stops = false;
        nSC4UI::SetHost(before);
        SetSLBufferHost(imagesBefore);
        host.scriptWindows.erase(0xab954023);
        signs->Release();
        tool->Release();
        sender->Release();
    }
    {   // the palettes of buildings: the city's owner lists them (CityCall), the palette opens with the answer
        static native::DllMods mods;
        mods.submenus = true;
        native::g_dllModsHook = [] { return static_cast<const native::DllMods*>(&mods); };
        CHECK(button(0x37) && button(0x9a6c1201));   // with the submenus too, and theirs
        native::g_dllModsHook = nullptr;
        CatalogUiHost ui(&mgr);
        nSC4UI::INSC4UIHost* const before = nSC4UI::Host();
        nSC4UI::SetHost(&ui);
        FrameImageHost images;
        ISLBufferHost* const imagesBefore = SLBufferHost();
        SetSLBufferHost(&images);
        ControlLog toolLog;
        host.toolToCreate = new TestControl(toolLog);
        host.toolToCreate->AddRef();
        auto* const sender = new cGZWin(&mgr);
        sender->AddRef();
        for (const std::uint32_t id : {0x35u, 0x37u, 0xebfac717u}) {   // power plants, parks, the earned cars
            auto* const child = new cGZWin(&mgr);
            child->SetID(id);
            child->SetArea(0, 0, 10, 10);
            sender->ChildAdd(child);
        }
        host.rows = {{.order = 20, .id = 5, .name = "a", .description = {}, .enabled = true}, {.order = 10, .id = 6, .name = "b", .description = {}}};
        host.ordinance = true;
        const auto click = [&](cSC4View3DWin& on, std::uint32_t id) {
            cGZMessage message{kGZMsgCommand, gz::kBtnCmdActivated, id, 0};
            on.DoMessage(sender, message);
        };
        const auto shown = [&] {   // the palette's two items: each one's place, and whether it can be chosen
            std::vector<std::pair<int, bool>> items;
            void* found = nullptr;
            if (view.TertiaryMenu() && view.TertiaryMenu()->GetChildAs(0x8a2cad8bu, kGZIID_cISC4WinCatalogView, &found) && found) {
                auto* catalog = static_cast<cSC4WinCatalogView*>(static_cast<cISC4WinCatalogView*>(found));
                for (const std::uint32_t id : {5u, 6u}) {
                    catalog->SetSelectedItemByID(id);
                    cISC4CatalogItem* item = catalog->GetItemByID(static_cast<int>(id));
                    items.emplace_back(catalog->SelectedIndex(), item && item->GetEnabled());
                }
                catalog->SetSelectedItemByID(0);
                catalog->Release();
            }
            return items;
        };
        const std::uint32_t parks = std::exchange(View3DWinTestAccess::CatalogSelected(view, 3), 0);
        const std::uint32_t power = std::exchange(View3DWinTestAccess::CatalogSelected(view, 10), 0);
        // Until the palette has opened, answered without the city. (An event leaves its queue before it is made: an empty queue says nothing.)
        const auto answered = [&](cSC4View3DWin& on) { return wait([&] { platform::ToolReplyQueue().Run(); return on.TertiaryMenu() != nullptr; }); };
        click(view, 0x35);   // with the city: at once
        const auto atOnce = shown();
        CHECK((atOnce == std::vector<std::pair<int, bool>>{{1, true}, {0, false}}) && !host.rowsOnSim && host.rowsExclude.count(0x6a650ffeu));
        view.CloseTertiaryMenu();
        {   // without: the same list in the same order, read by the city's owner, the ordinance too
            const WithoutCity free;
            host.rowsExclude.clear();
            click(view, 0x35);
            CHECK(view.TertiaryMenuState() == 0x35u && !view.TertiaryMenu() && answered(view));
            CHECK(shown() == atOnce && host.rowsOnSim && host.ordinanceOnSim && host.rowsExclude.count(0x6a650ffeu));
        }
        view.CloseTertiaryMenu();
        {   // the look "Modern": the list lies on the shelf and the row of groups on it, from the click on, not only when the list has come
            namespace lowbar = native::lowbar;
            const cRZRect before = view.GetArea();
            view.SetArea(0, 0, 1280, 720);
            const lowbar::Shelf shelf = lowbar::ShelfFor(1280, 720);
            auto* const row = new cGZWin(&mgr);
            row->AddRef();
            row->SetArea(0, 0, 366, 53);
            auto* const mark = new cGZWin(&mgr);
            auto* const group = new cGZWin(&mgr);
            mark->SetID(lowbar::kMark), group->SetID(0x37), group->SetArea(8, 8, 55, 45);
            row->ChildAdd(mark), row->ChildAdd(group);
            host.scriptWindows[0x699306ed] = row;
            const auto same = [](const cRZRect& a, const cRZRect& b) { return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom; };
            const auto pick = [&] { cGZMessage message{kGZMsgCommand, gz::kBtnCmdActivated, 0x37, 0}; view.DoMessage(row, message); };
            click(view, 0x0991ee39);
            const cRZRect asAlways = row->GetArea();
            pick();   // the other looks: beside the button, and the row does not move
            CHECK(view.TertiaryMenu() && same(row->GetArea(), asAlways));
            const cRZRect beside = view.TertiaryMenu() ? view.TertiaryMenu()->GetArea() : cRZRect{};
            CHECK(beside.right - beside.left == 0x50 + 0x35 - 4);
            view.CloseSecondaryMenu();
            gz::g_lowBar = gz::g_lowBarShown = lowbar::kHeight;
            click(view, 0x0991ee39);
            CHECK(row->GetL() == shelf.left && row->GetB() == shelf.bottom && !mark->IsVisible());
            {
                const WithoutCity free;
                pick();
                CHECK(!view.TertiaryMenu() && row->GetB() == shelf.top && mark->IsVisible() && same(mark->GetArea(), {5, 5, 58, 48}));
                CHECK(answered(view));
            }
            CHECK(row->GetB() == shelf.top && view.TertiaryMenu() && same(view.TertiaryMenu()->GetArea(), {shelf.left, shelf.top, shelf.right, shelf.bottom}));
            CHECK(shown() == atOnce);
            pick();   // the same button again
            CHECK(!view.TertiaryMenu() && row->GetB() == shelf.bottom && !mark->IsVisible());
            mark->SetID(0);   // a pack's own menu has no mark: its list stays beside its button
            pick();
            CHECK(view.TertiaryMenu() && view.TertiaryMenu()->GetW() == beside.right - beside.left && row->GetB() == shelf.bottom);
            view.CloseSecondaryMenu();
            gz::g_lowBar = gz::g_lowBarShown = 0;
            host.scriptWindows.erase(0x699306ed);
            row->Release();
            view.SetArea(before);
        }
        hooks.stops = true;   // called off before the answer, by the same button
        {
            const WithoutCity free;
            click(view, 0x37);
            click(view, 0x37);
        }
        CHECK(view.TertiaryMenuState() == 0);
        hooks.HandleToolEvents();
        hooks.stops = false;
        CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0);
        View3DWinTestAccess::CatalogSelected(view, 3) = 5;
        const auto levelBefore = std::exchange(View3DWinTestAccess::ViewLevel(view), 1);   // a lot's tool belongs to the surface view
        const auto closed = [&] {
            view.CloseTertiaryMenu();
            view.RemoveAllViewInputControls(false);
            platform::ToolEventQueue().Publish(view.ToolsNow());
        };
        view.SetKeyAccelerator(&host.accelerator);
        host.accelerator.found = true;
        for (const std::uint32_t meanwhile : {0u, 1u, 0x0b980581u, 0x6a935cd8u}) {   // the remembered item's tool comes back late, but not over a choice
            View3DWinTestAccess::CatalogSelected(view, 3) = 5;
            const int made = host.placeLots;                                     // made meanwhile (the sign tool's key); a scroll's key and the wheel (1) are none
            {
                const WithoutCity free;
                click(view, 0x37);
                host.accelerator.command = meanwhile;
                std::uint32_t record[5] = {0, 0, 0x42, 0, 0};
                cGZMessage key{kMsgViewKey, 0, 5, reinterpret_cast<std::uint64_t>(record)};
                if (meanwhile == 1) CHECK(platform::ToolEventQueue().Unfinished() && view.GZOnMouseWheel(5, 5, 0, 120));
                else if (meanwhile) view.DoMessage(key);
                CHECK(answered(view));
            }
            hooks.HandleToolEvents();   // what still waits, with the city
            CHECK(host.placeLots == made + (meanwhile == 0x0b980581u ? 0 : 1));
            const auto* const list = static_cast<cSC4WinCatalogView*>(view.TertiaryMenu()->GetChildWindowFromID(0x8a2cad8bu));
            CHECK((list->SelectedIndex() >= 0) == (meanwhile != 0x0b980581u));   // and is marked only then
            closed();
        }
        host.accelerator.found = false;
        host.accelerator.command = 0x4242;
        view.SetKeyAccelerator(nullptr);
        {   // over a tool of the main thread's the palette's own clean-up waits for a turn, and is no choice either
            ControlLog other;
            auto* const query = new TestControl(other);
            query->AddRef();
            CHECK(view.SetCurrentViewInputControl(query, 2));
            query->Release();
            platform::ToolEventQueue().Publish(view.ToolsNow());
            const int made = host.placeLots;
            { const WithoutCity free; click(view, 0x37); }
            CHECK(!view.TertiaryMenu());
            hooks.HandleToolEvents();
            CHECK(view.TertiaryMenu() && other.shutdowns != 0 && host.placeLots == made + 1);
            closed();
        }
        for (const bool listed : {false, true}) {   // a save makes neither the list nor its answer; both come after it, in their place
            const int made = host.placeLots, asks = host.rowAsks;
            hooks.stops = !listed;
            {
                const WithoutCity free;
                click(view, 0x37);
                CHECK(listed ? wait(done) : !done());
            }
            platform::FinishCityCalls();
            CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0x37u && host.placeLots == made && host.rowAsks == asks + listed);
            hooks.HandleToolEvents();
            CHECK(view.TertiaryMenu() && host.placeLots == made + 1 && host.rowAsks == asks + 1);
            hooks.stops = false;
            closed();
        }
        {   // the city is left with the answer on its way: no palette, no tool
            const int made = host.placeLots;
            {
                const WithoutCity free;
                click(view, 0x37);
                CHECK(wait(done));
            }
            CHECK(view.TertiaryMenuState() == 0x37u);
            cRZMessage2Standard shutdown;
            shutdown.SetType(0x26d31ec2);
            const auto kept = std::exchange(View3DWinTestAccess::Persistent(view), {});   // the test's, for later
            CHECK(view.DoMessage(&shutdown));
            View3DWinTestAccess::Persistent(view) = kept;
            platform::ToolReplyQueue().Run();
            CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0 && host.placeLots == made);
        }
        View3DWinTestAccess::ViewLevel(view) = levelBefore;
        {   // a submenu's item, which a palette may remember, asks the city nothing
            const int asks = host.zoningAsks;
            const WithoutCity free;
            cGZMessage chosen{kMsgViewCommand, kCmdViewCatalogItem, submenus::kSubmenuItemType, 1};
            view.DoMessage(chosen);
            CHECK(host.zoningAsks == asks);
        }
        {   // a view that is shut down shows nothing of an answer on its way
            auto* const other = new cSC4View3DWin(&mgr);
            other->AddRef();
            View3DWinTestAccess::Coverage(*other) = &host.coverage;
            CHECK(other->Init());
            {
                const WithoutCity free;
                click(*other, 0x37);
                CHECK(wait(done));
            }
            CHECK(other->Shutdown());
            platform::ToolReplyQueue().Run();
            CHECK(!other->TertiaryMenu());
            other->Release();
        }
        {   // the earned vehicles are listed the same way, and a click on one is the city's work, whose answer closes the menu if it says so
            const std::uint32_t cars = 0xebfac717u + 0x6bb2e4bcu;
            cGZMessage car{kMsgViewCommand, kCmdViewCatalogItem, 0x0bb2e43e, 5};
            CHECK(button(0xebfac717) && button(0xebfac719) && view.InputFree(car));
            host.vehicles = host.rows;
            click(view, 0xebfac717);
            CHECK(shown() == atOnce && !host.rowsOnSim);
            host.focusFound = true;
            view.DoMessage(car);
            CHECK(!view.TertiaryMenu() && host.focused == std::vector<std::uint32_t>{5} && !host.focusOnSim);
            const auto open = [&](std::uint32_t id) {
                const WithoutCity free;
                click(view, id);
                CHECK(answered(view));
            };
            const auto choose = [&](int clicks) {   // with the answer on its way
                host.focused.clear();
                const WithoutCity free;
                while (clicks--) view.DoMessage(car);
                CHECK(wait(done));
            };
            open(0xebfac717);
            CHECK(shown() == atOnce && host.rowsOnSim && view.TertiaryMenuState() == cars);
            host.focusFound = false;   // the vehicle is gone; and a double click asks once
            choose(2);
            CHECK(host.focused.size() == 1 && host.focusOnSim);
            platform::ToolReplyQueue().Run();
            CHECK(view.TertiaryMenuState() == cars);
            host.focusFound = true;
            choose(1);
            CHECK(host.focused.size() == 1 && view.TertiaryMenuState() == cars);
            platform::ToolReplyQueue().Run();
            CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0);
            open(0xebfac717);
            choose(1);
            view.CloseTertiaryMenu();   // another menu meanwhile: the answer is not its
            open(0x35);
            platform::ToolReplyQueue().Run();
            CHECK(host.focused.size() == 1 && view.TertiaryMenuState() == 0x35u);
            view.CloseTertiaryMenu();
            open(0xebfac717);
            choose(1);
            CHECK(host.focused.size() == 1);   // the closed one's click holds nothing back
            platform::ToolReplyQueue().Run();
            host.vehicles.reset();   // a city without the vehicles' manager
            click(view, 0xebfac717);
            CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0);
            {
                const WithoutCity free;
                click(view, 0xebfac717);
                CHECK(wait(done));
            }
            platform::ToolReplyQueue().Run();
            CHECK(!view.TertiaryMenu() && view.TertiaryMenuState() == 0);
        }
        View3DWinTestAccess::CatalogSelected(view, 3) = parks;
        View3DWinTestAccess::CatalogSelected(view, 10) = power;
        nSC4UI::SetHost(before);
        SetSLBufferHost(imagesBefore);
        sender->Release();
        host.toolToCreate->Release();
        host.toolToCreate = nullptr;
    }
    {   // the menus whose buttons show published values, the close button, and the dispatch and power-line buttons, which make their tools with
        // the city, also where it allows none
        CHECK(button(0xabb27a7a) && button(0xab9537b7) && button(0x2992f72c) && button(0x33));
        ControlLog toolLog;
        host.toolToCreate = new TestControl(toolLog);
        host.toolToCreate->AddRef();
        const bool allowed = std::exchange(host.canZone, false);
        const int asks = host.zoningAsks;
        host.buttonTools.clear();
        auto* const sender = new cGZWin(&mgr);
        sender->AddRef();
        for (const std::uint32_t id : {0x32u, 0x33u, 0x69a30679u, 0x4bfc8c2fu, 0x6bfc8c55u}) {
            hooks.stops = true;
            {
                const WithoutCity free;
                cGZMessage click{kGZMsgCommand, gz::kBtnCmdActivated, id, 0};
                view.DoMessage(sender, click);
                CHECK(!view.GetCurrentViewInputControl() && platform::ToolEventQueue().Unfinished());
            }
            hooks.stops = false;
            hooks.HandleToolEvents();
            CHECK(view.GetCurrentViewInputControl() == host.toolToCreate);
            platform::ToolEventQueue().Publish(view.ToolsNow());
            CHECK(view.RemoveCurrentViewInputControl(false));
        }
        CHECK((host.buttonTools == std::vector<int>{105, 0, 1, 6, 5}) && host.zoningAsks == asks);
        {   // fast clicks while the city takes none of them: the signs palette, its toggle, its close button, a dispatch button
            auto* const signs = new cGZWin(&mgr);
            signs->AddRef();
            host.scriptWindows[0xab954023] = signs;
            const auto click = [&](std::uint32_t id) {
                cGZMessage message{kGZMsgCommand, gz::kBtnCmdActivated, id, 0};
                view.DoMessage(sender, message);
            };
            const int toggles = host.signsToggles;
            hooks.stops = true;
            {
                const WithoutCity free;
                click(0xab9537b7);
                CHECK(view.TertiaryMenuState() == 0xab954023u);
                view.ProcessViewCommand(0x6b98058a, false);   // what the toggle's button runs
                click(0x2992f72c);
                click(0x33);
                CHECK(view.TertiaryMenuState() == 0 && host.signsToggles == toggles);
            }
            hooks.stops = false;
            hooks.HandleToolEvents();
            CHECK(view.GetCurrentViewInputControl() == host.toolToCreate && host.signsToggles == toggles + 1);
            platform::ToolEventQueue().Publish(view.ToolsNow());
            CHECK(view.RemoveCurrentViewInputControl(false));
            // the toggle's key with the palette open, whose opening read waits ahead of it; a save between changes nothing
            const auto put = [&](cIGZWin* palette, std::uint32_t id) {
                auto* const toggle = new FakePanelButton(&mgr);
                toggle->SetID(id);
                palette->ChildAdd(toggle);
                return toggle;
            };
            const FakePanelButton* const toggle = put(signs, 0xeb9541eb);
            host.signsToggles = 0;
            host.acceleratorView = &view;
            view.SetKeyAccelerator(&host.accelerator);
            host.accelerator.found = true;
            host.accelerator.command = 0x6b98058a;
            hooks.stops = true;
            {
                const WithoutCity free;
                click(0xab9537b7);
                CHECK(view.TertiaryMenu() == signs && !toggle->IsOn() && key(0x42, true));
            }
            platform::FinishCityCalls();
            CHECK(host.signsToggles == 0 && !toggle->IsOn());
            hooks.HandleToolEvents();
            CHECK(host.signsToggles == 1 && toggle->IsOn());
            hooks.stops = false;
            platform::ToolEventQueue().Publish(view.ToolsNow());
            {
                const WithoutCity free;
                CHECK(key(0x42, true) && wait(done));
            }
            CHECK(host.signsToggles == 2 && toggle->IsOn());
            platform::ToolReplyQueue().Run();
            CHECK(!toggle->IsOn());
            // changed by another and not published yet: the palette opens with the old value, and the city's owner says the new one
            view.CloseTertiaryMenu();
            const FakePanelButton* const reopened = put(signs, 0xeb9541eb);
            host.signsToggles = 1;
            {
                const WithoutCity free;
                click(0xab9537b7);
                CHECK(view.TertiaryMenu() == signs && !reopened->IsOn() && wait(done));
            }
            platform::ToolReplyQueue().Run();
            CHECK(reopened->IsOn());
            host.accelerator.found = false;
            host.accelerator.command = 0x4242;
            host.acceleratorView = nullptr;
            view.SetKeyAccelerator(nullptr);
            // the vehicles' toggle clicked, the palette closed, opened with the old value and the toggle clicked again: two changes of the city's
            // value. A save makes them, and shows nothing
            auto* const cars = new cGZWin(&mgr);
            cars->AddRef();
            host.scriptWindows[0x8bb27c12] = cars;
            const auto press = [&](FakePanelButton* b) { b->SetChecked(!b->IsOn()); click(0xebfac720); };
            host.indicator = true;
            hooks.stops = true;
            FakePanelButton* shown = put(cars, 0xebfac720);
            {
                const WithoutCity free;
                click(0xabb27a7a);
                CHECK(shown->IsOn());
                press(shown);
                click(0xabb27a7a);
                CHECK(!View3DWinTestAccess::SecondaryMenu(view));
                shown = put(cars, 0xebfac720);
                click(0xabb27a7a);
                CHECK(shown->IsOn());
                press(shown);
            }
            platform::FinishCityCalls();
            CHECK(host.indicator && !shown->IsOn());
            hooks.HandleToolEvents();
            platform::ToolReplyQueue().Run();
            CHECK(host.indicator && shown->IsOn());
            press(shown);   // with the city: at once
            CHECK(!host.indicator && !shown->IsOn() && platform::ToolEventQueue().Empty());
            hooks.stops = false;
            view.CloseSecondaryMenu();
            host.scriptWindows.erase(0x8bb27c12);
            cars->Release();
            view.CloseTertiaryMenu();
            platform::ToolEventQueue().Publish(view.ToolsNow());
            host.scriptWindows.erase(0xab954023);
            signs->Release();
        }
        sender->Release();
        host.canZone = allowed;
        host.toolToCreate->Release();
        host.toolToCreate = nullptr;
    }
    TestDragOverPanel(hooks, &host);
    TestLineOfInput(hooks, host);
    const std::vector<std::string> beside = Pans(host, &hooks);
    for (std::size_t i = 0; i < pans.size(); ++i) {
        if (i >= beside.size() || pans[i] != beside[i]) std::printf("pan %zu: off \"%s\", beside the simulation thread \"%s\"\n", i, pans[i].c_str(), i < beside.size() ? beside[i].c_str() : "-");
        CHECK(i < beside.size() && pans[i] == beside[i]);
    }
    CHECK(Same(pans.at(0), "on exit off | tool pan held marked scrolls") && Same(pans.at(1), "| tool free"));
    TestToolEventEntry(view, hooks);
    TestHiddenPauseEnds(view, hooks, host);
    TestViewMovesUnderMouse(view, hooks, 0xa6b79612);
    TestViewMovesUnderMouse(view, hooks, 0xa6b79602);   // the city has zoomed or turned it
    TestViewAsksMainThread(view, hooks, host);
    {   // what the zoom buttons show without the city is the newest zoom that was asked for; the city's own is not read
        const int low = View3DWinTestAccess::Camera(view)->GetVirtualZoom();
        host.freeView = {low + 1, 0};
        CHECK(view.NewestZoom() == low);
        const WithoutCity free;
        CHECK(view.NewestZoom() == low + 1);
    }
    host.freeView.reset();
    TestMissionTexts(view, mgr, host);
    TestPlayersWork(view, hooks, host);
    TestLeftoverButtons(view, mgr, hooks, host);
    TestToolTicks(view, hooks);
    TestSaveBeside(view, host);
    {   // beside the simulation thread a scroll switches nothing off: its step draws with the render properties
        host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, true);
        host.globalProperties.SetBoolValue(kPropRenderShadows, true);
        host.holdCityWork = true;
        host.cityWork.clear();
        const int highlights = host.lightingHighlights, restores = host.lightingRestores;
        const std::size_t told = host.gameMessages.size();
        view.SetScrolling(true, 0.0f, 1.0f);
        CHECK(host.globalProperties.BoolValue(kPropRenderShadows) && host.lightingHighlights == highlights);
        view.SetScrolling(false, 0.0f, 0.0f);
        CHECK(host.cityWork.empty() && host.lightingRestores == restores && host.gameMessages.size() == told + 2);
        host.holdCityWork = false;
        host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, false);
    }
    platform::ToolEventQueue().Drop();
    platform::CityShutdownRelease();
    host.router.active = routed;
}

// A UI script of the game: its windows, with the classes, places, flags and parents that it gives them. The gauges (their classes say of themselves
// that they take the mouse: WinRCI.h, WinTrendBar.h, WinAuraAlert.h) are bare windows here, none of which gets a key; the map view is a window
// without a procedure, which answers as its class does (WinMapView.h).
cIGZWin* WindowsOfText(const std::string& text, cIGZWin* root, std::uint32_t id, cIGZWinMgr& mgr, std::vector<cGZWin*>& made);
std::string ScriptText(const dbpf::Package& game, std::uint32_t instance) {
    const dbpf::Entry* entry = game.Find(0, kView3DGuiGroup, instance);
    std::vector<std::uint8_t> bytes;
    if (!entry || !game.Read(*entry, bytes)) return {};
    return std::string(bytes.begin(), bytes.end());
}
cIGZWin* WindowsOfScript(const dbpf::Package& game, std::uint32_t instance, cIGZWin* root, std::uint32_t id, FakeMgr& mgr, std::vector<cGZWin*>& made) {
    const std::string text = ScriptText(game, instance);
    return text.empty() ? nullptr : WindowsOfText(text, root, id, mgr, made);
}
cIGZWin* WindowsOfText(const std::string& text, cIGZWin* root, std::uint32_t id, cIGZWinMgr& mgr, std::vector<cGZWin*>& made) {
    std::istringstream script(text);
    std::vector<cIGZWin*> parents{root};
    cIGZWin *last = nullptr, *asked = nullptr;
    for (std::string line; std::getline(script, line);) {
        if (line.find("<CHILDREN>") != std::string::npos) parents.push_back(last);
        if (line.find("</CHILDREN>") != std::string::npos) parents.pop_back();
        if (line.find("<LEGACY") == std::string::npos) continue;
        const auto value = [&line](const char* name) {
            const std::size_t at = line.find(std::string(" ") + name + "=");
            return at == std::string::npos ? std::string() : line.substr(at + std::strlen(name) + 2, line.find(' ', at + 1) - at - std::strlen(name) - 2);
        };
        const std::string type = value("clsid");
        cGZWin* window;
        gz::cGZWinBtn* button = nullptr;
        if (type == "GZWinBtn") window = button = new gz::cGZWinBtn(&mgr);
        else if (type == "GZWinBMP") {
            auto* const picture = new gz::cGZWinBMP(&mgr);
            picture->SetWinBMPFlag(gz::kWinBMPPassMessages, value("notify") == "yes");
            window = picture;
        }
        else if (type == "GZWinText" || type == "0xaa7cecfd") {
            gz::cGZWinText* const text = type == "GZWinText" ? new gz::cGZWinText(&mgr) : new cSC4WinText(&mgr);
            text->SetWinTextFlag(gz::kTextPassThrough, value("notify") == "yes");
            window = text;
        }
        else if (type == "GZWinGen" || type == "0x28c5a41f") window = new gz::cGZWinGen(&mgr);
        else if (type == "0xca1492ac") window = new cSC4WinAdviceList(&mgr);
        else if (type == "0xca318388") window = new cSC4WinMiniMap(&mgr);
        else if (type == "GZWinSlider") window = new gz::cGZWinSlider(&mgr);
        else if (type == "GZWinSpinner") window = new gz::cGZWinSpinner(&mgr);
        else if (type == "GZWinScrollbar") window = new gz::cGZWinScrollbar(&mgr);
        else if (type == "0xcbcbf1e0") window = new gz::cGZWinKnob(&mgr);
        else if (type == "0x89e1567c") window = new cSC4WinGenTransparent(&mgr);
        else if (type == "GZWinFlatRect") window = new gz::cGZWinFlatRect(&mgr);
        else if (type == "GZWinCustom") window = new gz::cGZWinCustom(&mgr);
        else if (type == "GZWinTextEdit") window = new gz::cGZWinTextEdit(&mgr);
        else window = new cGZWin(&mgr);
        window->SetID(static_cast<std::uint32_t>(std::strtoul(value("id").c_str(), nullptr, 16)));
        int l = 0, t = 0, r = 0, b = 0;
        std::sscanf(value("area").c_str(), "(%d,%d,%d,%d)", &l, &t, &r, &b);
        window->SetArea(l, t, r, b);
        // no title bar anywhere (there is nothing to draw one with): all but the map view say so. Each gets the empty procedure of a script's window
        // (gz/LegacyControl.cpp, InterpretPropertiesSC3WinGen; by the class's interface, so not the map view), which stays unless another replaces it.
        if (auto* const gen = dynamic_cast<gz::cGZWinGen*>(window)) {
            gen->SetWinGenFlag(static_cast<int>(gz::kGenDialog), value("titlebar") != "yes");
            if (value("iid") == "IGZWinGen") gen->SetWinProc(new cGZDummyWinProc());
        }
        window->SetFlag(kWinVisible, value("winflag_visible") != "no");
        window->SetFlag(gz::kWinFlagCanFocus, value("winflag_acceptfocus") != "no");
        window->SetFlag(kWinIgnoreCursor, value("winflag_ignoremouse") == "yes");
        if (type == "0xca318388") window->set_init_flag(true);   // its Init wants the host's picture of the city
        window->AddRef();   // as the script's loader holds it: a frame that takes no focus is asked for it in its Init
        window->Init();
        parents.back()->ChildAdd(window);
        window->Release();
        if (button) button->SetBtnFlag(gz::kBtnActOnDown, value("triggerondown") == "on");
        made.push_back(window);
        last = window;
        if (window->GetID() == id && (parents.size() == 1 || !asked)) asked = window;   // the map view is inside its frame
    }
    if (asked) asked->AddRef();
    return asked;
}

// A procedure whose class says without a condition that it takes all without the city: the graphs' and the budget's.
struct TakesAllProc final : gz::cIGZWinProc, platform::HearsInput {
    int refs = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool DoWinProcMessage(cIGZWin*, cGZMessage&) override { return false; }
    bool HearsFree(const cGZMessage&) const override { return true; }
};

// The "Figures" panel (app/NativeFigures.cpp) in a real view under the real window manager, its windows built from the script that it makes of
// the game's own; its timer is fired by hand (stubs/SDL.h).
void TestFigures(FakeHost& host) {
    const char* folder = std::getenv("SC4_TEST_GAME_DIR");
    dbpf::Package game;
    if (!folder || !game.Open(std::string(folder) + "/SimCity_1.dat")) {
        std::printf("sc4_view3dwin: no SC4_TEST_GAME_DIR, the figures panel is not looked at\n");
        return;
    }
    std::string script;
    CHECK(native::FiguresScript(ScriptText(game, 0xebd0d36c), ScriptText(game, 0x0a7df315), script));
    // the plain frame, which stretches to any size: not the chooser's picture, whose list box and ferry do not
    CHECK(script.find(" image={46a006b0,144161e4} blttype=edge ") != std::string::npos && script.find("8c0e0f2d") == std::string::npos);
    native::WinMgr mgr;
    CHECK(mgr.Init());
    native::SetActiveWinMgr(&mgr);
    mgr.GetMainWindow()->SetArea(0, 0, 800, 600);
    ControlLog log;
    log.hearsChars = log.tellsKeys = true;
    auto* const tool = new TestControl(log);
    tool->AddRef();
    std::vector<cGZWin*> windows;
    const auto newView = [&] {
        auto* const view = new cSC4View3DWin(&mgr);
        view->AddRef();
        View3DWinTestAccess::Coverage(*view) = &host.coverage;
        CHECK(view->Init());
        view->SetArea(0, 0, 800, 600);
        CHECK(mgr.GetMainWindow()->ChildAdd(view->AsIGZWin()));
        view->SetKeyAccelerator(&host.accelerator);
        CHECK(view->SetCurrentViewInputControl(tool, 0));
        return view;
    };
    struct Game final : native::FiguresHost {
        native::CityFigures city;
        std::string stored;
        std::function<cIGZWin*(cSC4View3DWin&)> make;
        native::CityFigures Shown() override { return city; }
        std::string Text(std::uint32_t, std::uint32_t id) override {
            return id == 0xea946efc ? "Date:  %s" : "Name" + std::to_string(id & 0xfff) + " (B" + std::to_string(id & 0xfff) + ")";
        }
        std::string Number(std::int64_t v) override { return std::to_string(v); }
        std::string Money(std::int64_t v) override { return "$" + std::to_string(v); }
        std::string Date(int d, int m, int y) override { return std::to_string(m) + "/" + std::to_string(d) + "/" + std::to_string(y); }
        std::string LoadSettings() override { return stored; }
        void SaveSettings(const std::string& line) override { stored = line; }
        cIGZWin* NewWindow(cSC4View3DWin& view) override { return make(view); }
    } figures;
    figures.make = [&](cSC4View3DWin& into) { return WindowsOfText(script, into.AsIGZWin(), native::kFiguresWindow, mgr, windows); };
    figures.city.city = figures.city.simulator = true;
    figures.city.day = 2, figures.city.month = 3, figures.city.year = 2054, figures.city.startYear = 2000, figures.city.population = 1200, figures.city.funds = 50000;
    figures.city.demands[0].value = 10.6f, figures.city.demands[1].value = -20, figures.city.demands[2].value = 30;
    const bool found = host.accelerator.found;
    const std::uint32_t only = host.accelerator.only, command = host.accelerator.command;
    host.accelerator.found = true, host.accelerator.only = 'N', host.accelerator.command = 0x0cbc4f09;
    host.toggleFigures = [&](cSC4View3DWin& view) { native::ToggleFigures(view, figures); };
    auto* view = newView();

    const auto window = [&] { return view->GetChildWindowFromID(native::kFiguresWindow); };
    const auto child = [&](std::uint32_t id) { return window() ? window()->GetChildWindowFromIDRecursive(id) : nullptr; };
    const auto shows = [&](std::uint32_t id) { cIGZWin* const w = child(id); return w && w->IsVisible() ? std::string(w->GetCaption().ToChar()) : std::string("-"); };
    const auto lines = [&] {
        std::string all;
        for (int i = 0; i < native::kFigureCount; ++i)
            if (const std::string name = shows(native::kFigureName + i); name != "-") all += name + "=" + shows(native::kFigureValue + i) + "|";
        return all;
    };
    const auto key = [&](std::uint32_t mods = 0) {
        mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'N', mods);
        mgr.ProcessInputKeyboard(kGZMsgKeyUp, 'N', mods);
    };
    const auto mouse = [&](std::uint32_t type, int x, int y) {
        cGZMessage m{type, static_cast<std::uint64_t>(x), static_cast<std::uint64_t>(y), type == kGZMsgMouseUpL ? 0u : 0x10u << 16};
        mgr.ProcessMouseMessage(m);
    };
    const auto click = [&](std::uint32_t id) {
        cIGZWin* const target = child(id);
        CHECK(target && target->IsVisible());
        int x = 5, y = 5;
        target->WindowToScreenCoordinates(x, y);
        mouse(kGZMsgMouseDownL, x, y), mouse(kGZMsgMouseUpL, x, y);
    };
    const auto at = [&] { return std::pair(window()->GetL(), window()->GetT()); };

    // N: nothing before the city is founded, nor for a held key or a button that drags
    mgr.GZSetFocus(view->AsIGZWin());
    key();
    CHECK(!window() && figures.stored.empty());
    figures.city.established = true;
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'N', 0x40000000);
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'N', 0x20);
    CHECK(!window());
    log.heard.clear();
    key();
    CHECK(window() && log.keysDown == 0 && mgr.GZGetFocus() == view->AsIGZWin());
    const auto fire = g_timerCallback;
    void* const timer = g_timerParam;
    const auto tick = [&] { fire(100, timer); };
    // the six lines of the start, at the upper right
    CHECK(lines() == "Date=3/2/54|Name2854  (B2854)=1200|Name3580  (B3580)=$50000|B2457=11|B2458=-20|B2459=30|");
    CHECK(at() == std::pair(800 - native::kFiguresWidth - 8, 60));
    // the mod "realistic": "Out of work" by wealth, a dash before anybody was searched for, and gone with the mod off
    const std::string plain = lines();
    const int height = window()->GetH();
    figures.city.outOfWork[0] = 14, figures.city.outOfWork[1] = -1, figures.city.outOfWork[2] = 0;
    tick();
    CHECK(lines() == plain + "Out  of  work  (B2457)=14 %|Out  of  work  (B2458)=-|Out  of  work  (B2459)=0 %|" && window()->GetH() > height);
    figures.city.outOfWork[0] = -2;
    tick();
    CHECK(lines() == plain && window()->GetH() == height);
    // the look "Modern": beside a drive's mission panel; and over the bar the city scrolls at the last row, but not under a tool that scrolls itself
    gz::g_lowBar = gz::g_lowBarShown = 84;
    auto* const other = new cGZWin(&mgr);
    CHECK(other->Init() && view->ChildAdd(other));
    other->SetID(kMissionPanelId), other->SetArea(580, 8, 792, 328);
    tick();
    CHECK(at() == std::pair(580 - native::kFiguresWidth - 8, 60));
    other->SetArea(0, 516, 800, 600);
    const std::uint8_t edges = std::exchange(host.preferences[kPrefsEdgeScrollEnabled], std::uint8_t{1});
    for (const bool self : {true, false}) {
        log.selfScrolling = self;   // the tool's
        mouse(kGZMsgMouseMove, 400, 599);
        CHECK(View3DWinTestAccess::Scrolling(*view) != self);
    }
    mouse(kGZMsgMouseMove, 20, 300);   // away from the edge, it stops
    host.preferences[kPrefsEdgeScrollEnabled] = edges;
    view->ChildDelete(other);
    gz::g_lowBar = gz::g_lowBarShown = 0;
    tick();
    CHECK(at() == std::pair(800 - native::kFiguresWidth - 8, 60));

    // a figure that changes writes its line only
    for (int i = 0; i < native::kFigureCount; ++i) child(native::kFigureValue + i)->SetCaption(cRZString("#"));
    tick();
    figures.city.funds = -5;
    tick();
    for (int i = 0; i < native::kFigureCount; ++i) CHECK(std::string(child(native::kFigureValue + i)->GetCaption().ToChar()) == (i == 2 ? "$-5" : "#"));

    // no click through and no keyboard taken: on the panel the tool hears nothing, beside it it does
    log.heard.clear();
    const auto [left, top] = at();
    mouse(kGZMsgMouseDownL, left + 100, top + 40), mouse(kGZMsgMouseUpL, left + 100, top + 40);
    CHECK(log.heard.empty() && mgr.GZGetFocus() == view->AsIGZWin() && at() == std::pair(left, top));
    mouse(kGZMsgMouseDownL, left - 30, top + 40), mouse(kGZMsgMouseUpL, left - 30, top + 40);
    CHECK(!log.heard.empty());

    // dragged by its frame, never out of the picture
    mouse(kGZMsgMouseDownL, left + 100, top + 10);
    mouse(kGZMsgMouseMove, left + 60, top + 50);
    CHECK(at() == std::pair(left - 40, top + 40));
    mouse(kGZMsgMouseMove, -500, 900);
    mouse(kGZMsgMouseUpL, -500, 900);
    CHECK(at() == std::pair(0, 600 - window()->GetH()));
    mouse(kGZMsgMouseMove, 300, 300);
    CHECK(at() == std::pair(0, 600 - window()->GetH()));
    mouse(kGZMsgMouseDownL, 100, window()->GetT() + 10);
    mouse(kGZMsgMouseMove, 300, window()->GetT() - 100), mouse(kGZMsgMouseUpL, 300, window()->GetT() + 10);
    const auto placed = at();
    CHECK(std::pair(native::ParseFigures(figures.stored).x, native::ParseFigures(figures.stored).y) == placed);   // saved at the release

    // the button: every figure with its tick, full names; a tick changes what the lines are
    click(native::kFiguresButton);
    CHECK(window()->GetW() == native::kFiguresListWidth && shows(native::kFigureName + 14) == "Name2468  (B2468)" && shows(native::kFigureValue) == "-" &&
          child(native::kFigureTick + 14)->IsVisible());
    click(native::kFigureTick + 3), click(native::kFigureTick + 1);
    click(native::kFiguresButton);
    figures.city.mayorRating = -7;
    tick();
    CHECK(window()->GetW() == native::kFiguresWidth && shows(native::kFigureValue + 3) == "-7" && !child(native::kFigureName + 1)->IsVisible() &&
          !child(native::kFigureTick + 3)->IsVisible());

    // a smaller view (the window, the UI scale): the panel stays in it, and returns to its place with the room
    view->SetArea(0, 0, 320, 240);
    tick();
    CHECK(window()->GetL() + window()->GetW() <= 320 && window()->GetT() + window()->GetH() <= 240 && window()->GetL() >= 0 && window()->GetT() >= 0);
    view->SetArea(0, 0, 800, 600);
    tick();
    CHECK(at() == placed);

    // the city closing with it open: the timer goes with the window, and the next city has the panel as it was left
    const std::string left_open = figures.stored;
    CHECK(view->Shutdown() && !window() && !g_timerCallback && figures.stored == left_open);
    for (int i = 0; i < 5; ++i) mgr.Pump();
    mgr.GetMainWindow()->ChildRemove(view->AsIGZWin());
    view->Release();
    view = newView();
    figures.city.established = false;   // ... hidden until the next one is founded
    native::RestoreFigures(*view, figures);
    CHECK(window() && !window()->IsVisible() && at() == placed);
    figures.city.established = true;
    g_timerCallback(100, g_timerParam);
    CHECK(window()->IsVisible() && shows(native::kFigureValue + 3) == "-7" && !child(native::kFigureName + 1)->IsVisible());
    mgr.GZSetFocus(view->AsIGZWin());
    key();   // closed, and so it stays
    CHECK(!window() && !native::ParseFigures(figures.stored).open);
    native::RestoreFigures(*view, figures);
    CHECK(!window());

    // a damaged line is the start's: closed, upper right, the six
    const native::FiguresChoice start;
    for (const char* damaged : {"", "1", "1 5 6", "2 5 6 77", "1 5 6 77 x", "1 5 6 ffffff", "garbage"}) {
        const native::FiguresChoice read = native::ParseFigures(damaged);
        CHECK(!read.open && read.x == start.x && read.y == start.y && read.ticks == start.ticks);
    }
    CHECK(view->Shutdown());
    mgr.GetMainWindow()->ChildRemove(view->AsIGZWin());
    view->Release();
    tool->Release();
    host.toggleFigures = nullptr;
    host.accelerator.found = found, host.accelerator.only = only, host.accelerator.command = command;
    CHECK(mgr.Shutdown());
    native::SetActiveWinMgr(nullptr);
}

// The "Search" window (app/NativeSearch.cpp) in a real view under the real window manager, its windows built from the script that it makes of
// the game's own.
void TestSearch(FakeHost& host) {
    const char* folder = std::getenv("SC4_TEST_GAME_DIR");
    dbpf::Package game;
    if (!folder || !game.Open(std::string(folder) + "/SimCity_1.dat")) {
        std::printf("sc4_view3dwin: no SC4_TEST_GAME_DIR, the search window is not looked at\n");
        return;
    }
    std::string script;
    CHECK(native::SearchScript(ScriptText(game, 0xebd0d36c), ScriptText(game, 0x8a5ab1cb), script));
    struct Money final : sc4::ILanguageFormatter {   // the language's, for the price
        void FormatMoney(std::int64_t value, cIGZString& out, const cRZString& symbol) override {
            out.AssignFromCString((symbol.ToChar() + std::to_string(value)).c_str());
        }
        void FormatMoney(double, cIGZString&, const cIGZString&, const cRZString&) override {}
        void FormatNumber(std::int64_t, cRZString&) override {}
    } money;
    sc4::ILanguageFormatter* const formatter = sc4::GetLanguageFormatter();
    sc4::SetLanguageFormatter(&money);

    native::WinMgr mgr;
    CHECK(mgr.Init());
    native::SetActiveWinMgr(&mgr);
    mgr.GetMainWindow()->SetArea(0, 0, 800, 600);
    auto* const view = new cSC4View3DWin(&mgr);
    view->AddRef();
    View3DWinTestAccess::Coverage(*view) = &host.coverage;
    CHECK(view->Init());
    view->SetArea(0, 0, 800, 600);
    CHECK(mgr.GetMainWindow()->ChildAdd(view->AsIGZWin()));
    ControlLog log;
    log.hearsChars = log.tellsKeys = true;
    auto* const tool = new TestControl(log);
    tool->AddRef();
    CHECK(view->SetCurrentViewInputControl(tool, 0));
    const bool found = host.accelerator.found;
    const std::uint32_t only = host.accelerator.only, command = host.accelerator.command;
    host.accelerator.found = true, host.accelerator.only = 'O', host.accelerator.command = 0x0cbc4f08;
    view->SetKeyAccelerator(&host.accelerator);
    View3DWinTestAccess::CurrentPanel(*view) = 1;
    const bool zones = std::exchange(host.canZone, true);
    cSC4ViewInputControl* const made = std::exchange(host.toolToCreate, nullptr);
    const int lots = host.placeLots;

    std::vector<cGZWin*> windows;
    host.openSearch = [&](cSC4View3DWin& into) {
        cIGZWin* const window = WindowsOfText(script, into.AsIGZWin(), native::kSearchWindow, mgr, windows);
        CHECK(window);
        native::AttachSearch(into, *window);
        window->Release();
    };
    const auto building = [&](std::uint32_t id, const char* name, std::uint32_t cost, const char* reason = "") {
        BuildingRow row;
        row.id = id, row.name = name, row.cost = cost, row.reason = reason, row.enabled = !*reason;
        row.type = static_cast<std::uint32_t>(host.searchable.size()) + 1;
        host.searchable.push_back(std::move(row));
    };
    building(11, "Fire Station", 1000);
    building(12, "Caf\xc3\xa9 Op\xc3\xa9ra", 0);
    building(13, "Police Station", 800, "One only.");
    building(14, "Stadium", 50000);
    building(15, "Bus Stop", 10);
    building(14, "Stadium", 50000);   // two building types on one lot: one row

    const auto key = [&](std::uint32_t code, std::uint32_t mods = 0) {
        mgr.ProcessInputKeyboard(kGZMsgKeyDown, code, mods);
        mgr.ProcessInputKeyboard(kGZMsgKeyUp, code, mods);
    };
    const auto type = [&](const char* text) {
        for (const char* c = text; *c; ++c) mgr.ProcessInputKeyboard(kGZMsgCharacter, static_cast<std::uint32_t>(*c), 0);
    };
    const auto window = [&] { return view->GetChildWindowFromID(native::kSearchWindow); };
    const auto child = [&](std::uint32_t id) { return window() ? window()->GetChildWindowFromIDRecursive(id) : nullptr; };
    const auto shows = [&](std::uint32_t id) { cIGZWin* const w = child(id); return w && w->IsVisible() ? std::string(w->GetCaption().ToChar()) : std::string("-"); };
    const auto names = [&] {
        std::string all;
        for (int i = 0; i < native::kSearchRows; ++i)
            if (const std::string name = shows(native::kSearchName + i); name != "-") all += name + "|";
        return all;
    };
    const auto marked = [&] {
        for (int i = 0; i < native::kSearchRows; ++i)
            if (child(native::kSearchMark + i) && child(native::kSearchMark + i)->IsVisible()) return shows(native::kSearchName + i);
        return std::string("-");
    };
    const auto line = [&] { return shows(native::kSearchLine); };
    const auto clear = [&] {
        for (int i = 0; i < 100 && !line().empty(); ++i) key(0x08);
        CHECK(line().empty());
    };

    // O opens it, and neither the key nor its letter reaches a tool or the line; every building once, by name
    log.heard.clear();
    mgr.GZSetFocus(view->AsIGZWin());
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'O', 0);
    type("o");
    mgr.ProcessInputKeyboard(kGZMsgKeyUp, 'O', 0);
    CHECK(window() && line().empty() && log.heard.empty() && mgr.GZGetFocus() == child(native::kSearchLine));
    CHECK(names() == "Bus Stop|Caf\xc3\xa9 Op\xc3\xa9ra|Fire Station|Police Station|Stadium|" && marked() == "Bus Stop");
    CHECK(shows(native::kSearchPrice + 1).empty() && shows(native::kSearchPrice + 2) == "\xc2\xa7" "1000");

    // the narrowing: case and accents do not matter, every word has to be there, a name that starts with one comes first
    type("STA");
    CHECK(line() == "sta" && names() == "Stadium|Fire Station|Police Station|");
    type(" fi");
    CHECK(names() == "Fire Station|");
    clear();
    type("opera cafe");
    CHECK(names() == "Caf\xc3\xa9 Op\xc3\xa9ra|");
    clear();
    type("zzz");
    CHECK(names().empty() && shows(native::kSearchNote) == "No building has these words.");
    CHECK(native::SearchFold("\xc3\x84pfel \xc5\x81\xc3\xb3" "d\xc5\xba \xc3\x97 e\xcc\x81") == "apfel lodz \xc3\x97 e");
    // typing started no tool, and so after a click on the city or on a button of it
    CHECK(log.heard.empty() && log.characters == 0 && log.keysDown == 0);
    clear();
    mgr.GZSetFocus(view->AsIGZWin());
    type("b");
    CHECK(line() == "b" && mgr.GZGetFocus() == child(native::kSearchLine) && log.characters == 0);
    mgr.GZSetFocus(view->AsIGZWin());
    key(0x08);
    CHECK(line().empty() && log.keysDown == 0);

    // the arrows move the mark; a greyed building shows its reason and is not taken; a press that drags does not click
    key(0x28), key(0x28), key(0x28);
    CHECK(marked() == "Police Station" && shows(native::kSearchNote) == "One only.");
    key(0x0d);
    CHECK(window() && host.placeLots == lots && marked() == "Police Station");
    key(0x26);
    CHECK(marked() == "Fire Station" && shows(native::kSearchNote).empty());
    // a reward lost between the list and the choice is refused with the reason
    host.searchable[0].enabled = false, host.searchable[0].reason = "The mayor lost it.";
    key(0x0d);
    CHECK(window() && host.placeLots == lots && shows(native::kSearchNote) == "The mayor lost it.");
    host.searchable[0].enabled = true, host.searchable[0].reason.clear();
    key(0x0d);   // and taken once it is back: the window goes, the tool is made, the city has the keys
    CHECK(!window() && host.placeLots == lots + 1 && host.lastPlaceLot == 11 && mgr.GZGetFocus() == view->AsIGZWin());
    mgr.Pump();
    type("b");
    CHECK(log.characters == 1);   // ... as the tool hears now what it did not before

    // while it is open O is a letter, the first one too ("Opera"); Esc closes
    key('O');
    CHECK(window());
    key('O');
    type("o");
    CHECK(window() && line() == "o");
    key(0x1b);
    CHECK(!window());
    mgr.Pump();
    // not for a held key's repeat or while a button drags, nor in the god panels and My Sim's
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'O', 0x40000000);
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'O', 0x20);
    for (const int panel : {0, 2, 4}) {
        View3DWinTestAccess::CurrentPanel(*view) = panel;
        key('O');
    }
    View3DWinTestAccess::CurrentPanel(*view) = 1;
    CHECK(!window());

    // a click takes its row, the wheel scrolls; the list shows six of many
    for (int i = 0; i < 20; ++i) building(100 + i, ("Yard " + std::string(1, static_cast<char>('a' + i))).c_str(), 1);
    key('O');
    type("yard");
    for (int i = 0; i < 8; ++i) key(0x28);
    CHECK(marked() == "Yard i" && shows(native::kSearchName) == "Yard d" && shows(native::kSearchName + 5) == "Yard i");
    cIGZWin* const list = child(native::kSearchList);
    cGZMessage wheel{kGZMsgMouseWheel, 0, 0, static_cast<std::uint16_t>(-240)};
    CHECK(list && (list->DoMessage(wheel), shows(native::kSearchName) == "Yard f"));
    {
        int x = 0, y = 2 * native::kSearchRowHeight + 5;
        list->WindowToScreenCoordinates(x, y);
        cGZMessage down{kGZMsgMouseDownL, static_cast<std::uint64_t>(x + 100), static_cast<std::uint64_t>(y), 0x10u << 16};
        cGZMessage up{kGZMsgMouseUpL, static_cast<std::uint64_t>(x + 100), static_cast<std::uint64_t>(y), 0};
        mgr.ProcessMouseMessage(down);
        mgr.ProcessMouseMessage(up);
    }
    CHECK(!window() && host.placeLots == lots + 2 && host.lastPlaceLot == 107);
    mgr.Pump();

    // the list is read in parts, a frame each; Enter before it is all there waits for it
    host.searchPart = 3;
    key('O');
    type("yard a");
    key(0x0d);
    CHECK(window() && host.placeLots == lots + 2);
    for (int i = 0; i < 20 && window(); ++i) mgr.Pump();
    CHECK(!window() && host.placeLots == lots + 3 && host.lastPlaceLot == 100);
    mgr.Pump();

    // a marked building that is gone when it is chosen leaves the list, the last one read too; the reward cheat is read anew then
    host.searchPart = SIZE_MAX;
    host.searchable.clear();
    building(31, "Ash", 1);
    building(32, "Birch", 1);
    key('O');
    key(0x28);
    CHECK(marked() == "Birch");
    host.searchable[1].id = 0, host.unlocked = true;
    key(0x0d);
    CHECK(window() && names() == "Ash|" && marked() == "Ash" && shows(native::kSearchNote) == "Birch is no longer offered." && host.searchedUnlocked);
    host.unlocked = false;
    key(0x1b);
    mgr.Pump();

    // letters outside ASCII arrive as the window system sends them, all their bytes: a text event's, from mgr.ProcessInputText on
    host.searchable.clear();
    building(41, "\xd0\x9f\xd0\xbe\xd0\xb6\xd0\xb0\xd1\x80\xd0\xbd\xd0\xb0\xd1\x8f", 1);   // "Pozharnaya", Cyrillic
    building(42, "Cl\xc3\xadnica", 1);
    building(43, "\xd0\x81\xd0\xbb\xd0\xba\xd0\xb0", 1);                                             // "Yolka", with the two dots
    mgr.ProcessInputKeyboard(kGZMsgKeyDown, 'O', 0);
    mgr.ProcessInputText("\xd1\x89");   // the O key's letter on a Russian keyboard is not typed
    mgr.ProcessInputKeyboard(kGZMsgKeyUp, 'O', 0);
    CHECK(window() && line().empty());
    mgr.ProcessInputText("\xc3\xad");
    CHECK(line() == "\xc3\xad" && names() == "Cl\xc3\xadnica|");
    key(0x1b);
    mgr.Pump();
    key('O');   // an input method's: the key gave no letter
    mgr.ProcessInputText("\xc3\xad");
    CHECK(line() == "\xc3\xad");
    clear();
    mgr.ProcessInputText("\xd0\x9f\xd0\x9e\xd0\x96");   // capitals
    CHECK(line() == "\xd0\x9f\xd0\x9e\xd0\x96" && names() == "\xd0\x9f\xd0\xbe\xd0\xb6\xd0\xb0\xd1\x80\xd0\xbd\xd0\xb0\xd1\x8f|");
    clear();
    mgr.ProcessInputText("\xd0\xb5\xd0\xbb");
    CHECK(names() == "\xd0\x81\xd0\xbb\xd0\xba\xd0\xb0|");
    CHECK(native::SearchFold("\xd0\x90\xd0\xaf\xd0\x84\xd2\x90") == "\xd0\xb0\xd1\x8f\xd1\x94\xd2\x91");
    key(0x1b);
    mgr.Pump();

    // an answer that comes while a dialog is open is not taken: the window stays, and has the keys again when the dialog ends
    {
        host.searchable.clear();
        building(51, "Ash", 1);
        building(52, "Birch", 1);
        host.searchPart = 1;
        const int placed = host.placeLots;
        auto* const dialog = new BoxWindow(&mgr);
        dialog->AddRef();
        view->AsIGZWin()->ChildAdd(dialog);   // as a sign's
        key('O');
        key(0x0d);   // waits for the whole list, which comes under the dialog
        int frames = 0;
        mgr.modalPump = [&] {
            mgr.Pump();
            if (frames == 0) {   // the dialog's keys are not the search's
                mgr.GZSetFocus(dialog);
                key(0x1b);
                CHECK(window() && mgr.GZGetFocus() == dialog);
            }
            if (++frames == 20) mgr.EndModal(dialog, 1);
        };
        mgr.DoModalWin(dialog);
        mgr.modalPump = nullptr;
        CHECK(window() && host.placeLots == placed && mgr.GZGetFocus() == child(native::kSearchLine));
        key(0x0d);
        CHECK(!window() && host.placeLots == placed + 1 && mgr.GZGetFocus() == view->AsIGZWin());
        mgr.Pump();
        key('O');
        CHECK(window());   // the keys still reach the city
        key(0x1b);
        mgr.Pump();
        dialog->Release();
    }

    // 5,000 buildings of plug-ins: no key and no frame's part takes long
    host.searchable.clear();
    for (int i = 0; i < 5000; ++i) building(1000 + i, ("Plug-in building " + std::to_string(i * 7919 % 5000) + " of the made-up set").c_str(), 100);
    host.searchPart = 500;
    double part = 0, stroke = 0;
    const auto timed = [](double& longest, const auto& step) {
        const double began = platform::PerfNowMs();
        step();
        longest = std::max(longest, platform::PerfNowMs() - began);
    };
    timed(part, [&] { key('O'); });
    for (int i = 0; i < 20; ++i) timed(part, [&] { mgr.Pump(); });
    for (const char* letter : {"b", "u", "i", "l", "d", " ", "4", "2"}) timed(stroke, [&] { type(letter); });
    for (int i = 0; i < 8; ++i) timed(stroke, [&] { key(0x28); });
    for (int i = 0; i < 100 && !line().empty(); ++i) timed(stroke, [&] { key(0x08); });
    CHECK(line().empty());
    std::printf("search window with 5000 rows: longest frame's part %.1f ms, longest key %.1f ms\n", part, stroke);
#if !__has_feature(address_sanitizer) && !__has_feature(thread_sanitizer)
    CHECK(part < 50 && stroke < 50);
#endif
    // the city closing with it open, parts still to come: nothing is read for a window that is gone
    key(0x1b);
    mgr.Pump();
    key('O');
    const int reads = host.searchReads;
    CHECK(window() && view->Shutdown() && !window());
    for (int i = 0; i < 20; ++i) mgr.Pump();
    CHECK(host.searchReads == reads);

    host.openSearch = nullptr;
    host.searchable.clear();
    host.searchPart = SIZE_MAX;
    host.accelerator.found = found, host.accelerator.only = only, host.accelerator.command = command;
    host.canZone = zones;
    host.toolToCreate = made;
    sc4::SetLanguageFormatter(formatter);
    mgr.GetMainWindow()->ChildRemove(view->AsIGZWin());
    view->Release();
    tool->Release();
    CHECK(mgr.Shutdown());
    native::SetActiveWinMgr(nullptr);
}

// The toolbar, the five panels of the F keys and what is opened from them, as AddGUI (and the budget) makes them of the game's own scripts; the
// menus of their buttons, a mission's panel, the dashboards, the help of the keys and the bridge chooser: every window that the mouse can reach
// says that it takes a move, both buttons and the wheel without the city, and every window that can have the focus, with its parents, that it
// takes a key (the thread-check build stops at one that does not: gz/Win.h, AssertTakesFree).
void TestPanelsTakeTheMouse(FakeMgr& mgr, FakeHost& host) {
    const char* folder = std::getenv("SC4_TEST_GAME_DIR");
    dbpf::Package game;
    if (!folder || !game.Open(std::string(folder) + "/SimCity_1.dat")) {
        std::printf("sc4_view3dwin: no SC4_TEST_GAME_DIR, the game's panels are not looked at\n");
        return;
    }
    host.scriptWindows.clear();
    host.toolbarButton = nullptr;   // the last view deleted its windows
    host.compassWindow = nullptr;
    host.bmpWindow = nullptr;
    std::vector<cGZWin*> windows;
    std::map<std::uint32_t, cIGZWin*> tops;
    bool menus = false;   // later: any window that the view asks for
    host.realWindows = [&](const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) -> cIGZWin* {
        const std::uint32_t opened[] = {kPanelWindowId, kNewsTickerScriptId, kMapViewScriptId, kMayorPanelScriptId, kGraphsScriptId, kBuildingSelectScriptId};
        const bool ours = std::find(std::begin(opened), std::end(opened), id) != std::end(opened) ||
                          std::find(std::begin(kPanelScriptIds), std::end(kPanelScriptIds), id) != std::end(kPanelScriptIds);
        if (!ours && !menus) return nullptr;
        cIGZWin* const window = WindowsOfScript(game, key.instance, parent, id, mgr, windows);
        CHECK(window);
        tops[id] = window;
        return window;
    };
    auto* const view = new cSC4View3DWin(&mgr);
    view->AddRef();   // the panels let go of their filter
    View3DWinTestAccess::Coverage(*view) = &host.coverage;
    CHECK(view->Init());
    view->AddGUI();
    CHECK(tops.size() == 11);
    // the procedures that the host puts on three of them, and the ticker's on its window
    TakesAllProc all;
    auto* const ticker = new cSC4NewsTickerWinProc();
    ticker->AddRef();
    // the building styles' procedure makes all its windows tell it of the mouse (the spinner's would else tell the frame it is drawn in)
    CHECK(tops.count(kBuildingSelectScriptId));
    auto* const styles = new cSC4BuildingSelectWinProc(tops[kBuildingSelectScriptId]);
    styles->AddRef();
    CHECK(styles->Init());
    for (const std::uint32_t id : {kNewsTickerScriptId, kGraphsScriptId}) {
        void* gen = nullptr;
        CHECK(tops.count(id) && tops[id]->QueryInterface(kGZIID_cIGZWinGen, &gen));
        if (!gen) continue;
        auto* const window = static_cast<gz::cIGZWinGen*>(gen);
        if (id == kNewsTickerScriptId) ticker->Init(window);   // fails at the lists of advice, which have no page here
        else window->SetWinProc(&all);
        window->Release();
    }
    cIGZWin* const budget = WindowsOfScript(game, kBudgetUIWindowScript, view, kBudgetUIWindowId, mgr, windows);
    void* gen = nullptr;
    CHECK(budget && budget->QueryInterface(kGZIID_cIGZWinGen, &gen));
    if (gen) {
        static_cast<gz::cIGZWinGen*>(gen)->SetWinProc(&all);
        static_cast<gz::cIGZWinGen*>(gen)->Release();
        nSC4UI::ClearAcceptFocusFlagRecursive(budget);   // as its procedure does
        budget->Release();
    }
    CHECK(windows.size() > 700);
    platform::CityLockData().mode = platform::SimThreadMode::Normal;   // as with the mod: the ticker answers by it (ShownAdvice.h)
    int slots = 0, focusable = 0;
    const auto askAll = [&] {
        for (cGZWin* const window : windows) {
            auto* const button = dynamic_cast<gz::cGZWinBtn*>(window);
            slots += MySimSlotOf(window->GetID()) >= 0;
            CHECK(window->GetParentWin());
            if (window->GetFlag(kWinIgnoreCursor)) continue;
            if (window->GetID() == nSC4UI::kAlignChildId && !window->IsVisible()) continue;   // the anchors (0xaaaa), hidden at every level and never shown
            // hidden by the script, and nothing shows them: the My Sims pages' buttons of an older design
            const std::uint32_t id = window->GetID();
            if (id == 0xea1f1dba || id == 0xea1f1eac || id == 0x2a1f1f40 || id == 0x8a1f1dd3) { CHECK(!window->IsVisible()); continue; }
            const auto ask = [](cGZWin* asked, const cGZMessage& message) {
                const bool free = asked->TakesFree(message);
                cIGZWin* const in = asked->GetParentWin();
                if (!free) std::printf("window %08x (in %08x, %s), message %x %llu\n", asked->GetID(), in ? in->GetID() : 0, typeid(*asked).name(),
                                       message.type, static_cast<unsigned long long>(message.param1));
                CHECK(free);
            };
            if (button) button->SetBtnFlag(static_cast<int>(gz::kBtnPressed), true);   // so that a release over it is a click
            for (const std::uint32_t type : {kGZMsgMouseMove, kGZMsgMouseDownL, kGZMsgMouseUpL, kGZMsgMouseDownR, kGZMsgMouseUpR, kGZMsgMouseWheel})
                ask(window, cGZMessage{type, 1, 1, 0});
            // A key goes to the window with the focus, and before that its early form to each of its parents (WinMgrBase.cpp, ProcessKeyboardMessage).
            // Not asked: the taxes' and the loans' dialogs, which are up only while their line has the city by name (BudgetUIWinProc.cpp,
            // DisplayTaxesWindow and DisplayLoanWindow).
            bool dialog = false;
            for (cIGZWin* above = window; above && above != static_cast<cIGZWin*>(view); above = above->GetParentWin())
                dialog |= above->GetID() == kBudgetUITaxesWindowId || above->GetID() == kBudgetUILoanWindowId;
            if (window->GetFlag(gz::kWinFlagCanFocus) && !dialog) {
                ++focusable;
                CHECK(typeid(*window) != typeid(cGZWin));   // a stand-in takes any key, its class may not
                for (const std::uint32_t key : {0x41u, 0x0du, 0x20u}) {   // a letter, and the two that press a button
                    for (const std::uint32_t type : {kGZMsgKeyDown, kGZMsgKeyUp, kGZMsgCharacter}) ask(window, cGZMessage{type, key, 0, 0});
                    for (cIGZWin* above = window; above && above != static_cast<cIGZWin*>(view); above = above->GetParentWin())
                        ask(static_cast<cGZWin*>(above), cGZMessage{gz::kWinMgrMsgKeyPreview, 0, kGZMsgKeyDown, 0});
                }
            }
            if (button) button->SetBtnFlag(static_cast<int>(gz::kBtnPressed), false);
        }
    };
    askAll();
    CHECK(slots == 15);   // the My Sims panel's, of its three pictures
    CHECK(focusable > 100);   // of each script only the window that was asked for has given the focus up: its siblings can have it
    // the menus of the terrain brushes, the whole terrain, mayor mode's landscape, day and night, zones, transport, utilities, civic buildings,
    // emergencies, the My Sims' vehicles and the signs (in this order: the first and third are one window id, the second and fourth another, and a
    // menu that is asked for again closes)
    menus = true;
    for (const std::uint32_t opener : {0x49e95d2bu, 0x8a32dddbu, 0x8991ee08u, 0xa9ed5617u, 0x0991ee13u, 0xa994824du, 0xe991ee2fu, 0x0991ee39u, 0x6991ee42u,
                                       0xabb27a7au, 0xab9537b7u}) {
        windows.clear();
        cGZMessage click{kGZMsgCommand, gz::kBtnCmdActivated, opener, 0};
        platform::CityLockData().mode = platform::SimThreadMode::Off;   // the click itself is not looked at here (TestPlayersWork does)
        view->DoMessage(view, click);
        platform::CityLockData().mode = platform::SimThreadMode::Normal;
        CHECK(windows.size() > 4);
        askAll();
    }
    windows.clear();
    platform::CityLockData().mode = platform::SimThreadMode::Off;
    view->ShowMissionStatusPanel(0x0c1d56e4);
    platform::CityLockData().mode = platform::SimThreadMode::Normal;
    CHECK(windows.size() > 20);
    askAll();
    // whose procedures say it without a condition: a tank's dashboard and a plane's, the help of the keys, the bridge chooser
    for (const auto& [script, id] : {std::pair{0x0bec56c1u, 0x4bcb938au}, {0x4c05bd49u, 0x4bcb938au}, {0x8c1a5c9fu, 0xec1a5cbfu}, {0xebd0d36cu, 0x0c525b9eu}}) {
        windows.clear();
        cIGZWin* const opened = WindowsOfScript(game, script, view, id, mgr, windows);
        CHECK(opened && opened->QueryInterface(kGZIID_cIGZWinGen, &gen));
        static_cast<gz::cIGZWinGen*>(gen)->SetWinProc(&all);
        static_cast<gz::cIGZWinGen*>(gen)->Release();
        askAll();
        opened->Release();
    }
    platform::CityLockData().mode = platform::SimThreadMode::Off;
    view->HideMissionStatusPanel();
    CHECK(styles->Shutdown());
    styles->Release();
    CHECK(ticker->Shutdown());
    ticker->Release();
    CHECK(view->Shutdown());
    view->Release();
    host.realWindows = nullptr;
}

int main() {
    FakeHost host;
    SetView3DWinHost(&host);
    FakeMgr mgr;
    host.windowManager = &mgr;
    host.cursorWindow.window_->SetWindowManager(&mgr);
    ViewManagerWindow mainWindow(&mgr);
    mainWindow.SetArea(0, 0, 800, 600);
    mgr.mainWin = &mainWindow;
    FakeRenderer renderer;
    FakeViewInputHost inputHost;
    inputHost.manager = &mgr;
    SetViewInputHost(&inputHost);

    // ------------------------------------------------------------------ constructor
    auto* view = new cSC4View3DWin(&mgr);
    CHECK(host.onView3DCreate == 1 && host.lastView == view);
    CHECK(host.notifications.addTypes == 1 && host.notifications.lastCount == 132);
    CHECK(host.notifications.firstType == 0xa6b79602 && host.notifications.lastType == 0xabcdee11);
    CHECK(View3DWinTestAccess::Unknown1c8(*view) == 0x0100);
    CHECK(View3DWinTestAccess::ViewLevel(*view) == 1);
    CHECK(View3DWinTestAccess::ZoomMin(*view) == 0 && View3DWinTestAccess::ZoomMax(*view) == 5);
    // the catalog menus' first selection (Windows 0x007f0a70): low-density zones, a lot tool, a landscape tool
    CHECK(View3DWinTestAccess::CatalogSelected(*view, 0) == 1 && View3DWinTestAccess::CatalogSelected(*view, 2) == 7);
    CHECK(View3DWinTestAccess::CatalogSelected(*view, 16) == 0x299237bfu && View3DWinTestAccess::CatalogSelected(*view, 20) == 0x2a33e1a3u);
    CHECK(View3DWinTestAccess::CatalogSelected(*view, 24) == 0 && View3DWinTestAccess::CatalogSelected(*view, 12) == 0);
    View3DWinTestAccess::Coverage(*view) = &host.coverage;

    // ------------------------------------------------------------------ Init
    host.cheatPresent = true;
    host.lotPlop = true;
    host.cityObliterated = true;
    CHECK(view->Init());
    CHECK(host.notifications.addAll == 1);
    CHECK(host.registerTables == 1);
    CHECK(host.addTargets == 1);
    CHECK(host.registeredCheats.size() == 13);
    CHECK(host.registeredCheats[0] == kCheatGameOfLife && host.registeredCheatStrings[0] == "GOL");
    CHECK(host.registeredCheats[4] == kCheatSetRenderProperty && host.registeredCheatStrings[4] == "RenderProp");
    CHECK(host.registeredCheats[10] == kCheatLotPlop && host.registeredCheatStrings[10] == "LotPlop");
    CHECK(host.registeredCheats[12] == kCheatTollBooth && host.registeredCheatStrings[12] == "toll");
    CHECK(std::strcmp(view->GetCaption().ToChar(), "cSC4View3DWin") == 0);
    CHECK(view->GetID() == kView3DWindowId);
    CHECK(view->GetW() == 800 && view->GetH() == 600 && view->GetL() == 0 && view->GetT() == 0);
    CHECK(mgr.cursors.loadCount == 1 && mgr.cursors.lastLoaded == kView3DCursorId);
    CHECK(view->GetKeyAccelerator() == &host.accelerator);
    CHECK(host.coverage.inits == 1);
    CHECK(host.progress.refs == 1);
    CHECK(view->Init());                                       // second Init: nothing happens again
    CHECK(host.notifications.addAll == 1 && host.registerTables == 1 && host.addTargets == 1);

    // Without the lot-plop cheats only ten codes are registered.
    {
        host.registeredCheats.clear();
        host.registeredCheatStrings.clear();
        host.lotPlop = false;
        auto* bare = new cSC4View3DWin(&mgr);
        View3DWinTestAccess::Coverage(*bare) = &host.coverage;
        host.cheatPresent = false;
        CHECK(bare->Init());
        CHECK(host.registeredCheats.empty() && host.addTargets == 1);
        CHECK(bare->Shutdown());
        host.cheatPresent = true;
        host.registeredCheats.clear();
        host.registeredCheatStrings.clear();
        auto* copy = new cSC4View3DWin(&mgr);
        View3DWinTestAccess::Coverage(*copy) = &host.coverage;
        CHECK(copy->Init());
        CHECK(host.registeredCheats.size() == 10);
        CHECK(copy->Shutdown());
        delete copy;
        host.cheatPresent = true;
        host.lotPlop = true;
        delete bare;
        host.registeredCheats.clear();
        host.registeredCheatStrings.clear();
    }

    // ------------------------------------------------------------------ QueryInterface and refcount
    void* out = nullptr;
    CHECK(view->QueryInterface(1, &out) && out == static_cast<cISC4View3DWin*>(view));
    CHECK(view->QueryInterface(kGZIID_cISC4View3DWin, &out) && out == static_cast<cISC4View3DWin*>(view));
    CHECK(view->QueryInterface(kGZIID_cIGZWin, &out) && out == static_cast<cIGZWin*>(static_cast<cGZWin*>(view)));
    CHECK(view->QueryInterface(kGZIID_cIGZMessageTarget2, &out) && out == static_cast<cIGZMessageTarget2*>(view));
    CHECK(view->QueryInterface(kGZIID_cIGZWinMessageFilter, &out) && out == static_cast<cIGZWinMessageFilter*>(view));
    CHECK(!view->QueryInterface(0xe98b2f57, &out));            // refused although cGZWin answers it
    CHECK(!view->QueryInterface(0x12345678, &out));
    CHECK(view->AsIGZWin() == static_cast<cIGZWin*>(static_cast<cGZWin*>(view)));
    const std::uint32_t before = view->AddRef();
    CHECK(before == view->Release() + 1);

    CHECK(view->GetViewManager() == nullptr);
    View3DWinTestAccess::ViewManagerSource(*view) = &mainWindow;
    cIGZUnknown* manager = view->GetViewManager();
    CHECK(manager == static_cast<cIGZUnknown*>(static_cast<cGZWin*>(&mainWindow)));
    if (manager) manager->Release();
    // +0x498 is a stack window here; RemoveGUI owns it, so stop pointing at it.
    View3DWinTestAccess::ViewManagerSource(*view) = nullptr;

    // ------------------------------------------------------------------ plain accessors
    CHECK(view->GetRenderer() == nullptr);                     // set below
    CHECK(view->GetModelMaker() == nullptr);
    // The cGZWin key hooks answer false; GZOnCommand forwards to cGZWin.
    CHECK(!view->GZOnKeyDown(0x51, 0x2));
    CHECK(!view->GZOnKeyUp(0x51, 0x2));
    CHECK(!view->GZOnCommand(0x1234, 0));
    CHECK(view->GetCoverageHelper() == &host.coverage);
    CHECK(view->GetTerrainQueryEnabled() == false);
    view->DisplayTerrainPickDebugString(4, 5);
    view->SetErrorReportString("ignored");
    CHECK(view->GetLastSelectedBuilding() == 0 && view->GetLastSelectedLot() == 0);
    view->SetLastSelectedBuilding(0x11111111);
    view->SetLastSelectedLot(0x22222222);
    CHECK(view->GetLastSelectedBuilding() == 0x11111111 && view->GetLastSelectedLot() == 0x22222222);

    // The key accelerator is reference counted and only swapped when it changes.
    FakeAccelerator replacement;
    CHECK(host.accelerator.refs == 2);                         // the object's own + the view's reference
    view->SetKeyAccelerator(&replacement);
    CHECK(view->GetKeyAccelerator() == &replacement && replacement.refs == 2 && host.accelerator.refs == 1);
    view->SetKeyAccelerator(&replacement);
    CHECK(replacement.refs == 2);
    view->SetKeyAccelerator(nullptr);
    CHECK(view->GetKeyAccelerator() == nullptr && replacement.refs == 1);

    // ------------------------------------------------------------------ camera / zoom / rotation
    auto* camera = new cSC4CameraControl();
    camera->AddRef();                                          // the reference the view owns
    CHECK(camera->Init({1000.0f, 0.0f, 2000.0f}, new s3d::cS3DCamera()));
    View3DWinTestAccess::Camera(*view) = camera;
    View3DWinTestAccess::Renderer(*view) = &renderer;
    CHECK(view->GetRenderer() == &renderer);
    CHECK(camera->Zoom() == 0 && camera->Rotation() == 0);

    CHECK(view->SetZoom(3) && renderer.lastZoom == 3);
    CHECK(view->SetZoom(9) && renderer.lastZoom == 5);
    CHECK(view->SetZoom(-2) && renderer.lastZoom == 0);
    CHECK(renderer.zoomCalls == 3);

    camera->SetZoom(2.0f);
    CHECK(camera->GetVirtualZoom() == 2);
    CHECK(view->CanZoomIn() && view->CanZoomOut());
    CHECK(view->ZoomIn() && renderer.zoomIn == 1);
    CHECK(view->ZoomOut() && renderer.zoomOut == 1);
    renderer.zoomInResult = false;
    CHECK(!view->ZoomIn() && renderer.zoomIn == 2);
    View3DWinTestAccess::ZoomMax(*view) = 2;
    CHECK(!view->CanZoomIn() && !view->ZoomIn());
    View3DWinTestAccess::ZoomMin(*view) = 2;
    CHECK(!view->CanZoomOut() && !view->ZoomOut());
    View3DWinTestAccess::ZoomMin(*view) = 0;
    View3DWinTestAccess::ZoomMax(*view) = 5;

    CHECK(view->SetRotation(2) && renderer.lastRotation == 2);
    CHECK(view->RotateLeft() && renderer.lefts == 1);
    CHECK(view->RotateRight() && renderer.rights == 1);
    CHECK(view->SetZoomAndRotation(9, 3) && renderer.lastZoom == 5 && renderer.lastRotation == 3);
    CHECK(renderer.zoomAndRotation == 1);

    // SetZoomLimits: the stored max becomes the app's virtual limit when the argument is > 4, but the
    // clamp compares against the argument (quirk, 0x100781e96).
    host.virtualZoomLimit = 4;
    CHECK(view->SetZoomLimits(0, 6));
    CHECK(View3DWinTestAccess::ZoomMax(*view) == 4);
    camera->SetZoom(1.0f);
    host.virtualZoomLimit = 5;
    CHECK(view->SetZoomLimits(0, 6));
    CHECK(View3DWinTestAccess::ZoomMax(*view) == 5);
    CHECK(renderer.zoomCalls == 3);                            // nothing to change: the target is the current zoom
    CHECK(view->SetZoomLimits(3, 2));
    CHECK(renderer.lastZoom == 2);                             // raised to the min, then clamped to the max
    View3DWinTestAccess::ZoomMin(*view) = 0;
    View3DWinTestAccess::ZoomMax(*view) = 5;

    // ------------------------------------------------------------------ the sim-hidden pause
    View3DWinTestAccess::PauseSink(*view) = &host.pauseSink;
    host.pauseSink.refs = 1;
    view->DoTemporarySimHiddenPause();
    CHECK(View3DWinTestAccess::SimHidden(*view) && host.pauseSink.pauses == 1);
    view->DoTemporarySimHiddenPause();
    CHECK(host.pauseSink.pauses == 1);                         // already paused
    view->DoTemporarySimHiddenResume();
    CHECK(!View3DWinTestAccess::SimHidden(*view) && host.pauseSink.resumes == 1);
    view->DoTemporarySimHiddenResume();
    CHECK(host.pauseSink.resumes == 1);

    // ------------------------------------------------------------------ scrolling
    CHECK(view->ScrollStop());                                 // not scrolling: no-op
    CHECK(!View3DWinTestAccess::Stopping(*view));
    host.preferences[kPrefsEdgeScrollEnabled] = 0;
    View3DWinTestAccess::KeyboardScrollX(*view) = 1;           // east
    View3DWinTestAccess::ScrollSpeed(*view) = 0.2f;
    camera->SetZoom(0.0f);
    view->RecalcScrollVelocity();
    CHECK(View3DWinTestAccess::Scrolling(*view));
    CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 0.0f) < 1e-6f);
    CHECK(std::fabs(View3DWinTestAccess::ScrollSpeed(*view) - 0.2f) < 1e-6f);
    CHECK(host.gameMessages.size() == 1 && host.gameMessages[0] == kMsgViewScrollBegin);
    View3DWinTestAccess::KeyboardScrollX(*view) = -1;
    View3DWinTestAccess::KeyboardScrollY(*view) = 1;
    camera->SetZoom(0.0f);
    view->RecalcScrollVelocity();
    CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 2.3561945f) < 1e-5f);
    View3DWinTestAccess::KeyboardScrollX(*view) = 0;
    View3DWinTestAccess::KeyboardScrollY(*view) = 0;
    view->RecalcScrollVelocity();
    // The scroll stays "active" until GZPaint finishes the stop animation; RecalcScrollVelocity only
    // raises the stop speed (0x1007829..0x100781df6).
    CHECK(View3DWinTestAccess::Stopping(*view) && View3DWinTestAccess::Scrolling(*view));
    View3DWinTestAccess::KeyboardScrollX(*view) = 1;
    View3DWinTestAccess::KeyboardScrollY(*view) = 1;
    view->KillKeyboardScrolling();
    CHECK(View3DWinTestAccess::KeyboardScrollX(*view) == 0 && View3DWinTestAccess::KeyboardScrollY(*view) == 0);
    CHECK(View3DWinTestAccess::Scrolling(*view));             // still stopping
    View3DWinTestAccess::EdgeScrollX(*view) = 1;               // the preference drops both edge inputs
    View3DWinTestAccess::EdgeScrollY(*view) = 1;
    host.preferences[kPrefsEdgeScrollEnabled] = 1;
    view->RecalcScrollVelocity();
    CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && View3DWinTestAccess::EdgeScrollY(*view) == 0);
    host.preferences[kPrefsEdgeScrollEnabled] = 0;

    // ScrollStop: the stop speed comes from +0x4f0, scaled by the current speed when +0x4f4 is set.
    View3DWinTestAccess::Scrolling(*view) = true;
    View3DWinTestAccess::ScrollSpeed(*view) = 0.5f;
    View3DWinTestAccess::Stopping(*view) = false;
    CHECK(view->ScrollStop());
    CHECK(View3DWinTestAccess::Stopping(*view));
    CHECK(std::fabs(View3DWinTestAccess::ScrollStopSpeed(*view) - 1.0f) < 1e-6f);
    View3DWinTestAccess::ScrollStopScaled(*view) = true;
    View3DWinTestAccess::Stopping(*view) = false;
    CHECK(view->ScrollStop());
    CHECK(std::fabs(View3DWinTestAccess::ScrollStopSpeed(*view) - 0.5f) < 1e-6f);
    View3DWinTestAccess::ScrollStopScaled(*view) = false;
    View3DWinTestAccess::Scrolling(*view) = false;
    View3DWinTestAccess::Stopping(*view) = false;

    // SetScrolling drives DoScrollBegin / DoScrollEnd, which snapshot and restore the render properties.
    host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, true);
    host.globalProperties.SetBoolValue(kPropRenderShadows, true);
    host.globalProperties.SetBoolValue(kPropRenderDecals, true);
    host.globalProperties.SetBoolValue(kPropRenderAutomata, true);
    host.globalProperties.SetBoolValue(kPropRenderParticleEffects, true);
    host.globalProperties.SetFloatValue(kPropRenderModelThreshold, 6.0f);
    host.globalProperties.SetFloatValue(kPropRenderModelThresholdScroll, 40.0f);
    view->SetScrolling(true, 1.25f, 0.75f);
    CHECK(View3DWinTestAccess::Scrolling(*view));
    CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 1.25f) < 1e-6f);
    CHECK(host.lightingHighlights == 1);
    // The snapshot keeps the state the scroll started from; the live object gets the reduced settings.
    CHECK(View3DWinTestAccess::Snapshot(*view).BoolValue(kPropRenderShadows));
    CHECK(View3DWinTestAccess::Snapshot(*view).BoolValue(kPropRenderAutomata));
    CHECK(std::fabs(View3DWinTestAccess::Snapshot(*view).FloatValue(kPropRenderModelThreshold) - 6.0f) < 1e-6f);
    CHECK(!host.globalProperties.BoolValue(kPropRenderShadows));
    CHECK(!host.globalProperties.BoolValue(kPropRenderDecals));
    CHECK(!host.globalProperties.BoolValue(kPropRenderAutomata));
    CHECK(!host.globalProperties.BoolValue(kPropRenderParticleEffects));
    CHECK(std::fabs(host.globalProperties.FloatValue(kPropRenderModelThreshold) - 40.0f) < 1e-6f);
    view->SetScrolling(false, 0.0f, 0.0f);
    CHECK(!View3DWinTestAccess::Scrolling(*view));
    CHECK(host.lightingRestores == 1);
    CHECK(renderer.redraws == 1);
    CHECK(host.globalProperties.BoolValue(kPropRenderShadows));      // restored from the snapshot
    CHECK(std::fabs(host.globalProperties.FloatValue(kPropRenderModelThreshold) - 6.0f) < 1e-6f);
    CHECK(host.gameMessages.size() >= 2);
    CHECK(host.gameMessages.back() == kMsgViewScrollEnd);
    // With the property switched off the snapshot is skipped entirely.
    host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, false);
    host.globalProperties.SetBoolValue(kPropRenderShadows, true);
    view->SetScrolling(true, 0.0f, 0.0f);
    CHECK(host.lightingHighlights == 1 && host.globalProperties.BoolValue(kPropRenderShadows));
    view->SetScrolling(false, 0.0f, 0.0f);
    CHECK(host.lightingRestores == 1);

    // ------------------------------------------------------------------ the tool stack
    {
        ControlLog logA, logB;
        auto* controlA = new TestControl(logA);
        controlA->AddRef();                              // the caller's reference (the view AddRefs too)
        auto* controlB = new TestControl(logB);
        controlB->AddRef();
        host.server.posted.clear();
        CHECK(view->SetCurrentViewInputControl(controlA, 0));
        controlA->Release();                             // from here the stack owns it
        CHECK(view->GetCurrentViewInputControl() == controlA);
        CHECK(logA.inits == 1 && logA.activations == 1);
        CHECK(host.server.posted.size() == 1 && host.server.posted[0] == kMsgViewInputControlChanged);
        CHECK(host.server.lastVoid1 == nullptr && host.server.lastVoid2 == controlA);
        // Pushing a second tool deactivates the first one but keeps it on the stack.
        CHECK(view->SetCurrentViewInputControl(controlB, 0));
        controlB->Release();
        CHECK(view->GetCurrentViewInputControl() == controlB);
        CHECK(logA.mouseExits == 1 && logA.deactivations == 1);
        CHECK(logB.activations == 1);
        // one tool goes and the next comes under one hold of the data view, so the view changes once
        CHECK(logA.held == 2 && logB.held == 1 && gDataViewHolds == 0);
        CHECK(View3DWinTestAccess::Tools(*view).size() == 2);
        // Removing the top tool deactivates / shuts down the control twice (the view's Shutdown and the
        // FinalRelease's), tells the message server about the change and re-activates nothing.
        host.server.posted.clear();
        CHECK(view->RemoveCurrentViewInputControl(false));
        CHECK(view->GetCurrentViewInputControl() == controlA);
        CHECK(logB.deactivations == 1 && logB.shutdowns == 2);
        CHECK(View3DWinTestAccess::Tools(*view).size() == 1);
        CHECK(host.server.posted.size() == 1);
        CHECK(host.server.lastVoid1 != nullptr && host.server.lastVoid2 == controlA);
        // Removing the last tool with keepCursor leaves the cursor alone; without it the default cursor
        // is loaded again.
        mgr.cursors.loadCount = 0;
        CHECK(view->RemoveCurrentViewInputControl(true));
        CHECK(view->GetCurrentViewInputControl() == nullptr);
        CHECK(logA.deactivations == 2 && logA.shutdowns == 2);
        CHECK(mgr.cursors.loadCount == 0);
        CHECK(!view->RemoveCurrentViewInputControl(false));      // nothing left
        CHECK(!view->RemoveAllViewInputControls(false));         // returns false by design
    }
    {
        ControlLog logC;
        auto* controlC = new TestControl(logC);
        controlC->AddRef();
        CHECK(view->SetCurrentViewInputControl(controlC, 0));
        controlC->Release();
        mgr.cursors.loadCount = 0;
        CHECK(view->RemoveCurrentViewInputControl(false));
        CHECK(mgr.cursors.loadCount == 1 && mgr.cursors.lastLoaded == kView3DCursorId);
        CHECK(logC.shutdowns == 2);
    }

    {   // port (autosave): the player's save takes every tool away, as the original's; the auto save leaves those that can begin again, as they were
        ControlLog keptLog, goneLog;
        keptLog.canRestart = true;
        cRZMessage2Standard started;
        started.AddRef();
        started.SetType(0x26c63343);
        const auto choose = [&](ControlLog& log) {
            const cRZAutoRefCount<TestControl> tool(new TestControl(log));
            CHECK(view->SetCurrentViewInputControl(tool, 0));
            return static_cast<cSC4ViewInputControl*>(tool);
        };
        choose(keptLog);
        CHECK(view->DoMessage(&started) && View3DWinTestAccess::Tools(*view).empty());
        keptLog = {};
        keptLog.canRestart = true;
        cSC4ViewInputControl* const kept = choose(keptLog);
        choose(goneLog);
        const int exits = keptLog.mouseExits;
        view->SuspendViewInputControls();
        host.server.posted.clear();
        CHECK(keptLog.shutdowns == 1 && keptLog.mouseExits == exits + 1 && goneLog.shutdowns == 0);   // nothing of it is there when the save begins
        CHECK(view->DoMessage(&started) && View3DWinTestAccess::Tools(*view).empty());
        view->ResumeViewInputControls();
        view->ResumeViewInputControls();   // nothing left to resume
        CHECK((View3DWinTestAccess::Tools(*view) == std::vector<cSC4ViewInputControl*>{kept}) && keptLog.inits == 2 && keptLog.activations == 2);
        CHECK(host.server.posted.empty() || host.server.lastVoid2 != kept);   // the tool that went is told of, as ever
        CHECK(!view->RemoveAllViewInputControls(false) && keptLog.shutdowns == 3);
    }

    // Persistent tools: Init, AddRef, Activate; removal deactivates / shuts down / releases.
    {
        ControlLog logP, logQ;
        auto* persistent = new TestControl(logP);
        persistent->AddRef();
        CHECK(view->AddPersistentViewInputControl(persistent));
        persistent->Release();
        CHECK(View3DWinTestAccess::Persistent(*view).size() == 1);
        CHECK(logP.inits == 1 && logP.activations == 1);
        auto* other = new TestControl(logQ);
        CHECK(!view->RemovePersistentViewInputControl(other));    // not registered
        delete other;
        CHECK(view->RemovePersistentViewInputControl(persistent));
        CHECK(View3DWinTestAccess::Persistent(*view).empty());
        CHECK(logP.deactivations == 1 && logP.shutdowns == 2);
        auto* second = new TestControl(logP);
        second->AddRef();
        CHECK(view->AddPersistentViewInputControl(second));
        second->Release();
        CHECK(logP.inits == 2 && logP.activations == 2);
        CHECK(view->RemoveAllPersistentViewInputControls());
        CHECK(View3DWinTestAccess::Persistent(*view).empty());
        CHECK(logP.deactivations == 2 && logP.shutdowns == 4);
    }
    // A tool whose Init fails is not added at all.
    {
        ControlLog logF;
        auto* failing = new TestControl(logF);
        failing->AddRef();
        logF.initResult = false;
        CHECK(view->SetCurrentViewInputControl(failing, 0));
        CHECK(View3DWinTestAccess::Tools(*view).empty());
        CHECK(logF.inits == 1 && logF.activations == 0);
        CHECK(view->AddPersistentViewInputControl(failing));      // returns true, adds nothing
        CHECK(View3DWinTestAccess::Persistent(*view).empty());
        failing->Release();                                       // the caller's reference (FinalRelease deletes)
    }

    // GZOnCharacter: the current stack first, and a handled character skips the persistent tools.
    {
        ControlLog stackLog, persistLog;
        auto* stacked = new TestControl(stackLog);
        stacked->AddRef();
        auto* persistent = new TestControl(persistLog);
        persistent->AddRef();
        CHECK(view->AddPersistentViewInputControl(persistent));
        persistent->Release();
        CHECK(view->SetCurrentViewInputControl(stacked, 0));
        stacked->Release();
        stackLog.handleCharacter = true;
        CHECK(view->GZOnCharacter('a'));
        CHECK(stackLog.characters == 1 && persistLog.characters == 0);
        stackLog.handleCharacter = false;
        CHECK(!view->GZOnCharacter('b'));
        CHECK(stackLog.characters == 2 && persistLog.characters == 1);
        // The persistent loop is bounded by the current stack's size (quirk, 0x100782ab8): with two
        // persistent tools and one stacked tool the top persistent tool is skipped entirely.
        ControlLog lowLog;
        auto* low = new TestControl(lowLog);
        low->AddRef();
        CHECK(view->AddPersistentViewInputControl(low));
        low->Release();
        CHECK(!view->GZOnCharacter('c'));
        CHECK(persistLog.characters == 1 && lowLog.characters == 0);
        CHECK(view->RemoveAllPersistentViewInputControls());
        CHECK(!view->RemoveAllViewInputControls(true));
        CHECK(view->GetCurrentViewInputControl() == nullptr);
    }

    // ProcessKeyDown / ProcessKeyUp / GZOnMouseWheel dispatch to the tools.
    {
        ControlLog stackLog;
        auto* stacked = new TestControl(stackLog);
        stacked->AddRef();
        CHECK(view->SetCurrentViewInputControl(stacked, 0));
        stacked->Release();
        CHECK(!view->ProcessKeyDown(0x51, 0x2));
        CHECK(stackLog.keysDown == 1);
        View3DWinTestAccess::LastModifiers(*view) = 0;
        CHECK(!view->ProcessKeyUp(0x51, 0x4));
        CHECK(stackLog.keysUp == 1 && View3DWinTestAccess::LastModifiers(*view) == 0x4);
        stackLog.handleKeyDown = true;
        CHECK(view->ProcessKeyDown(0x52, 0));
        stackLog.handleKeyDown = false;
        CHECK(view->GZOnMouseWheel(10, 20, 0, 1));
        CHECK(stackLog.wheels == 1);
        // The wheel falls back to ZoomIn / ZoomOut (the camera sits at zoom 2, the limits are 0 / 5).
        camera->SetZoom(2.0f);
        const int zoomIns = renderer.zoomIn, zoomOuts = renderer.zoomOut;
        CHECK(view->GZOnMouseWheel(10, 20, 0, -1));
        CHECK(renderer.zoomOut == zoomOuts + 1);
        CHECK(view->GZOnMouseWheel(10, 20, 0, 1));
        CHECK(renderer.zoomIn == zoomIns + 1);
        // Port: where a step makes the view it is only asked for, from the newest one on and within the limits.
        using View = std::pair<int, int>;
        host.freeView = {4, 0};
        const auto asks = [&](std::uint32_t command, View wanted) { return !view->ProcessViewCommand(command) && host.freeView == wanted; };
        CHECK(view->GZOnMouseWheel(10, 20, 0, 1) && host.freeView == View(5, 0));
        CHECK(asks(0x6a935cb7, {5, 0}) && asks(0x6a935cc9, {5, 1}) && asks(0x6a935ccc, {5, 0}) && asks(0x6a935ccc, {5, 3}) && asks(0x6a935cba, {4, 3}));
        CHECK(asks(0x6a935cbd, {0, 3}) && view->GZOnMouseWheel(10, 20, 0, -1) && host.freeView == View(0, 3) && asks(0x2bcbd5f1, {5, 3}));
        CHECK(renderer.zoomIn == zoomIns + 1 && renderer.zoomOut == zoomOuts + 1);
        host.freeView.reset();
        CHECK(!view->RemoveAllViewInputControls(true));
        view->SetKeyAccelerator(nullptr);
    }

    // GZOnMouseExit: stops the edge scroll, updates the cursor text, tells the top tools.
    {
        ControlLog stackLog, persistLog;
        auto* stacked = new TestControl(stackLog);
        stacked->AddRef();
        auto* persistent = new TestControl(persistLog);
        persistent->AddRef();
        CHECK(view->AddPersistentViewInputControl(persistent));
        persistent->Release();
        CHECK(view->SetCurrentViewInputControl(stacked, 0));
        stacked->Release();
        View3DWinTestAccess::EdgeScrollX(*view) = 1;
        View3DWinTestAccess::EdgeScrollY(*view) = 1;
        View3DWinTestAccess::CursorTextX(*view) = 0;
        View3DWinTestAccess::CursorTextY(*view) = 0;
        CHECK(view->GZOnMouseExit(nullptr));
        CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && View3DWinTestAccess::EdgeScrollY(*view) == 0);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == -10000 && View3DWinTestAccess::CursorTextY(*view) == -10000);
        CHECK(stackLog.mouseExits == 1 && persistLog.mouseExits == 1);
        CHECK(view->RemoveAllPersistentViewInputControls());
        CHECK(!view->RemoveAllViewInputControls(true));
        View3DWinTestAccess::Scrolling(*view) = false;
    }

    // ------------------------------------------------------------------ picks
    {
        renderer.pickTerrainResult = true;
        float terrain[3] = {9.0f, 9.0f, 9.0f};
        CHECK(view->PickTerrain(10, 20, terrain, true));
        CHECK(renderer.terrainPicks == 1 && renderer.lastPickX == 10 && renderer.lastPickY == 20);
        CHECK(renderer.pickTerrainAlways == false && renderer.pickTerrainArg5 == true);
        CHECK(terrain[0] == 1.5f && terrain[1] == 2.5f && terrain[2] == 3.5f);
        renderer.pickTerrainResult = false;
        CHECK(!view->PickTerrain(0, 0, terrain, false));
        // No renderer: the out parameter gets two zeroed words, not three (quirk, 0x100782952).
        View3DWinTestAccess::Renderer(*view) = nullptr;
        terrain[0] = terrain[1] = terrain[2] = 9.0f;
        CHECK(!view->PickTerrain(0, 0, terrain, true));
        CHECK(terrain[0] == 0.0f && terrain[1] == 0.0f && terrain[2] == 9.0f);
        sc4::cISC4Occupant* occupantOut = reinterpret_cast<sc4::cISC4Occupant*>(0x1);
        CHECK(!view->PickOccupant(0, 0, occupantOut) && occupantOut == nullptr);
        View3DWinTestAccess::Renderer(*view) = &renderer;
        FakeOccupant occupant;
        FakeModelInstance model;
        model.owner = &occupant;
        renderer.pickResult = &model;
        CHECK(view->PickOccupant(3, 4, occupantOut));
        CHECK(occupantOut == reinterpret_cast<sc4::cISC4Occupant*>(&occupant));
        CHECK(model.releases == 1 && renderer.lastPickX == 3 && renderer.lastPickY == 4);
        // A model without an occupant answers false and is still released.
        FakeModelInstance bareModel;
        renderer.pickResult = &bareModel;
        CHECK(!view->PickOccupant(0, 0, occupantOut) && occupantOut == nullptr);
        CHECK(bareModel.releases == 1);
        renderer.pickResult = nullptr;
        renderer.pickTerrainResult = false;
    }

    // ------------------------------------------------------------------ global effect triggers
    host.server.sent.clear();
    CHECK(!view->GetGlobalEffectTriggerState(0xabc));
    view->AssertGlobalEffectTrigger(0xabc);
    CHECK(view->GetGlobalEffectTriggerState(0xabc));
    view->AssertGlobalEffectTrigger(0xabc);                       // a second holder
    CHECK(host.server.sent.size() == 1 && host.server.sent[0] == kMsgViewGlobalEffectTrigger);
    CHECK(host.server.lastData1 == 0xabc && host.server.lastData2 == 1);
    view->RetractGlobalEffectTrigger(0xabc);
    CHECK(view->GetGlobalEffectTriggerState(0xabc));               // still one holder
    view->RetractGlobalEffectTrigger(0xabc);
    CHECK(!view->GetGlobalEffectTriggerState(0xabc));
    CHECK(host.server.sent.size() == 2 && host.server.lastData2 == 0);
    view->RetractGlobalEffectTrigger(0xabc);                       // nothing to retract

    // ------------------------------------------------------------------ view filter / level information
    {
        auto* filterA = new FakeOccupant();                        // any refcounted object
        auto* filterB = new FakeOccupant();
        filterA->AddRef();
        filterB->AddRef();
        cSC4ViewFilterInformation info;
        view->GetCurrentViewFilterInfo(info);
        CHECK(info.filter == nullptr);
        info.filter = filterA;
        host.server.sent.clear();
        CHECK(view->SetCurrentViewFilterInfo(info));
        CHECK(View3DWinTestAccess::FilterInfo(*view) == filterA);
        CHECK(filterA->refs == 2);                                 // ours + the view's
        CHECK(host.server.sent.size() == 2);
        CHECK(host.server.sent[0] == kMsgViewFilterInfo && host.server.sent[1] == kMsgViewFilterInfoDone);
        cSC4ViewFilterInformation current;
        view->GetCurrentViewFilterInfo(current);
        CHECK(current.filter == filterA && filterA->refs == 3);    // the out parameter takes a reference
        if (current.filter) current.filter->Release();
        info.filter = filterB;
        CHECK(view->SetCurrentViewFilterInfo(info));
        CHECK(filterA->refs == 1 && filterB->refs == 2);
        // The level information sends the pair only when the level changes.
        host.server.sent.clear();
        cSC4ViewLevelInformation level;
        view->GetCurrentViewLevelInfo(level);
        CHECK(level.level == View3DWinTestAccess::ViewLevel(*view));
        level.level = 4;
        view->SetCurrentViewLevelInfo(level);
        CHECK(view->GetCurrentViewLevel() == 4);
        CHECK(host.server.sent.size() == 2);
        CHECK(host.server.sent[0] == kMsgViewLevelInfo && host.server.sent[1] == kMsgViewLevelInfoDone);
        host.server.sent.clear();
        view->SetCurrentViewLevel(4);                              // unchanged
        CHECK(host.server.sent.empty());
        view->SetCurrentViewLevel(2);
        CHECK(view->GetCurrentViewLevel() == 2 && host.server.sent.size() == 2);
        view->SetCurrentViewLevelInfo(level);                      // back to 4
        filterA->Release();
        filterB->Release();
        View3DWinTestAccess::FilterInfo(*view)->Release();
        View3DWinTestAccess::FilterInfo(*view) = nullptr;
        delete filterA;                                            // Release never deletes this fake
        delete filterB;
    }

    // ------------------------------------------------------------------ DoMessage(cGZMessage&)
    {
        cGZMessage message;
        // Mouse enter / exit / move refresh the 24-hour clock hover and the focus byte; the message then
        // falls through to cGZWin::DoMessage, which dispatches it again (0x100784d1e).
        View3DWinTestAccess::FocusState(*view) = 0xAA;
        message.type = kMsgViewMouseEnter;
        host.hoverUpdates = 0;
        CHECK(!view->DoMessage(message));
        CHECK(View3DWinTestAccess::FocusState(*view) == 1 && host.hoverUpdates == 1);
        message.type = kMsgViewMouseExit;
        CHECK(view->DoMessage(message));                           // GZOnMouseExit answers true
        CHECK(View3DWinTestAccess::FocusState(*view) == 0 && host.hoverUpdates == 2);
        View3DWinTestAccess::FocusState(*view) = 0x55;
        message.type = kMsgViewMouseMove;
        // The move message is dispatched to GZOnMouseMove by cGZWin::DoMessage, which now handles it.
        CHECK(view->DoMessage(message));
        CHECK(host.hoverUpdates == 3);
        CHECK(host.uiFilters == 3);

        // Focus: clears every scroll input and leaves the mouse.
        host.cityExists = true;
        View3DWinTestAccess::KeyboardScrollX(*view) = 1;
        View3DWinTestAccess::KeyboardScrollY(*view) = 1;
        View3DWinTestAccess::EdgeScrollX(*view) = 1;
        View3DWinTestAccess::EdgeScrollY(*view) = 1;
        View3DWinTestAccess::Scrolling(*view) = true;
        View3DWinTestAccess::CursorTextX(*view) = 0;
        message.type = kMsgViewFocus;
        CHECK(view->DoMessage(message));
        CHECK(View3DWinTestAccess::KeyboardScrollX(*view) == 0 && View3DWinTestAccess::KeyboardScrollY(*view) == 0);
        CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && View3DWinTestAccess::EdgeScrollY(*view) == 0);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == -10000);
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;

        // A catalog command message.
        message = cGZMessage{};
        message.type = kMsgViewCommand;
        message.param1 = kCmdViewCatalogItem;
        message.param2 = 0x6a2b245f;                             // a lot: the place-lot tool for it (InvokeCatalogItemCommand 0x10078410a)
        message.param3 = 0x5678;
        CHECK(view->DoMessage(message));
        CHECK(host.placeLots == 1 && host.lastPlaceLot == 0x5678 && host.lastFacing == -1 && host.catalogInvokes == 0);   // no facing set
        CHECK(mgr.focus == static_cast<cIGZWin*>(static_cast<cGZWin*>(view)));
        message.param2 = 0x1234;                                 // an unknown family: nothing
        CHECK(view->DoMessage(message));
        CHECK(host.placeLots == 1 && host.catalogInvokes == 0);
        // ProcessCommand (0x10078e2e0): the lot commands, the sign tool, the save and region requests.
        view->ProcessViewCommand(0x6a935dc9u);
        CHECK(host.placeLots == 2 && host.lastPlaceLot == 0x05000001u);
        view->ProcessViewCommand(0x0b980581u);
        CHECK(host.signTools == 1);
        view->ProcessViewCommand(0x6a935e37u);
        CHECK(host.saves == 1 && host.lastSaveAnnounce && host.lastSaveAlternate);
        view->ProcessViewCommand(0x6a935e39u, true);
        CHECK(host.regionRequests == 1);
        // With parameter sets, a command's parameters are the first set's (Windows 0x007f1c10): there a shortcut's numbers
        // arrive, the lot of 0xec3e82f8 (Ctrl+M in the key table). What the second set holds is not read.
        {
            cGZCommandParameterSet first, second;
            second.AppendParameter(cRZVariant(std::uint32_t{0x1111u}));
            view->ProcessCommand(0xec3e82f8u, first, second);
            CHECK(host.placeLots == 2);                          // no lot in the first set: nothing
            first.AppendParameter(cRZVariant(std::uint32_t{0x8bd88057u}));
            view->ProcessCommand(0xec3e82f8u, first, second);
            CHECK(host.placeLots == 3 && host.lastPlaceLot == 0x8bd88057u);
        }

        // The cheat-code message: the string in param2 split into a command line for ProcessCheatCode; the answer is
        // whether the view took the cheat.
        auto cheat = [&](std::uint32_t id, const char* text) {
            cRZString cheatText(text);
            message = cGZMessage{};
            message.type = kMsgViewCheatCode;
            message.param1 = id;
            message.param2 = reinterpret_cast<std::uint64_t>(static_cast<cIGZString*>(&cheatText));
            return view->DoMessage(message);
        };
        // the tool cheats are taken whether or not the host makes the tool (GOL, LotPlop, BuildingPlop, toll)
        CHECK(cheat(0x8973a69c, "GOL"));
        CHECK(cheat(0x4ac096c6, "LotPlop") && cheat(0x4ac096ca, "BuildingPlop") && cheat(0x0bfd8064, "toll"));
        CHECK(host.cheatRuns.empty());
        CHECK(cheat(0x4a82253e, "You don't deserve it"));       // the reward menus' flag lives in the host
        CHECK(host.cheatRuns.size() == 1 && host.cheatRuns[0] == 0x4a82253e);
        CHECK(!view->GetTerrainQueryEnabled());
        CHECK(cheat(0x8ab730ae, "TerrainQuery") && view->GetTerrainQueryEnabled());
        CHECK(cheat(0x8ab730ae, "terrainquery OFF") && !view->GetTerrainQueryEnabled());
        CHECK(cheat(0x8ab730ae, "TerrainQuery on") && view->GetTerrainQueryEnabled());
        CHECK(!cheat(0xca7bc5b5, "SizeOf"));                    // no factor: not taken
        CHECK(!cheat(0x88f3d4bb, "RenderProp"));                // no property name: not taken
        CHECK(!cheat(0x12345678, "nothing"));                   // not one of the view's cheats

        // The key message: param2 selects down (5) / up (6), param3 points at the key record.
        std::uint32_t keyRecord[5] = {0, 0, 0x51, 0, 0x2};
        CHECK(view->GetKeyAccelerator() == nullptr);
        message = cGZMessage{};
        message.type = kMsgViewKey;
        message.param2 = 5;
        message.param3 = reinterpret_cast<std::uint64_t>(keyRecord);
        CHECK(!view->DoMessage(message));                          // no tool, no accelerator
        View3DWinTestAccess::LastModifiers(*view) = 0;
        message.param2 = 6;                                        // key up
        CHECK(!view->DoMessage(message));
        CHECK(View3DWinTestAccess::LastModifiers(*view) == 0x2);
        // With an accelerator the command is dispatched and the message is handled.
        view->SetKeyAccelerator(&host.accelerator);
        host.accelerator.found = true;
        host.accelerator.tests = 0;
        message.param2 = 5;                                        // key down
        host.acceleratorCommands = 0;
        CHECK(view->DoMessage(message));
        CHECK(host.accelerator.tests == 1);
        CHECK(host.accelerator.lastKey == 0x51);
        CHECK(host.accelerator.lastModifiers == 0x2u);
        CHECK(host.accelerator.lastDown);
        CHECK(host.acceleratorCommands == 1);
        CHECK(host.lastAcceleratorCommand == 0x4242);            // with the accelerator's three parameters
        CHECK(host.lastAcceleratorParams[0] == 7 && host.lastAcceleratorParams[1] == 8 && host.lastAcceleratorParams[2] == 9);
        host.accelerator.found = false;
        CHECK(!view->DoMessage(message));
        // Sub-type 4 is not a key the view takes (i386 0x0052b718): no accelerator test, the window answers.
        host.accelerator.found = true;
        host.accelerator.tests = 0;
        message.param2 = 4;
        view->DoMessage(message);
        CHECK(host.accelerator.tests == 0);
        host.accelerator.found = false;
        view->SetKeyAccelerator(nullptr);

        // Advice links and the HTML link message.
        // (No mayor-mode button in this view: HandleAdviceLinkMessage does nothing; the AddGUI view below has one.)
        message = cGZMessage{};
        for (std::uint32_t type : {kMsgViewAdviceLink, kMsgViewAdviceLink2, kMsgViewAdviceLink3}) {
            message.type = type;
            view->DoMessage(message);
        }
        host.urlHandles = 0;
        host.urlResult = false;
        cRZString linkText("GOL");
        message = cGZMessage{};
        message.type = kMsgViewHtmlLink;
        message.param2 = reinterpret_cast<std::uint64_t>(static_cast<cIGZString*>(&linkText));
        CHECK(view->DoMessage(message));                           // DoURL returned false -> handled
        CHECK(host.urlHandles == 1);
        host.urlResult = true;
        CHECK(!view->DoMessage(message));                          // DoURL returned true -> not handled (quirk)

        // An unhandled type falls through to cGZWin::DoMessage.
        message = cGZMessage{};
        message.type = 0x7777;
        CHECK(!view->DoMessage(message));
        host.cityExists = false;
    }

    // ------------------------------------------------------------------ GZPaint
    {
        View3DWinTestAccess::PaintEnabled(*view) = true;
        View3DWinTestAccess::FrameTimeThreshold(*view) = 0.0f;      // run the frame block every time
        View3DWinTestAccess::Scrolling(*view) = false;
        host.frameMarkers = 0;
        renderer.draws = 0;
        CHECK(view->GZPaint());
        CHECK(host.frameMarkers == 1 && host.lastFrameMarker == host.frameCounter);
        CHECK(renderer.draws == 1 && renderer.drawContextMarker == host.frameCounter);
        // no animation tick while a city loads, and ticks again once it is up
        View3DWinTestAccess::CityLoading(*view) = true;
        CHECK(view->GZPaint() && host.lastFrameMarker == 0 && renderer.draws == 2);
        View3DWinTestAccess::CityLoading(*view) = false;   // DoPostCityInit does it, see below
        CHECK(view->GZPaint() && host.lastFrameMarker == host.frameCounter);
        renderer.draws = 1;
        // The frame only resumes the simulation once the hidden timeout has passed (2 s by default, so
        // the pause started above survives this frame).
        View3DWinTestAccess::SimHidden(*view) = false;
        view->DoTemporarySimHiddenPause();
        CHECK(View3DWinTestAccess::SimHidden(*view));
        CHECK(view->GZPaint());
        CHECK(View3DWinTestAccess::SimHidden(*view));
        // port: held after a jump, also a paint without the city ends the hold, when the time is over
        const int resumes = host.pauseSink.resumes;
        host.withoutCity = true;
        g_ticks += 1900;   // the timers' clock here
        CHECK(view->GZPaint() && View3DWinTestAccess::SimHidden(*view));
        g_ticks += 200;
        CHECK(view->GZPaint());
        CHECK(!View3DWinTestAccess::SimHidden(*view) && host.pauseSink.resumes == resumes + 1);
        host.withoutCity = false;
        // A deferred message is drained only when popups are safe.
        auto* deferred = new cRZMessage2Standard();
        deferred->SetType(0x5150);
        View3DWinTestAccess::Deferred(*view).push_back(cRZAutoRefCount<cIGZMessage2>(deferred));
        host.popupSafe = false;
        host.server.posted.clear();
        CHECK(view->GZPaint() && host.server.posted.empty());
        CHECK(View3DWinTestAccess::Deferred(*view).size() == 1);
        host.popupSafe = true;
        host.popupEnabled = true;
        CHECK(view->GZPaint());
        CHECK(View3DWinTestAccess::Deferred(*view).empty());
        CHECK(host.server.posted.size() == 1 && host.server.posted[0] == 0x5150);
        host.popupSafe = false;
        host.popupEnabled = false;
        // The budget failure (0xaa5cf1e3, i386 0x0051d6d8): with popups safe the game-over dialog runs and the city goes back to the
        // region without the save question; while popups are unsafe the message waits in the deferred list.
        {
            auto* failed = new cRZMessage2Standard();
            failed->AddRef();
            failed->SetType(0xaa5cf1e3);
            const int requests = host.regionRequests;
            host.popupSafe = true;
            CHECK(view->DoMessage(static_cast<cIGZMessage2*>(failed)));
            CHECK(host.regionRequests == requests + 1 && !host.lastRegionAsk);
            host.popupSafe = false;
            CHECK(view->DoMessage(static_cast<cIGZMessage2*>(failed)));
            CHECK(host.regionRequests == requests + 1);
            CHECK(View3DWinTestAccess::Deferred(*view).size() == 1);
            View3DWinTestAccess::Deferred(*view).clear();
            {
                cRZMessage2Standard figure;   // port: the toolbar's figures need no city
                for (std::uint32_t type : {0x0772fad4u, 0x08dac3e7u, 0x08dac3e8u, 0x44778231u, 0x44778233u, 0x66956814u, 0x66956816u, 0x4a7fb7e9u, 0xaa7fb7e0u, 0x4a7fb7e2u}) {
                    figure.SetType(type);
                    CHECK(view->Needs(&figure) == platform::ListenerNeeds::Need::Free);
                }
            }
            failed->Release();
        }
        // A scrolling frame moves the camera by the angle / speed and consumes the stop speed.
        View3DWinTestAccess::Scrolling(*view) = true;
        View3DWinTestAccess::Stopping(*view) = true;
        View3DWinTestAccess::ScrollSpeed(*view) = 0.5f;
        View3DWinTestAccess::ScrollStopSpeed(*view) = 0.25f;
        View3DWinTestAccess::ScrollAngle(*view) = 0.0f;
        host.gameMessages.clear();
        const int draws = renderer.draws;
        CHECK(view->GZPaint());
        CHECK(renderer.draws == draws + 1);
        CHECK(std::fabs(View3DWinTestAccess::ScrollSpeed(*view) - 0.25f) < 1e-6f);
        CHECK(View3DWinTestAccess::Scrolling(*view));               // not finished yet
        CHECK(view->GZPaint());
        CHECK(!View3DWinTestAccess::Scrolling(*view));              // the stop speed caught up
        CHECK(host.gameMessages.size() == 1 && host.gameMessages[0] == kMsgViewScrollEnd);
        // Port: what a paint changes in the city waits for its owner: here the render properties and the light
        // at the scroll's end. The view's own part is done at once: the mod "moderncamera" going off (back to a shipped zoom level).
        host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, true);
        View3DWinTestAccess::Scrolling(*view) = true;
        const float shippedPitch = camera->PitchAngle();
        moderncamera::SetOn(true);
        moderncamera::AddPitch(shippedPitch, 0.2f);
        camera->UpdateCameraPosition(kCameraUpdateCitySize);
        CHECK(std::fabs(camera->PitchAngle() - shippedPitch) > 0.1f);
        host.holdCityWork = true;
        const int restores = host.lightingRestores, zooms = renderer.zoomCalls;
        CHECK(view->GZPaint());
        CHECK(!View3DWinTestAccess::Scrolling(*view) && !moderncamera::On() && renderer.zoomCalls == zooms + 1);
        CHECK(host.lightingRestores == restores && host.cityWork.size() == 1);
        host.holdCityWork = false;
        for (auto& call : host.cityWork) call();
        CHECK(host.lightingRestores == restores + 1);
        CHECK(view->GZPaint() && camera->PitchAngle() == shippedPitch);   // no zoom changed: the next paint settles the shipped view
        host.globalProperties.SetBoolValue(kPropNoPartialBackingStoreCopies, false);
        // Port: a paint without the city scrolls the drawing's own view by the time that has passed, and pauses as one with it does: once.
        const cS3DVector3 stands = camera->ViewTarget();
        view->DoTemporarySimHiddenResume();
        host.withoutCity = host.freeScroll = host.holdCityWork = true;
        g_ticks += 400;
        CHECK(view->GZPaint() && host.freeScrolls.empty());
        view->SetScrolling(true, 0.0f, 2.0f);
        const int pauses = host.pauseSink.pauses;
        g_ticks += 20;
        CHECK(view->GZPaint());
        CHECK(host.freeScrolls.size() == 1 && std::fabs(host.freeScrolls[0] - 1.0f) < 0.1f);   // a scroll starts with its own frame's time
        host.freeScrolls.clear();
        g_ticks += 100;
        CHECK(view->GZPaint() && host.freeScrolls.size() == 1 && std::fabs(host.freeScrolls[0] - 5.0f) < 0.1f && camera->ViewTarget().x == stands.x);
        CHECK(View3DWinTestAccess::SimHidden(*view) && host.pauseSink.pauses == pauses + 1);
        g_ticks += 1900;
        CHECK(view->GZPaint() && host.pauseSink.pauses == pauses + 1);
        g_ticks += 1900;
        host.freeScroll = false;   // the view cannot be moved now: it stays, and the scroll waits
        CHECK(view->GZPaint() && host.freeScrolls.size() == 2 && View3DWinTestAccess::Scrolling(*view) && View3DWinTestAccess::SimHidden(*view));
        View3DWinTestAccess::Scrolling(*view) = false;
        CHECK(view->GZPaint());
        // The Mods window: a paint without the city asks the next step for the switch, in every paint until it is done.
        host.modernCamera = true;
        CHECK(view->GZPaint() && host.freeCameras.empty() && !moderncamera::On());   // no step can make a view yet
        host.freeView = {2, 0};
        CHECK(view->GZPaint() && host.freeCameras.size() == 1 && host.freeCameras[0].on == true && !moderncamera::On());
        host.freeView.reset();
        moderncamera::SetOn(true);
        view->ModernCameraZoom(1.0f);
        CHECK(view->GZPaint() && host.freeCameras.size() == 1);
        host.freeView = {2, 0};
        CHECK(view->GZPaint() && view->GZPaint() && host.freeCameras.size() == 2 && host.freeCameras[1].settle && !host.freeCameras[1].on);
        host.freeView.reset();
        host.freeCameras.clear();
        moderncamera::SetOn(false);
        host.withoutCity = host.holdCityWork = false;
        CHECK(view->GZPaint() && moderncamera::On());
        host.modernCamera = false;
        CHECK(view->GZPaint() && !moderncamera::On());
        View3DWinTestAccess::Stopping(*view) = false;
        View3DWinTestAccess::PaintEnabled(*view) = false;
        View3DWinTestAccess::SimHidden(*view) = false;              // do not carry it into Shutdown
    }

    // ------------------------------------------------------------------ the mouse handlers
    {
        ControlLog stackLog, persistLog;
        auto* stacked = new TestControl(stackLog);
        stacked->AddRef();
        auto* persistent = new TestControl(persistLog);
        persistent->AddRef();
        CHECK(view->AddPersistentViewInputControl(persistent));
        persistent->Release();
        CHECK(view->SetCurrentViewInputControl(stacked, 0));
        stacked->Release();

        TestPick(*view, mgr, host);
        TestToolsOnSimThread(*view, mgr, host, stackLog);
        stacked = new TestControl(stackLog);   // that emptied the stack
        stacked->AddRef();
        CHECK(view->SetCurrentViewInputControl(stacked, 0));
        stacked->Release();
        stackLog = {};
        persistLog = {};

        // The router (SL::spCity vslot 0x290) sees every button first; while it is active and refuses the
        // point the view consumes the event and the tools never see it.
        host.router.active = true;
        host.router.handled = false;
        host.router.calls = 0;
        CHECK(view->GZOnMouseDownL(10, 20, 0x5));
        CHECK(host.router.calls == 1 && host.router.lastFlags == -1);
        CHECK(persistLog.downL == 0 && stackLog.downL == 0);
        CHECK(View3DWinTestAccess::LastModifiers(*view) == 0x5);
        // When the router handles it the persistent tools come first, then the stack.
        host.router.handled = true;
        CHECK(view->GZOnMouseDownL(10, 20, 0x6));
        CHECK(persistLog.downL == 1 && stackLog.downL == 1);
        CHECK(View3DWinTestAccess::LastModifiers(*view) == 0x6);
        // The router rewrites the point in place and the tools get the rewritten one.
        host.router.mapX = 77;
        host.router.mapY = 88;
        CHECK(view->GZOnMouseDownL(1, 2, 0));
        CHECK(persistLog.downL == 2 && stackLog.downL == 2);
        host.router.mapX = host.router.mapY = 0;
        // The bottom stacked tool's answer is not looked at (quirk), but it is still called.
        stackLog.handleDownL = true;
        CHECK(view->GZOnMouseDownL(3, 4, 0));
        CHECK(stackLog.downL == 3);
        stackLog.handleDownL = false;

        // GZOnMouseDownR takes the capture, stores the button position and pushes the city-scroll tool.
        ControlLog scrollLog;
        auto* scrollTool = new TestControl(scrollLog);
        host.toolToCreate = scrollTool;
        host.cityScrollSets = 0;
        mgr.capture = nullptr;
        CHECK(view->GZOnMouseDownR(30, 40, 0x2));
        CHECK(persistLog.downR == 1 && stackLog.downR == 1);
        CHECK(mgr.capture == static_cast<cIGZWin*>(static_cast<cGZWin*>(view)));
        CHECK(host.cityScrollSets == 1 && host.lastScrollX == 30 && host.lastScrollY == 40);
        CHECK(View3DWinTestAccess::MouseDownX(*view) == 30 && View3DWinTestAccess::MouseDownY(*view) == 40);
        CHECK(!View3DWinTestAccess::DraggedPastDeadZone(*view));
        CHECK(view->GetCurrentViewInputControl() == scrollTool);
        CHECK(scrollLog.inits == 1);
        host.toolToCreate = nullptr;

        // GZOnMouseUpL recalculates the scroll while the current, non-self-scrolling tool holds the capture.
        host.preferences[kPrefsEdgeScrollEnabled] = 0;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;
        View3DWinTestAccess::KeyboardScrollX(*view) = 1;
        CHECK(view->GZOnMouseUpL(5, 6, 0));
        CHECK(scrollLog.upL == 1 && persistLog.upL == 1 && stackLog.upL == 1);
        CHECK(View3DWinTestAccess::Scrolling(*view));           // the capture + RecalcScrollVelocity ran
        View3DWinTestAccess::KeyboardScrollX(*view) = 0;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;

        // GZOnMouseUpR: the picked model's world-bounds centre becomes the camera target, and both terrain
        // heights are queried and discarded (quirk, 0x100783561 / 0x100783574).
        View3DWinTestAccess::DraggedPastDeadZone(*view) = false;
        FakeModelInstance model;
        model.bounds.min[0] = 0.0f; model.bounds.min[1] = 2.0f; model.bounds.min[2] = 4.0f;
        model.bounds.max[0] = 10.0f; model.bounds.max[1] = 6.0f; model.bounds.max[2] = 20.0f;
        renderer.pickResult = &model;
        host.terrain.heights = host.terrain.heightsAt = 0;
        CHECK(view->GZOnMouseUpR(50, 60, 0));
        CHECK(model.worldBounds == 1 && model.releases == 1);
        CHECK(host.terrain.heights == 1 && host.terrain.heightsAt == 1);
        CHECK(camera->ViewTarget().x == 5.0f && camera->ViewTarget().y == 4.0f &&
              camera->ViewTarget().z == 12.0f);
        CHECK(persistLog.upR == 1 && scrollLog.upR == 1);
        CHECK(mgr.capture == nullptr);                          // released
        // Without a model the terrain pick answers the target and the height queries are skipped.
        renderer.pickResult = nullptr;
        renderer.pickTerrainResult = true;
        host.terrain.heights = host.terrain.heightsAt = 0;
        CHECK(view->GZOnMouseUpR(1, 2, 0));
        CHECK(host.terrain.heights == 0 && host.terrain.heightsAt == 0);
        CHECK(camera->ViewTarget().x == 1.5f && camera->ViewTarget().y == 2.5f);
        renderer.pickTerrainResult = false;
        // Past the dead zone the camera is left alone (but the tools still see the release).
        View3DWinTestAccess::DraggedPastDeadZone(*view) = true;
        camera->SetViewTargetPosition({0.0f, 0.0f, 0.0f});
        CHECK(view->GZOnMouseUpR(9, 9, 0));
        CHECK(camera->ViewTarget().x == 0.0f && camera->ViewTarget().y == 0.0f);
        View3DWinTestAccess::DraggedPastDeadZone(*view) = false;
        // Port: on a picture whose view the city has left, neither the click nor the command centres on what is elsewhere by now. The capture
        // goes and the tools hear of the release all the same.
        renderer.pickTerrainResult = true;
        host.showsCityView = false;
        mgr.capture = view->AsIGZWin();
        const int ups = persistLog.upR;
        CHECK(view->GZOnMouseUpR(1, 2, 0) && mgr.capture == nullptr && persistLog.upR == ups + 1 && camera->ViewTarget().x == 0.0f);
        CHECK(!view->ProcessViewCommand(0x6a935ce5, false) && camera->ViewTarget().x == 0.0f);
        host.showsCityView = true;
        CHECK(!view->ProcessViewCommand(0x6a935ce5, false) && camera->ViewTarget().x == 1.5f);
        renderer.pickTerrainResult = false;

        // GZOnMouseMove: dead zone, cursor text and the edge-scroll inputs. RecalcScrollVelocity clears the
        // two edge inputs when the preference at 0xf09 is set, so the direction is observed on the scroll.
        host.preferences[kPrefsEdgeScrollEnabled] = 1;
        host.router.active = true;
        host.router.handled = true;
        host.router.allowEdgeScroll = true;
        View3DWinTestAccess::MouseDownX(*view) = 400;
        View3DWinTestAccess::MouseDownY(*view) = 300;
        View3DWinTestAccess::DraggedPastDeadZone(*view) = false;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;
        camera->SetZoom(0.0f);
        CHECK(view->GZOnMouseMove(400, 300, 0));
        CHECK(!View3DWinTestAccess::DraggedPastDeadZone(*view));
        CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && View3DWinTestAccess::EdgeScrollY(*view) == 0);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == 400 && View3DWinTestAccess::CursorTextY(*view) == 300);
        CHECK(view->GZOnMouseMove(799, 300, 0));               // right edge -> east
        CHECK(View3DWinTestAccess::Scrolling(*view));
        CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 0.0f) < 1e-6f);
        View3DWinTestAccess::Scrolling(*view) = false;
        CHECK(view->GZOnMouseMove(0, 300, 0));                 // left edge -> west (pi)
        CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 3.14159274f) < 1e-5f);
        View3DWinTestAccess::Scrolling(*view) = false;
        CHECK(view->GZOnMouseMove(400, 599, 0));               // bottom edge -> 90 degrees
        CHECK(std::fabs(View3DWinTestAccess::ScrollAngle(*view) - 1.57079637f) < 1e-5f);
        CHECK(View3DWinTestAccess::DraggedPastDeadZone(*view));   // 299 pixels on one axis
        // With the preference off the edge inputs are cleared and nothing scrolls.
        host.preferences[kPrefsEdgeScrollEnabled] = 0;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;
        CHECK(view->GZOnMouseMove(799, 599, 0));
        CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && View3DWinTestAccess::EdgeScrollY(*view) == 0);
        // A self-scrolling current tool leaves the edge inputs alone when the graphics system allows it.
        ControlLog selfLog;
        selfLog.selfScrolling = true;
        auto* selfTool = new TestControl(selfLog);
        selfTool->AddRef();
        CHECK(view->SetCurrentViewInputControl(selfTool, 0));
        selfTool->Release();
        host.preferences[kPrefsEdgeScrollEnabled] = 1;
        host.gsSelfScroll = false;
        View3DWinTestAccess::EdgeScrollX(*view) = 0;
        View3DWinTestAccess::EdgeScrollY(*view) = 0;
        View3DWinTestAccess::Scrolling(*view) = false;
        CHECK(view->GZOnMouseMove(10, 10, 0));                 // both inputs already 0: returns early
        CHECK(!View3DWinTestAccess::Scrolling(*view));
        View3DWinTestAccess::EdgeScrollX(*view) = 1;
        View3DWinTestAccess::Scrolling(*view) = false;
        CHECK(view->GZOnMouseMove(10, 10, 0));                 // the edge input is cleared, then the velocity recomputed
        CHECK(View3DWinTestAccess::EdgeScrollX(*view) == 0 && !View3DWinTestAccess::Scrolling(*view));   // (i386 0x005297fe)
        host.gsSelfScroll = true;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;
        View3DWinTestAccess::EdgeScrollX(*view) = 0;
        CHECK(view->GZOnMouseMove(10, 10, 0));                 // the graphics system paused the scrolling
        CHECK(!View3DWinTestAccess::Scrolling(*view));
        host.gsSelfScroll = false;
        host.preferences[kPrefsEdgeScrollEnabled] = 0;
        View3DWinTestAccess::Scrolling(*view) = false;
        View3DWinTestAccess::Stopping(*view) = false;

        CHECK(view->RemoveAllPersistentViewInputControls());
        CHECK(!view->RemoveAllViewInputControls(true));
        host.router.active = false;
        host.router.handled = true;
    }

    // ------------------------------------------------------------------ cursor text
    {
        FakeCalloutBox& box = host.cursorWindow;
        box.window_->HideWindow();
        box.window_->shows = box.window_->hides = box.window_->invalidates = 0;
        box.positions = 0;
        box.line1Sets = box.line2Sets = box.iconSets = 0;
        View3DWinTestAccess::CursorTextBox(*view) = &box;
        View3DWinTestAccess::CursorTextIcon(*view) = reinterpret_cast<cIGZBuffer*>(0xabc);
        View3DWinTestAccess::CursorText(*view).clear();
        cRZString lineA("A"), lineB("B"), lineC("C"), lineD("D");

        view->SetCursorText(1, 10, &lineA, &lineB, 1);
        CHECK(View3DWinTestAccess::CursorText(*view).size() == 1);
        CHECK(box.line1 == "A" && box.line2 == "B");
        CHECK(box.icon == reinterpret_cast<cIGZBuffer*>(0xabc));
        CHECK(box.window_->IsVisible() && box.window_->shows == 1);
        CHECK(box.positions == 1 && box.point.x == 0 && box.point.y == 0);
        // A second entry is inserted in front of the last node (orders 20 then 10): the window still shows
        // the *last* node, which is entry 1.
        view->SetCursorText(2, 20, &lineC, &lineD, 0);
        CHECK(View3DWinTestAccess::CursorText(*view).size() == 2);
        CHECK(View3DWinTestAccess::CursorText(*view).front().key == 2);
        CHECK(box.line1 == "A" && box.line2 == "B");
        CHECK(box.icon == reinterpret_cast<cIGZBuffer*>(0xabc));   // still the last node
        // Order 5 is smaller than every stored order, so the original appends it at the end.
        view->SetCursorText(3, 5, &lineC, &lineD, 0);
        CHECK(View3DWinTestAccess::CursorText(*view).back().key == 3);
        CHECK(box.line1 == "C" && box.line2 == "D");
        // Order 40 lands in front of the first node (from the back) whose order is <= 40.
        view->SetCursorText(4, 40, &lineA, &lineB, 0);
        CHECK(View3DWinTestAccess::CursorText(*view).size() == 4);
        CHECK(View3DWinTestAccess::CursorText(*view).back().key == 3);
        // Updating an entry: a missing second line erases the *first* line (quirk, 0x10079144a).
        view->SetCursorText(2, 20, &lineC, nullptr, 0);
        {
            CursorTextInfo& info = View3DWinTestAccess::CursorText(*view).front();
            CHECK(info.key == 2 && info.line1.Strlen() == 0);
            CHECK(std::strcmp(info.line2.ToChar(), "D") == 0);
        }
        // Both strings empty: ClearCursorText runs (it calls CursorTextChanged) and SetCursorText calls it
        // once more, so the box sees two updates (quirk, 0x1007913c6).
        box.line1Sets = 0;
        view->SetCursorText(2, 20, nullptr, nullptr, 0);
        CHECK(box.line1Sets == 2);
        CHECK(View3DWinTestAccess::CursorText(*view).size() == 3);
        CHECK(View3DWinTestAccess::CursorText(*view).front().key != 2);
        // ClearCursorText walks the list from the back and erases the first match.
        view->ClearCursorText(4);
        CHECK(View3DWinTestAccess::CursorText(*view).size() == 2);
        view->ClearCursorText(1);
        view->ClearCursorText(3);
        CHECK(View3DWinTestAccess::CursorText(*view).empty());
        box.window_->hides = box.window_->invalidates = 0;
        view->ClearCursorText(0x99);                            // no entry: only the empty-list update
        CHECK(box.window_->hides == 1 && box.window_->invalidates == 1);

        // UpdateCursorTextPositions only moves the box while it is visible, then updates the cost indicator
        // with a zero delta.
        box.window_->HideWindow();
        box.positions = 0;
        view->UpdateCursorTextPositions(12, 34);
        CHECK(box.positions == 0);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == 12 && View3DWinTestAccess::CursorTextY(*view) == 34);
        box.window_->ShowWindow();
        view->UpdateCursorTextPositions(56, 78);
        CHECK(box.positions == 1 && box.point.x == 56 && box.point.y == 78);
        View3DWinTestAccess::CursorTextBox(*view) = nullptr;
        View3DWinTestAccess::CursorTextIcon(*view) = nullptr;
    }

    // ------------------------------------------------------------------ panels and the progress screen
    {
        // HideMissionStatusPanel ChildDeletes the panel and drops its reference.
        auto* mission = new cGZWin(&mgr);
        mission->AddRef();
        View3DWinTestAccess::MissionPanel(*view) = mission;
        view->HideMissionStatusPanel();
        CHECK(View3DWinTestAccess::MissionPanel(*view) == nullptr);
        view->HideMissionStatusPanel();                         // nothing left
        // ShowMissionStatusPanel (i386 0x00528864): the panel 0x10000006 from script group 0x96a006b0 / the given instance,
        // 8 from the view's top right, details hidden, the summary fitted to its hidden progress line; with no active
        // situation the "no mission" text. UpdateMissionStatusPanel: the countdown, red in the last minute, blinking (red on
        // odd seconds) from 20 s down. UpdateMissionProgress: the condition and progress captions, the summary fitted to the line.
        {
            auto* panelWin = new cGZWin(&mgr); panelWin->SetID(0x10000006u); panelWin->SetArea(0, 0, 212, 325);
            auto* timer = new FakeTextControl(&mgr); timer->SetID(0x4c081a8eu); panelWin->ChildAdd(timer);
            auto* condition = new cGZWin(&mgr); condition->SetID(0x8c087e51u); panelWin->ChildAdd(condition);
            auto* details = new cGZWin(&mgr); details->SetID(0xcc1a6983u); panelWin->ChildAdd(details);
            auto* summary = new cGZWin(&mgr); summary->SetID(0x10000005u); summary->SetArea(12, 0, 212, 300); panelWin->ChildAdd(summary);
            auto* progressBox = new cGZWin(&mgr); progressBox->SetID(0x0c3cb614u); progressBox->SetArea(13, 228, 187, 314); summary->ChildAdd(progressBox);
            auto* progressLine = new cGZWin(&mgr); progressLine->SetID(0x6c3cb626u); progressBox->ChildAdd(progressLine);
            host.scriptWindows[0x10000006u] = panelWin;
            host.scriptRequests.clear();
            host.missionManager = true;
            host.missionState = {};
            view->ShowMissionStatusPanel(0);                                    // no panel id: nothing
            CHECK(View3DWinTestAccess::MissionPanel(*view) == nullptr && host.scriptRequests.empty());
            view->ShowMissionStatusPanel(0x1234u);
            CHECK(View3DWinTestAccess::MissionPanel(*view) == panelWin);
            CHECK(host.scriptRequests.size() == 1 && host.scriptRequests[0].first.group == 0x96a006b0u &&
                  host.scriptRequests[0].first.instance == 0x1234u && host.scriptRequests[0].second == 0x10000006u);
            CHECK(panelWin->GetL() == 800 - 212 - 8 && panelWin->GetT() == 8);
            CHECK(!details->IsVisible());
            CHECK(summary->GetH() == 228 + 8 && !progressBox->IsVisible());
            CHECK(std::strcmp(condition->GetCaption().ToChar(), "Show panel") == 0);       // the "no mission" string
            CHECK(timer->caption == "");
            view->ShowMissionStatusPanel(0x1234u);                              // already shown: no second request
            CHECK(host.scriptRequests.size() == 1);
            // The countdown: hours dropped, red under a minute, blinking from 20 s down.
            host.missionState.active = true;
            host.missionState.timeLimitSeconds = 300.0f;
            host.missionState.timeRemainingSeconds = 3725.9f;                  // 1:02:05 -> "02:05"
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "02:05" && timer->colors[0] == 0xffffffffu);
            host.missionState.timeRemainingSeconds = 60.0f;                    // a full minute: default
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "01:00" && timer->colors[0] == 0xffffffffu);
            host.missionState.timeRemainingSeconds = 42.5f;                    // under a minute, above 20: red
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "00:42" && timer->colors[0] == 0xffff0000u);
            host.missionState.timeRemainingSeconds = 20.0f;                    // 20 and below, even: default
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "00:20" && timer->colors[0] == 0xffffffffu);
            host.missionState.timeRemainingSeconds = 19.0f;                    // odd: red
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "00:19" && timer->colors[0] == 0xffff0000u);
            host.missionState.timeRemainingSeconds = -3.0f;                    // past zero: "00:00"; -3 is odd: red
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "00:00" && timer->colors[0] == 0xffff0000u);
            host.missionState.timeLimitSeconds = 0.0f;                         // no limit: empty, default colour
            view->UpdateMissionStatusPanel();
            CHECK(timer->caption == "" && timer->colors[0] == 0xffffffffu);
            CHECK(host.missionTexts == 0);                                     // port: none of that asks the city for its texts
            // The progress: condition + the current target's line; the summary ends 8 below the shown line.
            host.missionState.hasCondition = true;
            host.missionState.condition.AssignFromCString("Reach Target");
            host.missionState.progress.AssignFromCString("Target 1 of 3");
            cRZString dummy;
            view->UpdateMissionProgress(&dummy, 0);                             // state 0: captions kept, line hidden
            CHECK(std::strcmp(condition->GetCaption().ToChar(), "Show panel") == 0 && !progressBox->IsVisible());
            view->UpdateMissionProgress(&dummy, 1);
            CHECK(std::strcmp(condition->GetCaption().ToChar(), "Reach Target") == 0);
            CHECK(std::strcmp(progressLine->GetCaption().ToChar(), "Target 1 of 3") == 0);
            CHECK(progressBox->IsVisible() && summary->GetH() == 314 + 8);
            host.missionState.progress.AssignFromCString("");                  // an empty line: hidden again
            view->UpdateMissionProgress(&dummy, 1);
            CHECK(!progressBox->IsVisible() && summary->GetH() == 228 + 8);
            host.missionManager = false;                                        // no manager: nothing changes
            host.missionState.progress.AssignFromCString("Target 2 of 3");
            view->UpdateMissionProgress(&dummy, 1);
            CHECK(!progressBox->IsVisible());
            view->HideMissionStatusPanel();
            CHECK(View3DWinTestAccess::MissionPanel(*view) == nullptr);
            host.scriptWindows.erase(0x10000006u);
        }
        // CloseSecondaryMenu hides, ChildDeletes and releases the menu window and clears its state word.
        auto* menu = new cGZWin(&mgr);
        menu->AddRef();
        menu->SetArea(0, 0, 10, 10);
        View3DWinTestAccess::SecondaryMenu(*view) = menu;
        View3DWinTestAccess::SecondaryMenuState(*view) = 7;
        view->CloseSecondaryMenu();
        CHECK(View3DWinTestAccess::SecondaryMenu(*view) == nullptr);
        CHECK(View3DWinTestAccess::SecondaryMenuState(*view) == 0);
        view->CloseSecondaryMenu();
        // CreateProgressScreen stores one reference and calls Init; UpdateProgressMessage captions id 1
        // with the empty string the original passes.
        host.progress.refs = 0;
        host.progressInits = 0;
        host.progressCaptions = 0;
        View3DWinTestAccess::ProgressScreen(*view) = nullptr;
        view->CreateProgressScreen(true);
        CHECK(View3DWinTestAccess::ProgressScreen(*view) == &host.progress);
        CHECK(host.progress.refs == 1 && host.progressInits == 1);
        view->UpdateProgressMessage();
        CHECK(host.progressCaptions == 1 && host.lastCaptionId == 1 && host.lastCaption.empty());
        View3DWinTestAccess::ProgressScreen(*view) = nullptr;
        host.progress.refs = 0;
        view->UpdateProgressMessage();                          // no screen: no call
        CHECK(host.progressCaptions == 1);
        view->CreateProgressScreen(false);                      // the screen Shutdown will tear down
        CHECK(View3DWinTestAccess::ProgressScreen(*view) == &host.progress && host.progress.refs == 1);
    }

    // ------------------------------------------------------------------ the animation recorder
    {
        FakeAnimationRecorder recorder(&mgr);
        host.recorder = &recorder;
        host.recordingSetups = 0;
        recorder.refs = 0;
        view->AddWinAnimationRecorder(true);
        CHECK(host.recordingSetups == 1);
        CHECK(host.recordingDirectory == "/Users/test/SimCity 4RecordedAnimations/");
        CHECK(recorder.GetID() == kView3DAnimationRecorderId);
        CHECK(recorder.refs == 1);                             // the view released its reference; ChildAdd keeps one
        CHECK(view->GetChildWindowFromID(kView3DAnimationRecorderId) == &recorder);
        view->AddWinAnimationRecorder(true);                    // already there: nothing happens
        CHECK(host.recordingSetups == 1);
        view->AddWinAnimationRecorder(false);                   // removes the child, does not release it
        CHECK(view->GetChildWindowFromID(kView3DAnimationRecorderId) == nullptr);
        host.recorder = nullptr;
        view->AddWinAnimationRecorder(true);                    // no recorder from the host: no crash
        CHECK(host.recordingSetups == 1);
    }

    // ------------------------------------------------------------------ the tool invokers
    {
        host.router.active = false;
        CHECK(!view->RemoveAllViewInputControls(true));

        // InvokeZoningTool asks the city first (vslot 0xb0) and pushes the tool with operation 2.
        ControlLog zoneLog;
        auto* zoneTool = new TestControl(zoneLog);
        host.toolToCreate = zoneTool;
        host.toolTypes.clear();
        host.canZone = true;
        view->InvokeZoningTool(0x1234);
        CHECK(host.toolTypes.size() == 1 && host.toolTypes[0] == 0x1234);
        CHECK(view->GetCurrentViewInputControl() == zoneTool);
        CHECK(zoneLog.inits == 1);
        host.canZone = false;
        view->InvokeZoningTool(0x2222);
        CHECK(host.toolTypes.size() == 1);
        host.canZone = true;
        CHECK(!view->RemoveAllViewInputControls(true));

        ControlLog scrubLog;
        auto* scrub = new TestControl(scrubLog);
        host.toolToCreate = scrub;
        host.toolFlags.clear();
        view->InvokeLandscapeTool(9, true);
        CHECK(host.toolTypes.size() == 2 && host.toolTypes[1] == 9);
        CHECK(host.toolFlags.size() == 1 && host.toolFlags[0]);
        CHECK(view->GetCurrentViewInputControl() == scrub);
        CHECK(!view->RemoveAllViewInputControls(true));

        // ApplyDefaultTerrainBrush: brush 7 is ignored, otherwise the terrain answers the landscape type.
        host.terrain.brushCalls = 0;
        host.terrain.brushResult = true;
        view->ApplyDefaultTerrainBrush(7, false);
        CHECK(host.terrain.brushCalls == 0);
        ControlLog brushLog;
        auto* brushTool = new TestControl(brushLog);
        host.toolToCreate = brushTool;
        view->ApplyDefaultTerrainBrush(3, true);
        CHECK(host.terrain.brushCalls == 1 && host.terrain.brush == 3);
        CHECK(host.toolTypes.size() == 3 && host.toolTypes[2] == 0x77);
        CHECK(host.toolFlags.size() == 2 && host.toolFlags[1]);
        CHECK(!view->RemoveAllViewInputControls(true));

        // ChangeTerrainType writes the dialog's answer back to the terrain.
        host.terrain.type = 5;
        host.terrain.typeSets = 0;
        host.terrainDialogs = 0;
        host.dialogResult = {11};
        view->ChangeTerrainType();
        CHECK(host.terrainDialogs == 1 && host.terrain.type == 11 && host.terrain.typeSets == 1);
        host.dialogResult.clear();

        // RunGlobalTerrainTool: the sound first, then the per-case terrain / message / tool work.
        host.globalTerrainSounds = 0;
        host.server.posted.clear();
        view->RunGlobalTerrainTool(5);
        CHECK(host.globalTerrainSounds == 1);
        CHECK(host.server.posted.size() == 1 && host.server.posted[0] == kMsgTerrainErosion);
        CHECK(host.server.lastData1 == 0);
        view->RunGlobalTerrainTool(6);
        CHECK(host.server.lastData1 == 1);
        host.terrain.mode158 = 0;
        view->RunGlobalTerrainTool(1);
        CHECK(host.terrain.mode158 == 1);
        host.terrain.mode160 = 0;
        view->RunGlobalTerrainTool(2);
        CHECK(host.terrain.mode160 == 1);
        host.terrain.cancels = 0;
        host.terrain.activeFlags = 0;
        view->RunGlobalTerrainTool(3);
        CHECK(host.terrain.cancels == 1 && host.terrain.activeFlag);
        view->RunGlobalTerrainTool(4);
        CHECK(host.terrain.cancels == 2 && !host.terrain.activeFlag);
        host.terrainDialogs = 0;
        view->RunGlobalTerrainTool(0);                          // case 0 is the terrain-type dialog
        CHECK(host.terrainDialogs == 1);
        ControlLog levelLog;
        auto* levelTool = new TestControl(levelLog);
        host.toolToCreate = levelTool;
        view->RunGlobalTerrainTool(7);
        CHECK(view->GetCurrentViewInputControl() == levelTool);
        host.toolToCreate = nullptr;
        CHECK(!view->RemoveAllViewInputControls(true));

        // ToggleContourDisplay flips its flag and adds / removes the contour layer's callback.
        host.contourAdds = host.contourRemoves = 0;
        host.nextContour = 0x99;
        CHECK(view->ToggleContourDisplay());
        CHECK(host.contourAdds == 1);
        CHECK(view->ToggleContourDisplay() == false);
        CHECK(host.contourRemoves == 1 && host.lastContourRemoved == 0x99);
        CHECK(view->ToggleContourDisplay());                    // adds it again
        CHECK(host.contourAdds == 2);
        host.projectResult = true;
        host.projectedPoint = {12.75f, 34.5f, 0.0f};
        View3DWinTestAccess::CursorTextBox(*view) = &host.cursorWindow;
        host.cursorWindow.window_->ShowWindow();
        host.cursorWindow.positions = 0;
        view->SetCursorTextPosition3D(cS3DVector3{1.0f, 2.0f, 3.0f});
        CHECK(host.cursorWindow.positions == 1);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == 12 && View3DWinTestAccess::CursorTextY(*view) == 34);
        host.projectedPoint = {5.0f, 6.0f, 0.0f};
        host.projectResult = false;
        host.cursorWindow.positions = 0;
        view->SetCursorTextPosition3D(cS3DVector3{1.0f, 2.0f, 3.0f});
        CHECK(host.cursorWindow.positions == 0);
        CHECK(View3DWinTestAccess::CursorTextX(*view) == 12);   // unchanged
        View3DWinTestAccess::CursorTextBox(*view) = nullptr;
    }

    // ------------------------------------------------------------------ the GUI: panel refresh, render properties, RemoveGUI
    {
        host.cityExists = true;                    // UpdateBudget returns early without a city
        // The toolbar AddGUI would build: five buttons and the title text, all children of +0x280.
        auto* panel = new cGZWin(&mgr);
        auto* zoomIn = new cGZWin(&mgr); zoomIn->SetID(kPanelZoomInButtonId);
        auto* zoomOut = new cGZWin(&mgr); zoomOut->SetID(kPanelZoomOutButtonId);
        auto* newCity = new cGZWin(&mgr); newCity->SetID(kPanelNewCityButtonId);
        auto* mayor = new cGZWin(&mgr); mayor->SetID(kPanelMayorButtonId);
        auto* obliterate = new cGZWin(&mgr); obliterate->SetID(kPanelObliterateButtonId);
        auto* title = new cGZWin(&mgr); title->SetID(kPanelCityNameId);
        panel->ChildAdd(zoomIn);
        panel->ChildAdd(zoomOut);
        panel->ChildAdd(newCity);
        panel->ChildAdd(mayor);
        panel->ChildAdd(obliterate);
        panel->ChildAdd(title);
        newCity->SetFlag(kWinEnabled, false);
        mayor->SetFlag(kWinEnabled, false);
        obliterate->SetFlag(kWinEnabled, false);
        View3DWinTestAccess::PanelWindow(*view) = panel;

        // UpdateZoomButtons: the two zoom buttons follow CanZoomIn / CanZoomOut.
        camera->SetZoom(2.0f);
        View3DWinTestAccess::ZoomMin(*view) = 0;
        View3DWinTestAccess::ZoomMax(*view) = 5;
        view->UpdateZoomButtons();
        CHECK(zoomIn->GetFlag(kWinEnabled) && zoomOut->GetFlag(kWinEnabled));
        View3DWinTestAccess::ZoomMax(*view) = 2;
        view->UpdateZoomButtons();
        CHECK(!zoomIn->GetFlag(kWinEnabled) && zoomOut->GetFlag(kWinEnabled));
        View3DWinTestAccess::ZoomMax(*view) = 5;
        // the magnification message alone refreshes them: at the closest step "zoom in" goes off
        camera->SetZoom(4.0f);
        view->UpdateZoomButtons();
        camera->SetCustomMagnification(2.0f);
        auto* magnified = new cRZMessage2Standard();
        magnified->AddRef();
        magnified->SetType(0xa6b79621u);
        view->DoMessage(static_cast<cIGZMessage2*>(magnified));
        magnified->Release();
        CHECK(!zoomIn->GetFlag(kWinEnabled));
        camera->SetZoom(2.0f);

        // UpdateCityName copies the city's name into the toolbar's text 2.
        host.cityName = "Testville";
        view->UpdateCityName();
        CHECK(std::strcmp(title->GetCaption().ToChar(), "Testville") == 0);
        host.cityName = "New Name";
        view->UpdateCityName();
        CHECK(std::strcmp(title->GetCaption().ToChar(), "New Name") == 0);

        // UpdatePopulation formats the residential simulator's population through the language manager.
        auto* population = new FakeTextControl(&mgr);
        population->AddRef();
        View3DWinTestAccess::PopulationText(*view) = population;
        host.population = 4242;
        view->UpdatePopulation();
        CHECK(host.numberFormats == 1 && population->caption == "4242");
        host.population = -1;
        view->UpdatePopulation();
        CHECK(population->caption == "-1");

        // UpdateBudget: money string, colour by sign, and the open budget dialog refresh.
        auto* budget = new FakeTextControl(&mgr);
        budget->AddRef();
        View3DWinTestAccess::BudgetText(*view) = budget;
        host.funds = 5000;
        view->UpdateBudget();
        CHECK(host.moneyFormats == 1 && budget->caption == "$5000");
        CHECK(budget->colors[0] == 0x445566 && host.lastNative == 0x445566);
        host.funds = -25;
        {   // an edit's notification: the caption reads inside the one packet taken for it
            cRZMessage2Standard edit;
            edit.SetType(0x08dac3e7u);
            CHECK(view->DoMessage(&edit) && host.heldReads > 0 && host.notices == 0);
        }
        CHECK(budget->caption == "$-25" && budget->colors[0] == 0x770000 && host.lastNative == 0x770000);
        host.budgetOpen = false;
        host.budgetOpenCalls = 0;
        auto* budgetProc = new FakeBudgetProc(); budgetProc->AddRef();
        View3DWinTestAccess::BudgetUIWinProc(*view) = budgetProc;
        view->UpdateBudget();
        CHECK(host.budgetOpenCalls == 1 && host.budgetRefreshes == 0);
        host.budgetOpen = true;
        view->UpdateBudget();
        CHECK(host.budgetOpenCalls == 2 && host.budgetRefreshes == 1);

        // DoCityEstablished re-enables the three city buttons, drops the active tool, refreshes budget and name.
        ControlLog establishLog;
        auto* tool = new TestControl(establishLog);
        tool->AddRef();                                  // the caller's reference (the view AddRefs too)
        CHECK(view->SetCurrentViewInputControl(tool, 0));
        CHECK(view->GetCurrentViewInputControl() == tool);
        const int moneyBefore = host.moneyFormats;
        view->DoCityEstablished();
        CHECK(newCity->GetFlag(kWinEnabled) && mayor->GetFlag(kWinEnabled) && obliterate->GetFlag(kWinEnabled));
        CHECK(view->GetCurrentViewInputControl() == nullptr);
        CHECK(establishLog.deactivations == 1 && establishLog.shutdowns == 1);
        tool->Release();                                 // drop the caller's reference
        CHECK(host.moneyFormats == moneyBefore + 1);
        CHECK(std::strcmp(title->GetCaption().ToChar(), "New Name") == 0);

        // UpdateDayNightButtons: real-time / noon / midnight, from the clock's visual mode.
        auto* menu = new cGZWin(&mgr);
        auto* realTime = new FakePanelButton(&mgr); realTime->SetID(kPanelRealTimeButtonId);
        auto* noon = new FakePanelButton(&mgr); noon->SetID(kPanelVisualModeButtonIds[0]);
        auto* midnight = new FakePanelButton(&mgr); midnight->SetID(kPanelVisualModeButtonIds[1]);
        menu->ChildAdd(realTime);
        menu->ChildAdd(noon);
        menu->ChildAdd(midnight);
        View3DWinTestAccess::SecondaryMenu(*view) = menu;
        host.visualTimeMode = 0;
        view->UpdateDayNightButtons();
        CHECK(realTime->IsOn() && !noon->IsOn() && !midnight->IsOn());
        host.visualTimeMode = 2;
        view->UpdateDayNightButtons();
        CHECK(!realTime->IsOn() && !noon->IsOn() && midnight->IsOn());
        host.visualTimeMode = 1;
        view->UpdateDayNightButtons();
        CHECK(!realTime->IsOn() && noon->IsOn() && !midnight->IsOn());
        // a click on each of the three sets the clock's mode, and the buttons follow
        const auto click = [&](std::uint32_t button) {
            cGZMessage message{};
            message.type = kGZMsgCommand;
            message.param1 = 0x287259f6u;
            message.param2 = button;
            view->DoMessage(menu, message);
        };
        click(kPanelVisualModeButtonIds[1]);
        CHECK(host.visualTimeMode == 2 && midnight->IsOn() && !noon->IsOn());
        click(kPanelRealTimeButtonId);
        CHECK(host.visualTimeMode == 0 && realTime->IsOn() && !midnight->IsOn());
        click(kPanelVisualModeButtonIds[0]);
        CHECK(host.visualTimeMode == 1 && noon->IsOn() && !realTime->IsOn());
        View3DWinTestAccess::SecondaryMenu(*view) = nullptr;   // RemoveGUI does not own the menus
        delete menu;

        // The city-init message (0x26d31ec1 -> DoPostCityInit, 0x1007867d8) refreshes the clock readout (0x10078690c) and the zoom
        // buttons (0x10078691c) itself: a city that opens at zoom 1 gets no zoom or hour message, so the buttons kept the script's
        // state (here both disabled) and the clock its first caption until then.
        {
            zoomIn->SetFlag(kWinEnabled, false);
            zoomOut->SetFlag(kWinEnabled, false);
            camera->SetZoom(1.0f);
            const int clockBefore = host.clockChanges;
            // The view starts in front of a sibling (the wall-clock window): the message sends it behind (0x10078680d), and a click's
            // PullToFront leaves it there (flag 0x800 cleared, 0x100786821).
            auto* viewWin = static_cast<cGZWin*>(view);
            cIGZWin* const notifiedBefore = viewWin->GetNotificationTarget();
            cGZWin appWindow(&mgr);
            auto* wallClock = new cGZWin(&mgr);
            CHECK(appWindow.ChildAdd(wallClock) && appWindow.ChildAdd(viewWin));
            auto front = [&] {
                cIGZWin* first = nullptr;
                appWindow.EnumChildren(kGZIID_cIGZWin, [](cIGZWin*, std::uint32_t, void* child, void* out) {
                    if (!*static_cast<cIGZWin**>(out)) *static_cast<cIGZWin**>(out) = static_cast<cIGZWin*>(child);
                    return true;
                }, &first);
                return first;
            };
            CHECK(front() == viewWin);
            cIGZUnknown* progressScreen = View3DWinTestAccess::ProgressScreen(*view);   // DoPostCityInit ends by deleting it: put it back
            if (progressScreen) progressScreen->AddRef();
            auto* init = new cRZMessage2Standard();
            init->AddRef();
            init->SetType(0x26d31ec1);
            View3DWinTestAccess::CityLoading(*view) = true;
            CHECK(view->DoMessage(static_cast<cIGZMessage2*>(init)) && !View3DWinTestAccess::CityLoading(*view));
            init->Release();
            View3DWinTestAccess::ProgressScreen(*view) = progressScreen;
            CHECK(front() == wallClock);
            CHECK(!viewWin->PullToFront() && front() == wallClock);
            appWindow.ChildRemove(viewWin);
            appWindow.ChildRemove(wallClock);
            viewWin->SetNotificationTarget(notifiedBefore);
            CHECK(host.postCityInits == 1 && host.figureRestores == 1);
            CHECK(zoomIn->GetFlag(kWinEnabled) && zoomOut->GetFlag(kWinEnabled));
            CHECK(host.clockChanges == clockBefore + 1 && host.shownHour == 13 && host.shownMinute == 25);
        }

        // SetRenderProperties: bool toggle / parse, int, float, an unknown name, and the notification each
        // accepted property posts. The ini callback applies the same setter.
        host.gameMessages.clear();
        cRZString name, value;
        name.AssignFromCString(host.globalProperties.NameFromBoolPropertyID(kPropRenderShadows));
        const bool shadowsBefore = host.globalProperties.BoolValue(kPropRenderShadows);
        CHECK(view->SetRenderProperties(name, cRZString()));            // empty: toggle
        CHECK(host.globalProperties.BoolValue(kPropRenderShadows) == !shadowsBefore);
        CHECK(host.gameMessages.size() == 1 && host.gameMessages[0] == kMsgRenderPropertiesChanged);
        value.AssignFromCString("true");
        CHECK(view->SetRenderProperties(name, value));
        CHECK(host.globalProperties.BoolValue(kPropRenderShadows));
        value.AssignFromCString("false");
        CHECK(view->SetRenderProperties(name, value));
        CHECK(!host.globalProperties.BoolValue(kPropRenderShadows));
        cRZString intName;
        intName.AssignFromCString(host.globalProperties.NameFromIntPropertyID(0));
        value.AssignFromCString("42");
        CHECK(view->SetRenderProperties(intName, value));
        CHECK(host.globalProperties.IntValue(0) == 42);
        cRZString floatName;
        floatName.AssignFromCString(host.globalProperties.NameFromFloatPropertyID(0));
        value.AssignFromCString("2.5");
        CHECK(view->SetRenderProperties(floatName, value));
        CHECK(host.globalProperties.FloatValue(0) == 2.5f);
        cRZString unknown, one;
        unknown.AssignFromCString("notAProperty");
        one.AssignFromCString("1");
        const std::size_t messagesBefore = host.gameMessages.size();
        CHECK(!view->SetRenderProperties(unknown, one));
        CHECK(host.gameMessages.size() == messagesBefore);
        cSC4View3DWin::SetRenderPropertiesStatic(intName, one, view);
        CHECK(host.globalProperties.IntValue(0) == 1);
        cSC4View3DWin::SetRenderPropertiesStatic(intName, value, nullptr);   // no context: nothing happens

        // RemoveGUI: every window leaves the manager, is shut down and released; the four window procedures with
        // a Shutdown get theirs, the panel procedure and the advisor popup queue are only released.
        auto makeGen = [&mgr]() { auto* window = new FakeGenWindow(&mgr); window->AddRef(); return window; };
        auto makeProc = []() { auto* proc = new FakePanelUIProc(); proc->AddRef(); return proc; };
        View3DWinTestAccess::PanelInterface(*view) = makeGen();
        View3DWinTestAccess::ToolbarWindow(*view) = makeGen();
        View3DWinTestAccess::GuiWindows(*view).push_back(makeGen());
        View3DWinTestAccess::PanelAttach(*view)[0] = makeGen();
        auto* panelProc = makeProc();
        View3DWinTestAccess::PanelUIWinProc(*view) = panelProc;
        auto* tickerProc = new FakeNewsTicker(); tickerProc->AddRef();
        View3DWinTestAccess::NewsTickerWinProc(*view) = tickerProc;
        auto* mysimProc = new FakeMySimProc(); mysimProc->AddRef();
        View3DWinTestAccess::MySimWinProc(*view) = mysimProc;
        View3DWinTestAccess::Window470(*view) = makeGen();
        View3DWinTestAccess::Window478(*view) = makeGen();
        auto* graphsProc = new FakeGraphsProc(); graphsProc->AddRef();
        View3DWinTestAccess::GraphsViewWinProc(*view) = graphsProc;
        auto* buildingProc = new FakeBuildingSelectProc(); buildingProc->AddRef();
        View3DWinTestAccess::BuildingSelectWinProc(*view) = buildingProc;
        View3DWinTestAccess::Window4a0(*view) = makeGen();
        View3DWinTestAccess::Window4a8(*view) = makeGen();
        View3DWinTestAccess::Window4b0(*view) = makeGen();
        auto* queue = new FakeAdvisorQueue(); queue->AddRef();
        View3DWinTestAccess::AdvisorPopups(*view) = queue;
        auto* dateText = new FakeTextControl(&mgr);
        dateText->AddRef();
        View3DWinTestAccess::DateText(*view) = dateText;
        view->RemoveGUI();
        CHECK(host.newsShutdowns == 1 && host.mysimShutdowns == 1 && host.budgetShutdowns == 1);
        CHECK(host.graphsShutdowns == 1 && host.buildingShutdowns == 1);
        CHECK(tickerProc->refs == 0 && mysimProc->refs == 0 && graphsProc->refs == 0 && buildingProc->refs == 0);
        CHECK(queue->shutdowns == 1 && queue->refs == 0);
        CHECK(View3DWinTestAccess::PanelWindow(*view) == nullptr);
        CHECK(View3DWinTestAccess::PanelInterface(*view) == nullptr);
        CHECK(View3DWinTestAccess::ToolbarWindow(*view) == nullptr);
        CHECK(View3DWinTestAccess::GuiWindows(*view).empty());
        CHECK(View3DWinTestAccess::PanelAttach(*view)[0] == nullptr);
        CHECK(View3DWinTestAccess::PanelUIWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::NewsTickerWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::MySimWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::BudgetUIWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::Window470(*view) == nullptr);
        CHECK(View3DWinTestAccess::Window478(*view) == nullptr);
        CHECK(View3DWinTestAccess::GraphsViewWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::BuildingSelectWinProc(*view) == nullptr);
        CHECK(View3DWinTestAccess::Window4a0(*view) == nullptr);
        CHECK(View3DWinTestAccess::Window4a8(*view) == nullptr);
        CHECK(View3DWinTestAccess::Window4b0(*view) == nullptr);
        CHECK(View3DWinTestAccess::DateText(*view) == nullptr);
        CHECK(View3DWinTestAccess::BudgetText(*view) == nullptr);
        CHECK(View3DWinTestAccess::PopulationText(*view) == nullptr);
        CHECK(View3DWinTestAccess::AdvisorPopups(*view) == nullptr);
        view->RemoveGUI();                                          // all null: no-op
        view->UpdateZoomButtons();                                  // no panel: no crash
        view->UpdateDayNightButtons();                              // no menu: no crash
        view->UpdatePopulation();                                   // no text: no crash
        host.cityExists = false;
        // Release never deletes these fakes; RemoveGUI dropped the view's references (checked above).
        CHECK(panelProc->refs == 0);
        delete tickerProc; delete mysimProc; delete budgetProc; delete graphsProc; delete buildingProc;
        delete panelProc; delete queue;
    }

    // ------------------------------------------------------------------ AddGUI: the game's 42 windows
    {
        host.cityExists = true;
        host.canZone = false;                       // AddGUI opens panel 0 and disables two buttons
        host.scriptWindows.clear();
        host.scriptRequests.clear();
        host.imageRequests.clear();
        host.localisedStrings.clear();
        host.compassWindows = host.compassAttaches = host.toolbarButtons = host.mapViewInits = 0;
        host.advisorWindow = FakeAdvisorWindow();

        [[maybe_unused]] FakeBuffer skin, background, icon, costBuffer, alertImage;
        host.images.clear();
        host.images[kToolbarButtonSkinInstance] = &skin;
        host.images[kCursorTextBoxImageInstance] = &background;
        host.images[kCursorTextIconInstance] = &icon;
        host.images[kAlertImageDisaster] = &alertImage;
        host.images[kAlertImageSituation] = &alertImage;
        host.images[kAlertImagePaused] = &alertImage;
        skin.width = 96; skin.height = 32;
        background.AddRef();
        icon.AddRef();

        // Every script window AddGUI creates, by the id it asks the factory for.
        auto addWindow = [&](std::uint32_t id) {
            auto* window = new FakeGenWindow(&mgr);
            window->SetID(id);
            window->SetArea(0, 0, 200, 24);
            host.scriptWindows[id] = window;
            return window;
        };
        FakeGenWindow* panel = addWindow(kPanelWindowId);
        auto* title = new FakeTextControl(&mgr); title->SetID(kPanelCityNameId); panel->ChildAdd(title);
        auto* zoomIn = new FakePanelButton(&mgr); zoomIn->SetID(kPanelZoomInButtonId); panel->ChildAdd(zoomIn);
        auto* zoomOut = new FakePanelButton(&mgr); zoomOut->SetID(kPanelZoomOutButtonId); panel->ChildAdd(zoomOut);
        auto* newCity = new FakePanelButton(&mgr); newCity->SetID(kPanelNewCityButtonId); panel->ChildAdd(newCity);
        auto* mayorButton = new FakePanelButton(&mgr); mayorButton->SetID(kPanelMayorButtonId); panel->ChildAdd(mayorButton);
        auto* moduleButton = new FakePanelButton(&mgr); moduleButton->SetID(0x2988bc85u); panel->ChildAdd(moduleButton);
        auto* panel2Button = new FakePanelButton(&mgr); panel2Button->SetID(0x4988bc6au); panel->ChildAdd(panel2Button);
        auto* mayorMode = new FakePanelButton(&mgr); mayorMode->SetID(0xc988bc79u); panel->ChildAdd(mayorMode);
        auto* speed1 = new FakePanelButton(&mgr); speed1->SetID(kSpeedButtonIds[1]); panel->ChildAdd(speed1);
        speed1->image = &skin;
        speed1->area = cRZRect{0, 0, 96, 32};
        // The date text is a child of the toolbar, the budget / population texts of the view.
        auto* dateText = new FakeTextControl(&mgr); dateText->SetID(kDateTextId); panel->ChildAdd(dateText);
        auto* budgetText = new FakeTextControl(&mgr); budgetText->SetID(kBudgetTextId); view->ChildAdd(budgetText);
        auto* popText = new FakeTextControl(&mgr); popText->SetID(kPopulationTextId); view->ChildAdd(popText);
        for (int i = 0; i < 5; ++i) addWindow(kPanelScriptIds[i]);
        // Panel 1 / panel 2 own a child window that AddGUI looks up from the *view*, and so does the compass.
        auto* mySimChild = addWindow(kPanel2ChildId);
        view->ChildAdd(mySimChild);
        auto* panel1Child = addWindow(kPanel1ChildId);
        view->ChildAdd(panel1Child);
        auto* ticker = addWindow(kNewsTickerScriptId);
        auto* tickerControl = new cGZWin(&mgr); tickerControl->SetID(kNewsTickerControlId); ticker->ChildAdd(tickerControl);
        addWindow(kMapViewScriptId);
        addWindow(kMayorPanelScriptId);
        addWindow(kGraphsScriptId);
        addWindow(kBuildingSelectScriptId);
        auto* compassChild = addWindow(kCompassChildId);
        view->ChildAdd(compassChild);

        view->AddGUI();
        // 1. the toolbar panel, its gen view and its placement (viewH = 600, panelH = 24).
        CHECK(View3DWinTestAccess::PanelWindow(*view) == panel);
        CHECK(View3DWinTestAccess::PanelInterface(*view) == static_cast<gz::cIGZWinGen*>(panel));
        CHECK(panel->GetL() == 300 / 3 + 5 || panel->GetL() == 5);
        CHECK(panel->GetT() == (600 + 0xb) - 24);
        CHECK(panel->IsVisible());
        // 2. the toolbar button: id 0x43, the tip string, the panel as its notification target and the skin.
        CHECK(host.toolbarButtons == 1 && View3DWinTestAccess::ToolbarWindow(*view) == host.toolbarButton);
        CHECK(host.toolbarButton->GetID() == kToolbarButtonId);
        CHECK(host.localisedStrings.size() == 1 && host.localisedStrings[0] == kToolbarButtonTipInstance);
        CHECK(skin.transparencySets == 1);
        CHECK(host.toolbarButton->lastImage == &skin && host.toolbarButton->lastStyle == 2);
        CHECK(!host.toolbarButton->IsVisible());
        // 3. the five panel windows, each with its gen view and the panel win proc.
        int guiCount = 5;                                       // the five panels
        for (int i = 0; i < 5; ++i) {
            CHECK(View3DWinTestAccess::PanelAttach(*view)[i] != nullptr);
            CHECK(!View3DWinTestAccess::PanelWindows(*view)[i].empty());
        }
        CHECK(static_cast<FakeGenWindow*>(View3DWinTestAccess::PanelWindows(*view)[0].front())->winProcs == 1);
        CHECK(mySimChild->winProcs == 1 && panel1Child->winProcs == 1);
        guiCount += 2;                                          // panel 1 / panel 2's own children
        CHECK(host.mySimProc != nullptr && host.mySimProc->inits == 1);
        CHECK(host.mySimProc->panel == View3DWinTestAccess::PanelAttach(*view)[2]);
        // 4. the three text controls.
        CHECK(View3DWinTestAccess::DateText(*view) == static_cast<gz::cIGZWinText*>(dateText));
        CHECK(View3DWinTestAccess::BudgetText(*view) == static_cast<gz::cIGZWinText*>(budgetText));
        CHECK(View3DWinTestAccess::PopulationText(*view) == static_cast<gz::cIGZWinText*>(popText));
        // 5. the news ticker and its control child.
        CHECK(host.newsProc != nullptr && host.newsProc->inits == 1);
        CHECK(View3DWinTestAccess::NewsTickerWinProc(*view) == host.newsProc);
        guiCount += 2;                                          // the ticker and its control host
        CHECK(!ticker->IsVisible());
        // 6. the four other windows, the map view and the two procedures.
        CHECK(View3DWinTestAccess::Window4b0(*view) != nullptr);
        CHECK(View3DWinTestAccess::Window4a0(*view) != nullptr);
        CHECK(View3DWinTestAccess::Window4a8(*view) != nullptr);
        CHECK(host.mapViewInits == 1);
        CHECK(host.graphsProc != nullptr && host.graphsProc->inits == 1);
        CHECK(host.buildingProc != nullptr && host.buildingProc->inits == 1);
        CHECK(View3DWinTestAccess::GraphsViewWinProc(*view) == host.graphsProc);
        CHECK(View3DWinTestAccess::BuildingSelectWinProc(*view) == host.buildingProc);
        // 7. the budget procedure, the cursor-text box, its icon and the cost indicator.
        CHECK(host.budgetProc != nullptr && host.budgetProc->inits == 1);
        CHECK(View3DWinTestAccess::CursorTextBox(*view) == &host.cursorWindow);
        CHECK(host.cursorWindow.textFont == kCursorTextTextFont && host.cursorWindow.titleFont == kCursorTextTitleFont);
        CHECK(host.cursorWindow.background == &background);
        CHECK(host.cursorWindow.bgA == -1 && host.cursorWindow.bgB == -1);
        CHECK(View3DWinTestAccess::CursorTextIcon(*view) == &icon);
        CHECK(View3DWinTestAccess::CostIndicatorText(*view) == host.bmpWindow);
        CHECK(host.bmpWindow->setBmps == 1 && host.bmpWindow->imageAreas == 1);
        CHECK(View3DWinTestAccess::CostIndicatorBuffer(*view) != nullptr);
        // the view keeps the creator's reference on the buffer (the bitmap's own is separate): 1 here, as the fake bitmap takes none
        CHECK(!host.createdBuffers.empty() && View3DWinTestAccess::CostIndicatorBuffer(*view) == host.createdBuffers.back() && host.createdBuffers.back()->refs == 1);
        CHECK(host.bmpWindow->GetWinBMPFlag(6));
        CHECK(host.bmpWindow->imageArea.right == 0x80 && host.bmpWindow->imageArea.bottom == 0x20);
        // the cost indicator: up and left of the cursor, yellow and see-through while affordable, red and solid when not; a paid
        // cost rises 200 pixels over 1.5 s from where it was paid and is hidden when the time is up
        {
            cIGZWin* costWindow = host.bmpWindow->AsIGZWin();
            const bool hadCity = host.cityExists;
            const std::int64_t hadFunds = host.funds;
            host.cityExists = true;
            host.funds = 1000;
            costWindow->HideWindow();
            view->UpdateCursorTextPositions(500, 400);
            view->SetCostIndicator(400);
            CHECK(costWindow->IsVisible());
            CHECK(View3DWinTestAccess::CostState(*view) == 1 && View3DWinTestAccess::CostColorState(*view) == 0);
            const cRZRect& at = costWindow->GetArea();
            CHECK(at.left == 500 - 15 - 0x80 && at.top == 400 - 15 && at.right == 500 - 15 && at.bottom == 400 - 15 + 0x20);
            view->SetCostIndicator(400, 5000);                               // more than the treasury holds
            CHECK(View3DWinTestAccess::CostColorState(*view) == 1);
            host.funds = -5;
            view->SetCostIndicator(0);                                       // nothing required: affordable even in debt
            CHECK(View3DWinTestAccess::CostColorState(*view) == 0);
            view->ClearCostIndicator(true);
            CHECK(View3DWinTestAccess::CostState(*view) == 2 && View3DWinTestAccess::CostColorState(*view) == 2);
            view->UpdateCursorTextPositions(10, 10);                         // the paid cost stays where it was paid
            CHECK(costWindow->GetArea().left == 500 - 15 - 0x80 && costWindow->GetArea().top == 400 - 15);
            view->UpdateCostIndicator(0.75f);                                // half way: 100 pixels up
            CHECK(costWindow->GetArea().top == 300 - 15 && costWindow->IsVisible());
            view->UpdateCostIndicator(0.75f);
            CHECK(View3DWinTestAccess::CostState(*view) == 0 && !costWindow->IsVisible());
            view->SetCostIndicator(7);
            view->ClearCostIndicator(false);
            CHECK(View3DWinTestAccess::CostState(*view) == 0 && !costWindow->IsVisible());
            // Port: paints without the city are all there are while the simulation thread has the city; a paid cost rises and goes in them.
            const bool painted = std::exchange(View3DWinTestAccess::PaintEnabled(*view), true);
            host.withoutCity = true;
            view->UpdateCursorTextPositions(500, 400);
            CHECK(view->GZPaint());   // the frame's clock starts here
            view->SetCostIndicator(7);
            view->ClearCostIndicator(true);
            for (int paint = 0; paint < 2; ++paint) { g_ticks += 375; CHECK(view->GZPaint()); }
            CHECK(costWindow->GetArea().top == 300 - 15 && costWindow->IsVisible());
            for (int paint = 0; paint < 2; ++paint) { g_ticks += 375; CHECK(view->GZPaint()); }
            CHECK(View3DWinTestAccess::CostState(*view) == 0 && !costWindow->IsVisible());
            host.withoutCity = false;
            View3DWinTestAccess::PaintEnabled(*view) = painted;
            host.cityExists = hadCity;
            host.funds = hadFunds;
        }
        // 8. the advisor popup queue, the compass window and the compass win proc.
        CHECK(host.advisorQueue != nullptr && host.advisorQueue->inits == 1);
        CHECK(View3DWinTestAccess::AdvisorPopups(*view) == host.advisorQueue);
        CHECK(host.compassWindows == 1 && host.compassWindow != nullptr);
        CHECK(host.compassWindow->GetID() == kCompassWindowId && host.compassAttaches == 1);
        CHECK(compassChild->winProcs == 0);                     // AttachCompassWinProc is the host's job
        // 9. the empty-city start state: panel 0, and the two city buttons disabled.
        CHECK(View3DWinTestAccess::CurrentPanel(*view) == 0);
        CHECK(newCity->GetFlag(kWinEnabled) == false);
        CHECK(mayorButton->GetFlag(kWinEnabled) == false);
        CHECK(View3DWinTestAccess::GuiWindows(*view).size() == static_cast<std::size_t>(guiCount));
        // The script window requests are the panel, the five panels, the ticker and the four other windows.
        CHECK(host.scriptRequests.size() == 11);

        // ---- ShowPanel / HidePanel: the panel's windows follow the visible flag and the sub-panels' state.
        view->ShowPanel(0);
        CHECK(!View3DWinTestAccess::PanelShown(*view)[0] && !View3DWinTestAccess::PanelShown(*view)[1] &&
              !View3DWinTestAccess::PanelShown(*view)[2]);
        host.newsProc->hides = host.newsProc->shows = 0;
        view->ShowPanel(2);                                     // the MySim panel
        CHECK(View3DWinTestAccess::PanelShown(*view)[1]);
        CHECK(host.mySimProc->shows == 1);
        CHECK(host.newsProc->hides == 0);                       // a sub-panel is up: the ticker stays
        const int mySimHides = host.mySimProc->hides;
        view->HidePanel(2);
        CHECK(!View3DWinTestAccess::PanelShown(*view)[1]);
        CHECK(host.mySimProc->hides == mySimHides + 1);
        CHECK(host.newsProc->hides == 1);                       // all three sub-panels are gone
        // ---- ShowMayorSubPanel: each panel id shows its own window and hides the rest.
        host.advisorWindow = FakeAdvisorWindow();
        view->ShowMayorSubPanel(0x49edf9b7u);                   // the advisor window
        CHECK(host.advisorWindow.shows == 1 && View3DWinTestAccess::PanelShown(*view)[0]);
        CHECK(View3DWinTestAccess::MayorSubPanel(*view) == 0x49edf9b7u);
        CHECK(View3DWinTestAccess::MayorSubPanelState(*view) == 0);
        host.budgetProc->visible = false;
        view->ShowMayorSubPanel(0x41u);                          // the budget panel
        CHECK(host.budgetProc->shows == 1);
        CHECK(View3DWinTestAccess::MayorSubPanel(*view) == 0x41u);
        view->ShowMayorSubPanel(0x99887755u);                    // the map view: the budget hides
        CHECK(host.budgetProc->hides == 1);
        CHECK(View3DWinTestAccess::ViewManagerSource(*view) != nullptr);
        view->ShowMayorSubPanel(0x15200002u);                    // the graphs
        CHECK(host.graphsProc->shows == 1);
        host.graphsProc->visible = true;
        view->ShowMayorSubPanel(0);                              // 0 hides everything it can
        CHECK(View3DWinTestAccess::MayorSubPanel(*view) == 0);
        // ---- DoCityObliterated: the obliterate button goes off, panel 4 closes, the toggle comes up.
        View3DWinTestAccess::CurrentPanel(*view) = kPanelBudgetIndex;
        view->DoCityObliterated();
        CHECK(moduleButton->GetFlag(kWinEnabled));               // unaffected: only 0x4988bc6a is disabled
        CHECK(View3DWinTestAccess::CurrentPanel(*view) == kPanelBudgetIndex);
        View3DWinTestAccess::CurrentPanel(*view) = 0;
        // ---- MinimizeUI: hides the toolbar / panel / ticker / menu and records the compass visibility.
        host.newsProc->hides = host.newsProc->shows = 0;
        gz::g_lowBar = gz::g_lowBarShown = 84;                   // port: what stands on the low bar has its room while it is hidden
        view->MinimizeUI(true);
        CHECK(!panel->IsVisible() && gz::g_lowBarShown == 0);
        CHECK(host.newsProc->hides >= 1);
        view->MinimizeUI(true);                                  // already minimised: no-op
        view->MinimizeUI(false);
        CHECK(panel->IsVisible() && gz::g_lowBarShown == 84);
        gz::g_lowBar = gz::g_lowBarShown = 0;
        // ---- UpdateSpeedButtons: the pressed speed button follows the simulator's speed and pause flag.
        host.speedSimulator.speed = 1;
        host.speedSimulator.paused = false;
        View3DWinTestAccess::Simulator(*view) = &host.speedSimulator;
        view->UpdateSpeedButtons();
        CHECK(speed1->GetBtnFlag(gz::kBtnOn));
        CHECK(speed1->hasArea && speed1->lastArea.top == 0 && speed1->lastArea.bottom == 16);
        // ProcessCommand's speed commands: pause toggles the player's pause; a speed sets it and resumes a paused game.
        view->ProcessViewCommand(0x6a935cadu);
        CHECK(host.speedSimulator.userPauses == 1 && host.speedSimulator.paused);
        view->ProcessViewCommand(0x6a935cb5u);
        CHECK(host.speedSimulator.speedSets == 1 && host.speedSimulator.speed == 2 && host.speedSimulator.userResumes == 1);
        view->ProcessViewCommand(0x6a935cadu);
        CHECK(host.speedSimulator.userPauses == 2);
        view->ProcessViewCommand(0x6a935cadu);
        CHECK(host.speedSimulator.userResumes == 2 && !host.speedSimulator.paused);
        host.speedSimulator.speed = 1;
        View3DWinTestAccess::Simulator(*view) = nullptr;
        // ---- UpdateAlertBorder: the three images in the disaster / situation / busy order.
        host.disasterAlert = false;
        host.situationAlert = false;
        host.simulatorPaused = false;
        view->UpdateAlertBorder();
        CHECK(host.compassWindow->images == 1 && host.compassWindow->image == nullptr);
        host.disasterAlert = true;
        view->UpdateAlertBorder();
        CHECK(host.compassWindow->image == &alertImage);
        host.disasterAlert = false;
        host.situationAlert = true;
        view->UpdateAlertBorder();
        CHECK(host.compassWindow->image == &alertImage);
        host.situationAlert = false;
        host.simulatorPaused = true;
        view->UpdateAlertBorder();
        CHECK(host.compassWindow->image == &alertImage);
        host.simulatorPaused = false;
        // ---- DoMessage(cIGZWin*, cGZMessage&): the button notifications and the filter's answer.
        cGZMessage message;
        message.type = kGZMsgCommand;
        message.param1 = 0x287259f7u;                            // the "changed" notification
        message.param2 = 0x4988bc6au;
        host.commands.clear();
        CHECK(view->DoMessage(static_cast<cIGZWin*>(budgetText), message));   // runs DoPanelCommandGUI, not a command-server command
        CHECK(host.commands.empty());
        message.param2 = 0x1234u;                                // an unknown id: nothing runs
        host.commands.clear();
        CHECK(view->DoMessage(static_cast<cIGZWin*>(budgetText), message) && host.commands.empty());
        message.param1 = 0x287259f6u;                            // the button activation (PARTIAL)
        CHECK(view->DoMessage(static_cast<cIGZWin*>(budgetText), message));
        message.type = 0x12;                                     // the size-limit notification
        CHECK(view->DoMessage(static_cast<cIGZWin*>(budgetText), message));
        message.type = 5;
        CHECK(!view->DoMessage(static_cast<cIGZWin*>(budgetText), message));
        budgetText->SetFlag(0x1000, true);                       // a dialog child: not handled
        message.type = kGZMsgCommand;
        CHECK(!view->DoMessage(static_cast<cIGZWin*>(budgetText), message));
        budgetText->SetFlag(0x1000, false);
        // ---- game.tool_button's three buttons (bulldozer, fire dispatch, police dispatch) reach the view's message filter.
        host.commands.clear();
        host.dispatchTools.clear();
        SendViewButtonCommand(view->AsIGZWin(), 0xe999c820u);
        CHECK(host.commands.size() == 1 && host.commands[0] == 0x6a935d36u);
        SendViewButtonCommand(view->AsIGZWin(), 0x69a30679u);
        SendViewButtonCommand(view->AsIGZWin(), 0x33u);
        CHECK((host.dispatchTools == std::vector<int>{1, 0}));
        CHECK(host.commands.size() == 1);
        // ---- DoPanelCommandGUI: the panel toggles open / close a panel.
        view->ShowPanel(0);
        View3DWinTestAccess::CurrentPanel(*view) = 0;
        panel2Button->flags |= gz::kBtnOn;
        view->DoPanelCommandGUI(0x6a935ca8u);                     // panel 2 on
        CHECK(View3DWinTestAccess::CurrentPanel(*view) == 2);
        panel2Button->flags &= ~gz::kBtnOn;
        view->DoPanelCommandGUI(0x6a935ca8u);                     // panel 2 off again
        CHECK(View3DWinTestAccess::CurrentPanel(*view) == -1);
        // ---- HandleAdviceLinkMessage: an advice's graph link (0x6a720993, data1 = the graph type) turns mayor mode on and shows that graph.
        {
            const int before = host.graphsProc ? host.graphsProc->graphTypes : 0;
            cGZMessage link{0x6a720993u, 0x29d27ec0u, 0, 0};
            view->DoMessage(link);
            CHECK(mayorMode->GetBtnFlag(gz::kBtnOn));
            CHECK(host.graphsProc && host.graphsProc->graphTypes == before + 1 && host.graphsProc->lastGraphType == 0x29d27ec0u);
            mayorMode->SetBtnFlag(gz::kBtnOn, false);
            // Port (mod "simthread"): the script runs on the simulation thread. The window hears of it in the main thread's next frame, without the
            // city, and a tool goes on through the tools' queue; after a save that comes between.
            ToolThread hooks;
            hooks.view = view;
            platform::CityLockData().quit = false, platform::CityLockData().parkDepth = 0;   // the first thread's end
            platform::CityStartWorker(platform::SimThreadMode::Normal, &hooks);
            mgr.focus = nullptr;
            const int posted = mgr.posted;
            {
                const WithoutCity free;
                std::atomic<bool> ran{false};
                platform::CityCall([&] {
                    view->HearLink(link);
                    view->HearLink({kGZMsgCommand, kCmdViewCatalogItem, 0xea5ad08d, 0x1234});
                    ran = true;
                });
                for (int i = 0; i < 25000 && !ran; ++i) std::this_thread::sleep_for(std::chrono::microseconds(200));
                platform::ToolReplyQueue().Run(true);   // a save's
                CHECK(host.graphsProc->graphTypes == before + 1 && !mayorMode->GetBtnFlag(gz::kBtnOn));
                hooks.stops = true;
                platform::ToolReplyQueue().Run();
                CHECK(host.graphsProc->graphTypes == before + 2 && mayorMode->GetBtnFlag(gz::kBtnOn) && !platform::OwnsCityLock());
                CHECK(!platform::ToolEventQueue().Empty() && mgr.posted == posted);   // the tool's
                // game.tool_button: pressed on the view's own list of buttons, its tool made by the tools' queue
                { const platform::CityExclusive whole("script"); platform::ToolEventQueue().Drop(); }
                host.buttonTools.clear();
                std::thread([&] { view->HearLink({kGZMsgCommand, gz::kBtnCmdActivated, 0x69a30679u, 0}); }).join();
                CHECK(platform::ToolEventQueue().Empty());
                platform::ToolReplyQueue().Run();
                CHECK(!platform::ToolEventQueue().Empty() && host.buttonTools.empty() && !platform::OwnsCityLock());
            }
            platform::ToolEventQueue().Drop();
            platform::CityShutdownRelease();
            mayorMode->SetBtnFlag(gz::kBtnOn, false);
        }
        // ---- RemoveGUI takes the whole GUI down again.
        view->RemoveGUI();
        CHECK(View3DWinTestAccess::PanelWindow(*view) == nullptr);
        CHECK(View3DWinTestAccess::PanelInterface(*view) == nullptr);
        CHECK(View3DWinTestAccess::GuiWindows(*view).empty());
        CHECK(View3DWinTestAccess::CursorTextBox(*view) == nullptr);
        CHECK(View3DWinTestAccess::CostIndicatorText(*view) == nullptr);
        CHECK(View3DWinTestAccess::AdvisorPopups(*view) == nullptr);
        // With no windows left, panel 0 only records the pending sub-panel state (0x10078add7).
        view->ShowMayorSubPanel(0);
        CHECK(View3DWinTestAccess::MayorSubPanelState(*view) == 1);
        CHECK(host.advisorQueue->shutdowns == 1);
        CHECK(host.newsShutdowns >= 1 && host.mysimShutdowns >= 1 && host.budgetShutdowns >= 1);
        CHECK(host.graphsShutdowns >= 1 && host.buildingShutdowns >= 1);
        View3DWinTestAccess::Simulator(*view) = nullptr;
        View3DWinTestAccess::CursorTextIcon(*view) = nullptr;
        host.images.clear();
        background.Release();
        icon.Release();
    }

    // ------------------------------------------------------------------ Shutdown
    {
        const int removeAllBefore = host.notifications.removeAll;
        const int unregisterBefore = host.unregisterTables;
        const int onShutdownBefore = host.onView3DShutdown;
        host.unregisteredCheats.clear();
        host.removeTargets = 0;
        host.progress.refs = 2;                                    // the host's own reference + the view's
        renderer.shutdowns = 0;
        const int coverageShutdowns = host.coverage.shutdowns;
        const int lotConfigBefore = host.lotConfigShutdowns;
        View3DWinTestAccess::PanelWindow(*view) = new cGZWin(&mgr);
        const int progressShutdownsBefore = host.progressShutdowns;
        CHECK(view->Shutdown());
        CHECK(host.notifications.removeAll == removeAllBefore + 1);
        CHECK(host.unregisterTables == unregisterBefore + 1);
        CHECK(host.removeTargets == 1);
        CHECK(host.unregisteredCheats.size() == 13 && host.unregisteredCheats[0] == kCheatGameOfLife);
        CHECK(host.lotConfigShutdowns == lotConfigBefore + 1);
        CHECK(View3DWinTestAccess::PanelWindow(*view) == nullptr);   // Shutdown ran RemoveGUI
        CHECK(host.progressShutdowns == progressShutdownsBefore + 1);
        CHECK(host.onView3DShutdown == onShutdownBefore + 1);
        CHECK(renderer.shutdowns == 1);
        CHECK(host.coverage.shutdowns == coverageShutdowns + 1);
        CHECK(view->GetKeyAccelerator() == nullptr);
        CHECK(view->GetCoverageHelper() == &host.coverage);        // the helper object lives in the window
        CHECK(View3DWinTestAccess::Tools(*view).empty() && View3DWinTestAccess::Persistent(*view).empty());
        CHECK(View3DWinTestAccess::Camera(*view) == nullptr);       // released; the camera deleted itself
        CHECK(View3DWinTestAccess::Renderer(*view) == nullptr);
        // A second Shutdown is a no-op.
        CHECK(view->Shutdown() && host.notifications.removeAll == removeAllBefore + 1);
    }
    delete view;

    // An obliterated city is replaced without the region between (cSC4App::DoCityObliteration): the old city was paused as it
    // closed and nothing resumes it, so the new view needs its own animation tick manager.
    {
        host.scriptWindows.clear();
        auto* cityBegins = new cRZMessage2Standard();
        cityBegins->AddRef();
        cityBegins->SetType(0x26d31ec0);
        for (int city = 0; city < 2; ++city) {
            host.toolbarButton = nullptr;   // the last view deleted its windows
            host.compassWindow = nullptr;
            host.bmpWindow = nullptr;
            auto* cityView = new cSC4View3DWin(&mgr);
            View3DWinTestAccess::Coverage(*cityView) = &host.coverage;
            CHECK(cityView->Init() && cityView->DoMessage(static_cast<cIGZMessage2*>(cityBegins)));
            cSC4AnimationTickManager* ticks = native::AnimationTickManager();
            CHECK(!ticks->IsAnimationSystemPaused() && ticks->TickCount() == 0);
            native::TickAnimation();
            ticks->PauseAnimationSystem(true);   // PartialCloseCity
            CHECK(cityView->Shutdown());
            delete cityView;
        }
        cityBegins->Release();
    }
    TestPanelsTakeTheMouse(mgr, host);
    TestSearch(host);
    TestFigures(host);

    // ------------------------------------------------------------------ without a host
    SetView3DWinHost(nullptr);
    auto* orphan = new cSC4View3DWin(&mgr);
    CHECK(orphan->Init());                                         // cGZWin::Init runs; no service is touched
    CHECK(!orphan->SetZoom(1));
    CHECK(!orphan->RotateLeft() && !orphan->RotateRight() && !orphan->SetRotation(1));
    CHECK(!orphan->ZoomIn() && !orphan->ZoomOut() && !orphan->CanZoomIn() && !orphan->CanZoomOut());
    sc4::cISC4Occupant* orphanOccupant = nullptr;
    CHECK(!orphan->PickOccupant(0, 0, orphanOccupant) && orphanOccupant == nullptr);
    orphan->RecalcScrollVelocity();                                 // no inputs, no camera: no crash
    orphan->DoScrollBegin();
    orphan->DoScrollEnd();
    orphan->SetScrolling(true, 0.0f, 0.0f);
    orphan->SetScrolling(false, 0.0f, 0.0f);
    orphan->KillKeyboardScrolling();
    orphan->DoTemporarySimHiddenPause();
    orphan->DoTemporarySimHiddenResume();
    CHECK(orphan->ScrollStop());
    cSC4ViewLevelInformation level;
    level.level = 3;
    orphan->SetCurrentViewLevelInfo(level);
    CHECK(orphan->GetCurrentViewLevel() == 3);
    cSC4ViewFilterInformation info;
    orphan->GetCurrentViewFilterInfo(info);
    CHECK(info.filter == nullptr);
    orphan->AssertGlobalEffectTrigger(7);
    CHECK(orphan->GetGlobalEffectTriggerState(7));
    orphan->RetractGlobalEffectTrigger(7);
    CHECK(!orphan->GetGlobalEffectTriggerState(7));
    cGZMessage message;
    message.type = 0x7777;
    CHECK(!orphan->DoMessage(message));
    CHECK(orphan->Shutdown());
    delete orphan;

    // The view dropped its references in Shutdown (RemoveGUI); Release never deletes these fakes.
    CHECK(host.panelProc->refs == 0 && host.newsProc->refs == 0 && host.mySimProc->refs == 0 && host.budgetProc->refs == 0);
    CHECK(host.graphsProc->refs == 0 && host.buildingProc->refs == 0 && host.advisorQueue->refs == 0);
    for (FakeBuffer* b : host.createdBuffers) { CHECK(b->refs == 0); delete b; }
    delete host.panelProc; delete host.newsProc; delete host.mySimProc; delete host.budgetProc;
    delete host.graphsProc; delete host.buildingProc; delete host.advisorQueue;
    host.cursorWindow.window_->Release();      // the manager is still alive here
    host.cursorWindow.window_ = nullptr;
    std::printf(failures ? "FAILED\n" : "sc4_view3dwin ok\n");
    return failures ? 1 : 0;
}
