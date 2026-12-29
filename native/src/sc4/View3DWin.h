// cSC4View3DWin — the 3D city view window (157 functions + 31 compiler thunks/aliases,
// 0x10077efc2..0x100793b3c). It is the window that owns the city camera, the input-tool stack, the
// edge/keyboard scrolling, the cursor text and cost indicator, and that hands the frame to
// cSC43DRender. It is the second half of the first-boot render path (with cSC43DRender).
//
// Vtable groups (the original object has four vtable pointers): +0 the cISC4View3DWin view (80 slots,
// 0x18..0x278), +8 the cIGZMessageTarget2 view (DoMessage(cIGZMessage2*)), +0x10 the
// cIGZWinMessageFilter view (DoMessage(cIGZWin*, cGZMessage&)), +0x18 the cGZWin / cIGZWin view.
// QueryInterface answers 1 / 0xfa47b3f9 with the view, 0x452294aa with +8, 0xc6ae7085 with +0x10 and
// 0x22ba0121 with +0x18 (0x10078145a).
//
// Layout (the cGZWin subobject is at +0x18, so its members start at +0x168):
//   +0x168 init flag (cGZWin::Init result)       +0x169 deferred-message pump enabled
//   +0x170 simulation clock (vslot 0x48 = frame counter)   +0x178 the cS3DCamera
//   +0x180 cSC4CameraControl (referenced)        +0x188 cSC43DRender (referenced)
//   +0x190 cSC4ModelMaker (referenced)           +0x198 frame-time threshold, seconds
//   +0x1a0 cRZTimer(microseconds)                +0x1b8 focus byte
//   +0x1bc last message's modifier word          +0x1c0 key accelerator (referenced)
//   +0x1c8 u16 flag pair (0x100)                 +0x1ca terrain-query enabled
//   +0x1d0 cRZAutoMsg2Notification (0x18 bytes, 132 message types)
//   +0x1e8 vector<cISC4ViewInputControl*> (the tool stack)  +0x200 the persistent tools
//   +0x218 list<cRZAutoRefCount<cIGZMessage2>> (deferred messages)  +0x228 its count
//   +0x230 window service (referenced)  +0x238 the simulator to pause while the city is hidden
//   +0x248 cRZTimer(milliseconds)        +0x260 sim-hidden pause active  +0x264 2000 ms timeout
//   +0x270..+0x4d0 the GUI windows and panel vectors (AddGUI, not recovered; RemoveGUI is)
//   +0x4d8 the current view filter information (referenced)   +0x4e0 the view level
//   +0x4e4 scroll angle   +0x4e8 scroll speed   +0x4ec scrolling   +0x4f0 stop speed factor (1.0)
//   +0x4f4 stop scaled by speed   +0x4f5 stopping   +0x4f8 stop speed
//   +0x4fc / +0x500 scroll speed x / y (0.2)     +0x504 / +0x508 keyboard scroll x / y
//   +0x50c / +0x510 edge scroll x / y            +0x514 / +0x518 right-button down position
//   +0x51c dragged past the dead zone             +0x520 / +0x524 zoom limits (0 / 5)
//   +0x52c mayor sub-panel                +0x540 cSC4RenderProperties (the scroll snapshot)
//   +0x5a0..+0x5bc cost indicator state   +0x5c0 the cost-indicator bitmap window
//   +0x5c8 the cost-indicator text window +0x5d0 the cursor-text window
//   +0x5d8 list<CursorTextInfo>           +0x5f0 the cursor-text icon image
//   +0x5f8 cSC4CoverageRadiusEffectHelper +0x628 show-mission flag  +0x62c current panel (-1)
//   +0x630 cSC4ProgressScreen             +0x638 "view state not read" flag
//   +0x640 the mission status panel       +0x648 a second validation window
//   +0x650 the error-report string        +0x678 unordered_map<u32,u32> global effect triggers
//   +0x698 1.0f                           +0x6a0/+0x6a4 last selected building / lot
//   +0x6a8 / +0x6a9 their valid flags     +0x6aa a byte
//
// Quirks kept (asserted in scripts/tests/sc4_view3dwin_test.cpp):
// * QueryInterface treats the iid as signed (`(int)iid < 1`), so the negative ids 0xc6ae7085 and
//   0xfa47b3f9 take the first branch (0x10078145c); 0xe98b2f57 is refused even though cGZWin answers it.
// * SetZoomLimits clamps against its *argument*, not against the stored +0x524 limit, and only then
//   writes the adjusted value (0x100781e96..0x100781eca).
// * GZOnCharacter bounds the persistent-tool loop by the *current* stack's size (0x100782ab8); with
//   more persistent tools than stacked ones the lower persistent tools never see the character.
// * ProcessKeyDown / ProcessKeyUp OR the persistent tools' answers into the current stack's answer and
//   then mask the result with 0x101 (0x100782c68), so only bits 0 and 8 of the answer survive.
// * SetScrolling sets the "stopping" byte to 0 but leaves the stop speed alone (0x100781b6a); only
//   ScrollStop raises it, and GZPaint consumes it.
// * RecalcScrollVelocity clears the two *edge* scroll inputs (+0x50c / +0x510) when the preference at
//   0xf09 is set (0x100781d5c) but keeps the keyboard ones, lets a keyboard direction override an edge
//   one (0x100781d82), and picks the speed from +0x4fc (edge) or +0x500 (keyboard) depending on whether
//   any keyboard input is present (0x100781dd3). The angle is kScrollDirectionAngle[y+1][x+1].
// * SetCurrentViewInputControl sends the change message (previous, new) *before* the stack is updated
//   (0x1007823ce), so a listener that calls GetCurrentViewInputControl still sees the old tool.
// * RemoveAllPersistentViewInputControls walks the vector backwards through the shrinking end pointer
//   (0x1007828e6) so every tool is released exactly once.
// * PickTerrain with no renderer writes two words of the caller's float out-parameter to 0
//   (0x100782952) instead of the three a float[3] would need.
// * DoMessage(cGZMessage&) types 0x13/0x14 store 0/1 in +0x1b8 and then fall through into the 0xd
//   case, so a mouse move also refreshes the 24-hour clock hover (0x100784d02..0x100784d1e).
// * The accelerator path appends three empty parameters to the command set (0x100784f1e): the key
//   payload is dropped.
// * GZOnMouseDownL / GZOnMouseUpL call the *bottom* stacked tool but ignore its answer (0x100783022 /
//   0x1007833f8 return before the result is looked at); the persistent tools' answers do count.
// * GZOnMouseUpR queries both terrain heights at the picked model's centre and discards both results
//   (0x100783561 / 0x100783574); the new view target is the bounding-box centre.
// * GZOnMouseMove marks the drag as past the dead zone when *either* axis moved 4 pixels, and only
//   writes the edge-scroll inputs when the city router allowed it, the preference is set and the current
//   tool is not self-scrolling; otherwise it clears both inputs (0x10078394x).
// * SetCursorText calls CursorTextChanged twice when both strings are empty: ClearCursorText already
//   ends with it and the tail jump does it again (0x1007913c6). In the update path a null second string
//   erases the *first* string instead of the second (0x10079144a) - an original bug kept on purpose.
// * CursorTextChanged shows the list's *last* node (0x100791580 reads the sentinel's +8 link) and only
//   moves the window when it is already visible; the position comes from the window manager's
//   GetCursorPos (0x100791631).
// * AddWinAnimationRecorder appends "RecordedAnimations/" to the user-data directory (0x100780e02).
// * DoCityEstablished only drops the active tool when one is on the stack (0x100786f8a: GetCurrentViewInputControl
//   first, so RemoveCurrentViewInputControl(false) is never called on an empty stack).
// * UpdateZoomButtons maps CanZoomIn (vslot 0x60) to button 0x4992046a and CanZoomOut (0x68) to 0xe9920494
//   (0x1007872ec..0x100787320), the opposite of what the ids' names suggest.
// The port keeps the host services as one IView3DWinHost method per original call; the object at
// +0x1d0 and the coverage helper at +0x5f8 are seams (their classes are not recovered). Every offset
// in the comments is the original's: the port's base layout matches it exactly up to +0x1d0 (verified:
// cGZWin is 0x150 bytes at +0x18, then +0x168 / +0x170 / +0x180 / +0x188 / +0x190 / +0x198 / +0x1a0 /
// +0x1c0). Past +0x1d0 the port's offsets are *lower* than the original's because the 0x18-byte helper
// became an 8-byte pointer (tools_ is at +0x1d8, not +0x1e8), most of the GUI blocks at +0x270..+0x4d0
// are not modelled (only the two menu windows, the cursor-text block and the scroll state are;
// filterInfo_ is at +0x268, not +0x4d8) and cSC4RenderProperties is 8 bytes shorter (so
// renderProperties_ is at +0x2c0, not +0x540). sizeof(cSC4View3DWin) is 0x558 in the port (the original's
// 0x6b0 is not reachable: the 42 GUI members keep their meaning but take the port's smaller vector/string sizes).
// Compile without FMA contraction: the results follow the original single-precision operation order.
#pragma once
#include <memory>
#include "platform/MainSide.h"
#include "sc4/CommonIIDs.h"
#include "platform/ToolEvents.h"
#include "platform/Unwired.h"
#include <atomic>
#include <cstddef>
#include <chrono>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "gz/Buffer.h"
#include "gz/CommandServer.h"
#include "gz/Win.h"
#include "gz/WinBMP.h"
#include "gz/WinInterfaces.h"
#include "gz/WinProc.h"
#include "gz/WinText.h"
#include "gz/cIGZMessage2.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/cRZTimer.h"
#include "sc4/CameraControl.h"
#include "sc4/ISC4WinCalloutBox.h"
#include "sc4/ModernCamera.h"
#include "sc4/RenderProperties.h"
#include "sc4/Submenus.h"
#include "sc4/ViewInputControl.h"

class cIGZCommandParameterSet;
class cIGZCmdLine;
class SC4ViewUtilities;   // global scope (src/sc4/ViewUtilities.h)
class cRZCmdLine;
class cISC4Occupant;
namespace sc4 { class cISC4OccupantFilter; }   // sc4/OccupantManager.h
namespace sc4 { class cSC4CoverageRadiusEffectHelper; }   // sc4/CoverageRadiusEffectHelper.h
namespace gz { class cIGZWinGen; }
namespace s3d { class cIS3DModelInstance; }

class cIGZPersistDBSegment;
class cIGZVariant;
class cIGZFont;

namespace sc4 {

class cISC4ViewManager;   // sc4/WinMapView.h: the map view
class cISCPropertyHolder;

class cSC4View3DWin;
class cISC4CatalogItem;
class cISC4WinCatalogView;

// ---------------------------------------------------------------------------------------------------------------
// Identifiers (the binary's literal pools)
// ---------------------------------------------------------------------------------------------------------------
constexpr std::uint32_t kGZIID_cISC4View3DWin = 0xfa47b3f9;          // the view interface (negative as an int)
constexpr std::uint32_t kGZIID_cIGZWinMessageFilter = 0xc6ae7085;    // DoMessage(cIGZWin*, cGZMessage&)
constexpr std::uint32_t kView3DWindowId = 0x9a47b417;                // Init, cGZWin::SetID
constexpr std::uint32_t kView3DViewManagerIid = 0x67c5bede;          // GetViewManager's QueryInterface
constexpr std::uint32_t kView3DCursorId = 0xc16c4e1b;                // Init + the default cursor of RemoveCurrentViewInputControl
constexpr std::uint32_t kView3DAnimationRecorderId = 0xa802b4eb;      // the child window AddWinAnimationRecorder adds

// Messages the view sends / handles (0x1007820ba, 0x10078223e, 0x100782556, 0x100781908, 0x10079299e).
constexpr std::uint32_t kMsgViewFilterInfo = 0x06cdb65a;             // view filter changed, before the swap
constexpr std::uint32_t kMsgViewFilterInfoDone = 0x06cdb65b;         // ... and after
constexpr std::uint32_t kMsgViewLevelInfo = 0xc6cdbf1a;              // view level changed, before
constexpr std::uint32_t kMsgViewLevelInfoDone = 0xc6cdbf1b;          // ... and after
constexpr std::uint32_t kMsgViewInputControlChanged = 0x09c8b8ea;    // SendViewInputControlChangeMessage
constexpr std::uint32_t kMsgViewScrollBegin = 0xcad61e00;            // DoScrollBegin
constexpr std::uint32_t kMsgViewScrollEnd = 0xead61e16;              // DoScrollEnd
constexpr std::uint32_t kMsgViewGlobalEffectTrigger = 0xaa375fe8;    // Assert/RetractGlobalEffectTrigger
constexpr std::uint32_t kMsgTerrainErosion = 0x470bd214;  // RunGlobalTerrainTool cases 5 / 6: data1 0 = water erosion, 1 = wind (cSTETerrain::DoErosion)
constexpr std::uint32_t kMsgViewCommand = 0x00000003;                // the command message (cGZMsgCommand)
constexpr std::uint32_t kCmdViewCatalogItem = 0x49d993d4;            // DoMessage case 3's parameter id
constexpr std::uint32_t kMsgViewCheatCode = 0x230e27ac;              // DoMessage: run a cheat
constexpr std::uint32_t kMsgRenderPropertiesChanged = 0xc9f775bb;    // SetRenderProperties (0x100790a20)
constexpr std::uint32_t kMsgViewFocus = 0x00000010;                 // cGZMsgSetFocus
constexpr std::uint32_t kMsgViewMouseMove = 0x0000000d;             // cGZMsgMouseMove
constexpr std::uint32_t kMsgViewMouseEnter = 0x00000013;
constexpr std::uint32_t kMsgViewMouseExit = 0x00000014;
constexpr std::uint32_t kMsgViewHtmlLink = 0xe4a85d91;              // -0x1b57a26f as a u32
constexpr std::uint32_t kMsgViewAdviceLink = 0xea5bdfbc;            // -0x15a42044 as a u32
constexpr std::uint32_t kMsgViewAdviceLink2 = 0x6a720993;
constexpr std::uint32_t kMsgViewAdviceLink3 = 0x6a5bdfcd;
constexpr std::uint32_t kMsgViewKey = 0x0000001b;                   // the key message (cGZMsgKey)

// game.tool_button (Windows 0x0040c8b0): the button's command goes to the view's message filter (iid 0xc6ae7085), with the view
// as the sender. The view's own DoMessage ignores button commands (0x007f3e9a).
inline void SendViewButtonCommand(cIGZWin* view, std::uint32_t button) {
    cIGZWinMessageFilter* filter = nullptr;
    if (!view->QueryInterface(kGZIID_cIGZWinMessageFilter, reinterpret_cast<void**>(&filter)) || !filter) return;
    cGZMessage message{kMsgViewCommand, 0x287259f6u, button, 0};
    filter->DoMessage(view, message);
    filter->Release();
}

// Cheat codes registered in Init / removed in Shutdown (0x10077fbe2 / 0x1007809f6) and their strings
// (the cRZString pointers at 0x100b17a90..0x100b17af0, read from the Mach-O's __cstring).
constexpr std::uint32_t kCheatGameOfLife = 0x8973a69c;              // "GOL"
constexpr std::uint32_t kCheatMagnifyView = 0xca7bc5b5;             // "SizeOf"
constexpr std::uint32_t kCheatToggleZots = 0xaa7a2746;              // "TastyZots"
constexpr std::uint32_t kCheatToggleZones = 0x6a7a276e;             // "Zoneria"
constexpr std::uint32_t kCheatSetRenderProperty = 0x88f3d4bb;       // "RenderProp"
constexpr std::uint32_t kCheatSetRenderProperty2 = 0x88f3d4bc;      // "RP"
constexpr std::uint32_t kCheatEnableAnimationStepping = 0x4a972f37; // "WatchMeMove"
constexpr std::uint32_t kCheatTerrainQuery = 0x8ab730ae;            // "TerrainQuery"
constexpr std::uint32_t kCheatAnimationRecorder = 0x6976afa0;       // "Recorder"
constexpr std::uint32_t kCheatJackpot = 0x4a82253e;                 // "You don't deserve it"
constexpr std::uint32_t kCheatLotPlop = 0x4ac096c6;                 // "LotPlop"
constexpr std::uint32_t kCheatBuildingPlop = 0x4ac096ca;            // "BuildingPlop"
constexpr std::uint32_t kCheatTollBooth = 0x000bfd8064;             // "toll"
// The order the cheat manager is told about them (0x10077fdf0..0x1007805e7).
constexpr std::uint32_t kView3DCheatCodes[13] = {
    kCheatGameOfLife, kCheatMagnifyView, kCheatToggleZots, kCheatToggleZones, kCheatSetRenderProperty,
    kCheatSetRenderProperty2, kCheatEnableAnimationStepping, kCheatTerrainQuery, kCheatAnimationRecorder,
    kCheatJackpot, kCheatLotPlop, kCheatBuildingPlop, kCheatTollBooth};
constexpr const char* kView3DCheatStrings[13] = {
    "GOL", "SizeOf", "TastyZots", "Zoneria", "RenderProp", "RP", "WatchMeMove", "TerrainQuery", "Recorder",
    "You don't deserve it", "LotPlop", "BuildingPlop", "toll"};

// ---------------------------------------------------------------------------------------------------------------
// The panel / toolbar ids the refresh functions poke (the binary's literal pools).
// ---------------------------------------------------------------------------------------------------------------
constexpr std::uint32_t kPanelZoomInButtonId = 0x4992046a;           // UpdateZoomButtons, vslot 0x60 (CanZoomIn)
constexpr std::uint32_t kPanelZoomOutButtonId = 0xe9920494;          // UpdateZoomButtons, vslot 0x68 (CanZoomOut)
constexpr std::uint32_t kPanelCityNameId = 2;                        // UpdateCityName, the toolbar caption
constexpr std::uint32_t kPanelNewCityButtonId = 0x99887766;          // DoCityEstablished
constexpr std::uint32_t kPanelMayorButtonId = 0x8b96b73e;            // DoCityEstablished
constexpr std::uint32_t kPanelObliterateButtonId = 0x4988bc6a;       // DoCityEstablished / DoCityObliterated
constexpr std::uint32_t kPanelObliterateToggleId = 0x2988bc85;       // DoCityObliterated
constexpr int kPanelBudgetIndex = 4;                                 // DoCityObliterated hides panel 4
// 0x100a2a828 (ids) / 0x100a2a834 (modes): the two visual-time buttons, and the real-time button above them.
constexpr std::uint32_t kPanelRealTimeButtonId = 0xca35cb74;
constexpr std::uint32_t kPanelVisualModeButtonIds[2] = {0xca35cb76, 0xca35cb78};
constexpr int kPanelVisualModeButtonModes[2] = {1, 2};               // 1 = noon, 2 = midnight
// 0x100a2a9c0: the toolbar button each panel index toggles (DoPanelCommandGUI; kept for the next step).
constexpr std::uint32_t kPanelToggleButtonIds[5] = {
    0x2988bc85, 0xc988bc79, 0x4988bc6a, 0x8988bc94, 0x2988bc85};

// ---------------------------------------------------------------------------------------------------------------
// The GUI AddGUI builds (0x1007892fc). Every id / instance / interface id below is a literal of that function.
// ---------------------------------------------------------------------------------------------------------------
constexpr std::uint32_t kView3DGuiGroup = 0x96a006b0;          // the UI-script resource group of every window
constexpr std::uint32_t kView3DImageGroup = 0x46a006b0;        // the image resource group
constexpr std::uint32_t kView3DImageType = 0x856ddbac;         // the image resource type
constexpr std::uint32_t kGZIID_cIGZWinGenView = 0x5386d516;    // cIGZWinGen (the panel windows' interface)
constexpr std::uint32_t kGZIID_cIGZWinText = 0x212cdc1f;       // gz::cIGZWinText
// The toolbar panel (+0x280) and its interface.
constexpr std::uint32_t kPanelWindowInstance = 0xc973b411;
constexpr std::uint32_t kPanelWindowId = 0x0987b48f;
constexpr std::uint32_t kPanelWindowGenIid = 0x5386d516;
// The five panel script windows (+0x2b0.. panelWindows_, ids from 0x100a2a980, instances from 0x100a2a9a0).
constexpr std::uint32_t kPanelScriptIds[5] = {0xc991eda8, 0x69e40a1f, 0xca1f1d9c, 0xc98f49f1, 0x0a78827a};
constexpr std::uint32_t kPanelScriptInstances[5] = {0x69e3d347, 0x2bc90671, 0xaa1f1f57, 0x49889894, 0xaa53e3ea};
// The child window of panel 1 / panel 2 that gets its own window procedure (GetChildAsRecursive).
constexpr std::uint32_t kPanel1ChildId = 0xe9889775;
constexpr std::uint32_t kPanel2ChildId = 0xabb26b0e;
// The toolbar button (+0x290): GZCOM exemplar 0x22ecfc47, a cIGZWinBtn (iid 0x8810).
constexpr std::uint32_t kToolbarButtonExemplar = 0x22ecfc47;
constexpr std::uint32_t kToolbarButtonId = 0x43;
constexpr std::uint32_t kMissionPanelId = 0x10000006;         // ShowMissionStatusPanel
constexpr std::uint32_t kToolbarButtonSkinInstance = 0x53244588;
constexpr std::uint32_t kToolbarButtonStyle = 2;              // three-frame image
constexpr std::uint32_t kToolbarButtonTipGroup = 0x8a51545d;
constexpr std::uint32_t kToolbarButtonTipInstance = 0x6a231eaa;
constexpr int kToolbarButtonFitToContent = 0x20;              // SetBtnFlag(0x20)
// The three text controls (+0x4b8 / +0x4c0 / +0x4c8).
constexpr std::uint32_t kDateTextId = 1;
constexpr std::uint32_t kBudgetTextId = 0x09e418fe;
constexpr std::uint32_t kPopulationTextId = 0xc9e41918;
// The news ticker's script window and its control host child.
constexpr std::uint32_t kNewsTickerScriptInstance = 0x2a2aed99;
constexpr std::uint32_t kNewsTickerScriptId = 0xca2aedc0;
constexpr std::uint32_t kNewsTickerControlId = 0xaa231508;
// The remaining script windows: the map view (+0x498), the two default-hidden windows (+0x4a0 / +0x4a8),
// the mayor panel (+0x4b0) and the budget dialog window (-).
constexpr std::uint32_t kMapViewScriptInstance = 0x2bc9060f;
constexpr std::uint32_t kMapViewScriptId = 0x4200;
constexpr std::uint32_t kGraphsScriptInstance = 0x6bc9065a;
constexpr std::uint32_t kGraphsScriptId = 0x0a4a8176;
constexpr std::uint32_t kBuildingSelectScriptInstance = 0x6bc61f19;
constexpr std::uint32_t kBuildingSelectScriptId = 0xabc619d2;
constexpr std::uint32_t kMayorPanelScriptInstance = 0x4bc906b5;
constexpr std::uint32_t kMayorPanelScriptId = 0x6a64e3c0;
// The compass: GZCOM exemplar 0xca5d3294 (a cSC4WinAlertBorder, iid 0xca5d3290) and its child win proc window.
constexpr std::uint32_t kCompassWindowExemplar = 0xca5d3294;
constexpr std::uint32_t kCompassWindowIid = 0xca5d3290;
constexpr std::uint32_t kCompassWindowId = 0x6a5e44b6;
constexpr std::uint32_t kCompassChildId = 0xea8cad14;
constexpr std::uint32_t kGZIID_cIGZWinGenForChild = 0x5386d516;
// The callout box (+0x5d0): its two font styles and the cursor-text icon image.
constexpr std::uint32_t kCursorTextTitleFont = 0xe9c86c9d;
constexpr std::uint32_t kCursorTextTextFont = 0xa85f1a83;
constexpr std::uint32_t kCursorTextBoxImageInstance = 0x14416190;
constexpr std::uint32_t kCursorTextIconInstance = 0x14416160;
constexpr std::uint32_t kCostIndicatorBufferW = 0x80;         // the cost indicator's backing buffer
constexpr std::uint32_t kCostIndicatorBufferH = 0x20;
constexpr std::uint32_t kCostIndicatorColorType = 1;
// RenderCostIndicator: the indicator font and its fallback, and the nine passes (0x00abcce0: x, y, colour 0 = the state's, 1 = black).
constexpr std::uint32_t kCostIndicatorFontId = 0xe2b14587, kCostIndicatorFallbackFontId = 0x68963c4c;
constexpr float kCostIndicatorFadeMs = 1500.0f;   // a paid cost's rise and fade
struct CostIndicatorPass { int dx, dy, color; };
constexpr CostIndicatorPass kCostIndicatorPasses[9] = {{1, 1, 1}, {1, 2, 1}, {1, 3, 1}, {2, 1, 1}, {2, 3, 1}, {3, 1, 1}, {3, 2, 1}, {3, 3, 1}, {2, 2, 0}};
// The alert border's three images (UpdateAlertBorder): a disaster going on / a city situation / the simulator paused.
// The progress screen's title strings (DoPreCityInit): "loading" (followed by the city's name) and "new city".
constexpr std::uint32_t kProgressTitleGroup = 0x6a231eaa, kProgressLoadingInstance = 0xaa765647, kProgressNewCityInstance = 0xaa76563a;
constexpr std::uint32_t kAlertImageDisaster = 0x14315e60;
constexpr std::uint32_t kAlertImageSituation = 0x14315e62;
constexpr std::uint32_t kAlertImagePaused = 0x14315e61;
// The three simulation-speed buttons of the toolbar (ids 0x100a2a818, modes 0x100a2a830).
constexpr std::uint32_t kSpeedButtonIds[3] = {0x6a4fbb31, 0x4a4fbb60, 0x8998bbdf};
constexpr int kSpeedButtonModes[3] = {0, 1, 2};

// The 132 message types the notification helper at +0x1d0 registers (the static array at 0x100a2a550,
// constructor call at 0x10077f4c8 with count 0x84).
constexpr int kView3DMessageTypeCount = 132;
extern const std::uint32_t kView3DMessageTypes[kView3DMessageTypeCount];
// The commands the view registers with the command server (_commandTable, 0x68 entries).
constexpr std::uint32_t kView3DCommandCount = 0x68;
extern const cGZCommandInfoEntry kView3DCommandTable[kView3DCommandCount];

// Scrolling. The direction angles are the 3x3 float table at 0x100a2a760, [y+1][x+1] in radians
// (0 = east, counter-clockwise); the table's y axis runs opposite to the screen's.
constexpr float kScrollDirectionAngle[3][3] = {
    {3.92699099f, 4.71238899f, 5.49778748f},    // y = -1: 225 / 270 / 315 degrees
    {3.14159274f, 0.0f, 0.0f},                 // y =  0: 180 /   - / east
    {2.35619450f, 1.57079637f, 0.78539819f}};  // y = +1: 135 /  90 /  45 degrees
constexpr float kScrollSpeedBase = 1.2f;              // _powf base at 0x100a21344
constexpr float kScrollSpeedPerFrame = 25.0f;         // GZPaint's distance multiplier
constexpr float kScrollDefaultSpeed = 0.2f;           // +0x4fc / +0x500 in the constructor
constexpr float kScrollStopFactor = 1.0f;             // +0x4f0 in the constructor

// Render properties used by the scroll snapshot (the index is the property table's index).
constexpr std::uint32_t kPropRenderShadows = 9;            // kRenderShadows (bool)
constexpr std::uint32_t kPropRenderDecals = 10;            // kRenderDecals (bool)
constexpr std::uint32_t kPropRenderParticleEffects = 13;   // kRenderParticleEffects (bool)
constexpr std::uint32_t kPropRenderAutomata = 32;          // kRenderAutomata (bool)
constexpr std::uint32_t kPropNoPartialBackingStoreCopies = 30;   // the flag DoScrollBegin checks
constexpr std::uint32_t kPropRenderModelThreshold = 9;     // kRenderModelThreshold (float)
constexpr std::uint32_t kPropRenderModelThresholdScroll = 10;    // kRenderModelThresholdScroll (float)

// SL::spPreferences offsets this window reads (0x1734-byte blob).
constexpr std::size_t kPrefsEdgeScrollEnabled = 0xf09;    // RecalcScrollVelocity / GZOnMouseMove

// ---------------------------------------------------------------------------------------------------------------
// The two view-information records. cSC4ViewFilterInformation holds one referenced filter object
// (the original's GetCurrentViewFilterInfo copies the pointer out of +0x4d8 and AddRefs it);
// cSC4ViewLevelInformation is a single level word.
// ---------------------------------------------------------------------------------------------------------------
struct cSC4ViewFilterInformation {
    cIGZUnknown* filter = nullptr;      // +0
};
struct cSC4ViewLevelInformation {
    std::uint32_t level = 0;            // +0
};

// ---------------------------------------------------------------------------------------------------------------
// cISC4View3DWin: the view's own interface (vtable slots 0x18..0x1e8 of group +0). The methods the port has
// not recovered yet keep the default body below, so only the recovered ones live in the class. Every slot
// number is the original's; the port calls the named methods, never the slot.
// ---------------------------------------------------------------------------------------------------------------
class cISC4View3DWin : public cIGZUnknown {
public:
    virtual cIGZWin* AsIGZWin() { return nullptr; }                                    // 0x18
    virtual void* GetRenderer() { return nullptr; }                                     // 0x20
    virtual cIGZUnknown* GetModelMaker() { return nullptr; }                            // 0x28
    virtual cIGZUnknown* GetViewManager() { return nullptr; }                           // 0x30
    virtual bool ProcessCommand(std::uint32_t, cIGZCommandParameterSet&, cIGZCommandParameterSet&) { return false; }   // 0x38
    virtual bool SetZoom(int) { return false; }                                        // 0x40
    virtual bool ZoomIn() { return false; }                                            // 0x48
    virtual bool ZoomOut() { return false; }                                           // 0x50
    virtual bool SetZoomLimits(int, int) { return false; }                             // 0x58
    virtual bool CanZoomIn() { return false; }                                         // 0x60
    virtual bool CanZoomOut() { return false; }                                        // 0x68
    virtual bool SetRotation(int) { return false; }                                    // 0x70
    virtual bool RotateLeft() { return false; }                                        // 0x78
    virtual bool RotateRight() { return false; }                                       // 0x80
    virtual bool SetZoomAndRotation(int, int) { return false; }                        // 0x88
    virtual void GetCurrentViewFilterInfo(cSC4ViewFilterInformation&) {}               // 0x90
    virtual bool SetCurrentViewFilterInfo(cSC4ViewFilterInformation&) { return false; }    // 0x98
    virtual void GetCurrentViewLevelInfo(cSC4ViewLevelInformation&) {}                 // 0xa0
    virtual void SetCurrentViewLevelInfo(cSC4ViewLevelInformation&) {}                 // 0xa8
    virtual std::uint32_t GetCurrentViewLevel() { return 0; }                          // 0xb0
    virtual void SetCurrentViewLevel(std::uint32_t) {}                                 // 0xb8
    virtual cSC4ViewInputControl* GetCurrentViewInputControl() { return nullptr; }     // 0xc0
    // The stack operation (cISC4View3DWin::ViewInputControlStackOperation): 0 = push, 1 = remove the
    // current tool (0x1007823d2), 2 = remove all of them (0x1007823c2).
    virtual bool SetCurrentViewInputControl(cSC4ViewInputControl*, int) { return false; }   // 0xc8
    virtual bool RemoveCurrentViewInputControl(bool) { return false; }                 // 0xd0
    virtual bool RemoveAllViewInputControls(bool) { return false; }                    // 0xd8
    virtual bool AddPersistentViewInputControl(cSC4ViewInputControl*) { return false; }    // 0xe0
    virtual bool RemovePersistentViewInputControl(cSC4ViewInputControl*) { return false; } // 0xe8
    virtual bool RemoveAllPersistentViewInputControls() { return false; }               // 0xf0
    virtual cIGZWinKeyAccelerator* GetKeyAccelerator() const { return nullptr; }        // 0xf8
    virtual void SetKeyAccelerator(cIGZWinKeyAccelerator*) {}                           // 0x100
    virtual void SetScrolling(bool, float, float) {}                                    // 0x108
    virtual bool ScrollStop() { return false; }                                         // 0x110
    virtual void KillKeyboardScrolling() {}                                             // 0x118
    virtual bool PickTerrain(int, int, float*, bool) { return false; }                  // 0x120
    virtual bool PickOccupant(int, int, cISC4Occupant*&) { return false; }              // 0x128
    virtual void DisplayTerrainPickDebugString(int, int) {}                             // 0x130
    virtual bool GetTerrainQueryEnabled() { return false; }                             // 0x138
    // CursorTextIcon: 0 = none, 1 = the +0x5f0 image (CursorTextChanged checks 1).
    virtual void SetCursorText(std::uint32_t, std::uint32_t, const cIGZString*, const cIGZString*, int) {}   // 0x140
    virtual void ClearCursorText(std::uint32_t) {}                                      // 0x148
    virtual void SetCostIndicator(std::uint32_t) {}                                     // 0x150
    virtual void SetCostIndicator(std::uint32_t, std::uint32_t) {}                      // 0x158
    virtual void ClearCostIndicator(bool) {}                                            // 0x160
    virtual void SetErrorReportString(const char*) {}                                   // 0x168
    virtual bool GetGlobalEffectTriggerState(std::uint32_t) { return false; }            // 0x170
    virtual void AssertGlobalEffectTrigger(std::uint32_t) {}                            // 0x178
    virtual void RetractGlobalEffectTrigger(std::uint32_t) {}                           // 0x180
    virtual cIGZUnknown* GetCoverageHelper() { return nullptr; }                        // 0x188
    virtual void SetCursorTextPosition3D(const cS3DVector3&) {}                          // 0x190
    virtual std::uint32_t GetLastSelectedBuilding() { return 0; }                        // 0x198
    virtual std::uint32_t GetLastSelectedLot() { return 0; }                             // 0x1a0
    virtual void SetLastSelectedBuilding(std::uint32_t) {}                               // 0x1a8
    virtual void SetLastSelectedLot(std::uint32_t) {}                                    // 0x1b0
    virtual void MinimizeUI(bool) {}                                                     // 0x1b8
    virtual void ShowMissionStatusPanel(std::uint32_t) {}                                // 0x1c0
    virtual void HideMissionStatusPanel() {}                                             // 0x1c8
    virtual void UpdateMissionStatusPanel() {}                                           // 0x1d0
    virtual void CloseSecondaryMenu() {}                                                 // 0x1d8
    virtual void CloseTertiaryMenu() {}                                                  // 0x1e0
};

// ---------------------------------------------------------------------------------------------------------------
// Seams for the classes this window reaches that are not recovered (or that the other agent owns).
// One method per original call; the slot / address is in the comment.
// ---------------------------------------------------------------------------------------------------------------
class IRenderer3D : public cIGZUnknown {                // cSC43DRender (0x100aebdb0); the other half of this path
public:
    virtual ~IRenderer3D() = default;
    virtual bool Init() = 0;                            // vslot 0x18
    virtual void Shutdown() = 0;                        // vslot 0x20
    virtual void* GetDrawContext() = 0;                 // vslot 0x50
    virtual void* GetCamera() = 0;                      // vslot 0x70
    virtual void ForceFullRedraw() = 0;                 // vslot 0xa0
    virtual void Draw() = 0;                            // vslot 0xa8
    virtual bool SetZoom(int zoom) = 0;                 // vslot 0x118
    virtual bool ZoomIn() = 0;                          // vslot 0x120
    virtual bool ZoomOut() = 0;                         // vslot 0x128
    virtual bool SetRotation(int rotation) = 0;         // vslot 0x130
    virtual bool RotateLeft() = 0;                      // vslot 0x138
    virtual bool RotateRight() = 0;                     // vslot 0x140
    virtual bool SetZoomAndRotation(int zoom, int rotation) = 0;   // vslot 0x148
    virtual bool PickTerrain(int x, int y, float* out3, bool always, bool arg5) = 0;   // vslot 0x1e8
    virtual bool Pick(int x, int y, cISC4OccupantFilter* filter, s3d::cIS3DModelInstance*& model) = 0;   // vslot 0x200
    virtual bool SetBackgroundPicture(cIGZBuffer*, bool) { return false; }   // vslot 0x1a8 (i386 0xd4)
    // cISC43DRender vslots 0x40 / 0x48 (the SC4ViewUtilities / IS4LightingManager objects): what SL::OnView3DInit
    // stores in SL::spViewUtilities and SL::spLightingManager. A host renderer adapter answers them; null otherwise.
    virtual SC4ViewUtilities* ViewUtilities() { return nullptr; }
    virtual cIGZUnknown* LightingManager() { return nullptr; }
};
class ICoverageHelper3D : public cIGZUnknown {          // cSC4CoverageRadiusEffectHelper at +0x5f8
public:
    virtual ~ICoverageHelper3D() = default;
    virtual void Init() = 0;                            // @ 0x100770fc8
    virtual void Shutdown() = 0;                        // @ 0x10077137e
};
// The simulator the view pauses while the city is hidden (+0x238): cISC4Simulator vslots 0x50 / 0x68, and the
// speed (vslot 0xd8) / paused flag (vslot 0x78) UpdateSpeedButtons reads. The two getters default to "paused at
// speed 0" so a sink that only models the pause pair still compiles.
class ISimulatorPauseSink : public cIGZUnknown {
public:
    virtual void Pause() = 0;                           // vslot 0x50
    virtual void Resume() = 0;                          // vslot 0x68
    virtual int Speed() { return 0; }                   // vslot 0xd8 (0 slow, 1 medium, 2 fast)
    virtual bool IsPaused() { return true; }            // vslot 0x78
    virtual void UserPause() {}                         // vslot 0x48 (the player's pause)
    virtual void UserResume() {}                        // vslot 0x60
    virtual void SetSpeed(int speed) { (void)speed; }   // vslot 0xe0
};
class INotificationHelper3D {                           // cRZAutoMsg2Notification at +0x1d0
public:
    virtual ~INotificationHelper3D() = default;
    virtual void AddMessageTypes(const std::uint32_t* types, int count) = 0;   // constructor @ 0x1000419bc
    virtual void AddAllNotifications(cIGZMessageTarget2* target) = 0;          // @ 0x100041aae
    virtual void RemoveAllNotifications(cIGZMessageTarget2* target) = 0;       // @ 0x100041b6e
};

// The object SL::spCity vslot 0x290 answers (0x100782eb4, 0x1007836xx, 0x1007837xx): the city's mouse
// router. Its class is not recovered; the view asks it three things and the router may rewrite the point.
class ICityMouseRouter {
public:
    virtual ~ICityMouseRouter() = default;
    virtual bool IsActive() = 0;                                         // vslot 0x40
    virtual bool AllowsEdgeScroll() = 0;                                 // vslot 0x48 (GZOnMouseMove)
    virtual bool ProcessMouse(int& x, int& y, std::uint32_t flags) = 0;  // vslot 0x80
};

// SL::spTerrain (cSTETerrain, recovered by another agent): the slots this window calls.
class ITerrainEditor {
public:
    virtual ~ITerrainEditor() = default;
    virtual float TerrainHeight(float x, float z) = 0;                      // vslot 0x60
    virtual float TerrainHeightAt(float x, float z) = 0;                    // vslot 0xf8
    virtual void SetTerrainType(int type) = 0;                              // vslot 0x148
    virtual int TerrainType() = 0;                                          // vslot 0x150
    virtual void CreateFlatAreas(bool smoothen) = 0;                        // vslot 0x158 (RunGlobalTerrainTool case 1)
    virtual void CreateShoreCliffs(bool redisplay) = 0;                     // vslot 0x160 (case 2)
    virtual float DefaultRaiseLowerAmount() = 0;                            // vslot 0x178 GetDefaultTerrainRaiseLowerAmount (cases 3 / 4)
    virtual void ChangeTerrainLevel(bool raise, float amount) = 0;          // vslot 0x180 (cases 3 / 4)
    virtual bool TerrainTypeForBrush(int brush, std::uint32_t& out) = 0;    // vslot 0x1d0 GetBrushExemplarID (ApplyDefaultTerrainBrush)
};

// ---------------------------------------------------------------------------------------------------------------
// The window procedures and helper windows AddGUI constructs (0x1007892fc). Each interface names the recovered
// class the host allocates and the class's own virtual slots; the view only calls the members listed.
// ---------------------------------------------------------------------------------------------------------------
// cSC4NewsTickerWinProc (+0x450): the class virtuals are slots 7..13, so ShowTicker is +0x38 and HideTicker +0x40.
class INewsTickerWindow : public gz::cIGZWinProc {
public:
    virtual bool Init(gz::cIGZWinGen* window) = 0;      // cSC4NewsTickerWinProc::Init @ 0x10031bc44
    virtual void ShowTicker() = 0;                      // +0x38 @ 0x10031c644
    virtual void HideTicker() = 0;                      // +0x40 @ 0x10031c760
};
// cSC4MySimWinProc (+0x460). Port: the panel's window gets it for its procedure as it is, so it says itself what it takes without the city.
class IMySimWindow : public gz::cIGZWinProc, public platform::HearsInput {
public:
    virtual void Init() = 0;                            // @ 0x10031571e
    virtual void Show() = 0;                            // @ 0x10031b54a
    virtual void Hide() = 0;                            // @ 0x10031b4d8
};
// cSC4BudgetUIWinProc (+0x468): class virtuals 7..10 (+0x38 ShowWindow, +0x40 HideWindow, +0x48 Update,
// +0x50 IsVisible).
class IBudgetUIWindow : public cIGZUnknown {
public:
    virtual void Init() = 0;                            // @ 0x1002e7f18
    virtual void ShowWindow() = 0;                      // +0x38
    virtual void HideWindow() = 0;                      // +0x40
    virtual bool IsVisible() = 0;                       // +0x50
    // The balance-sheet window (cSC4BudgetUIWinProc +0x20 -> AsIGZWin); the advice links press its buttons.
    virtual cIGZWin* BalanceSheetWindow() { return nullptr; }
};
// cSC4GraphsViewWinProc (+0x488).
class IGraphsViewWindow : public gz::cIGZWinProc {
public:
    virtual bool Init() = 0;                            // @ 0x1002dffda
    virtual void ShowWindow() = 0;                      // @ 0x1002e2a7a
    virtual void HideWindow() = 0;                      // @ 0x1002e2ad2
    virtual bool IsVisible() = 0;                       // @ 0x1002e2b86
    virtual void ShowGraphType(std::uint32_t option) = 0;   // @ 0x1002e2b2e
};
// cSC4BuildingSelectWinProc (+0x490).
class IBuildingSelectWindow : public gz::cIGZWinProc {
public:
    virtual bool Init() = 0;                            // @ 0x100759328
    virtual void ShowWindow() = 0;
    virtual void HideWindow() = 0;
    virtual bool IsVisible() = 0;
};
// cSC4AdvisorPopupTracker (+0x4d0): the class virtuals are Init (+0x30) and Shutdown (+0x38). This is the
// object the port used to call the host's tool-tip manager (APT-6).
class IAdvisorPopupQueue : public cIGZUnknown {
public:
    virtual bool Init() = 0;                            // +0x30 @ 0x10032f38c
    virtual bool Shutdown() = 0;                        // +0x38 @ 0x10032f460
};
// SL::spCity vslot 0x288 (cSC4City::GetAdvisorSystem @ 0x100048914, the object at city +0x338 =
// cISC4AdvisorSystem) as the mayor sub-panel needs it: its class virtuals ShowAdvisorWindow (+0xd8),
// HideAdvisorWindow (+0xe0) and IsAdvisorWindowVisible (+0xe8).
class IAdvisorWindow : public cIGZUnknown {
public:
    virtual void ShowAdvisorWindow() = 0;               // @ 0x100297632
    virtual void HideAdvisorWindow() = 0;               // @ 0x10029764a
    virtual bool IsAdvisorWindowVisible() = 0;          // @ 0x100297618
};

// One building or earned vehicle of a catalog menu as plain values: the city's owner reads them, the windows' thread makes the item
// (built-in mod "simthread").
struct BuildingRow {
    int order = 0;                                   // the list's key
    std::uint32_t id = 0, icon = 0, cost = 0;        // the item's: a lot, or a vehicle's exemplar
    std::string name, description;
    bool enabled = false;
    std::uint32_t type = 0;                          // ours: a building's type
    std::string reason{};                             // ... and what a greyed one's description ends in
};

// The building menus as their buttons ask (DoTransportMenu, DoUtilitiesMenu, kCivicCatalogs): ours, "Search", lists what they all list.
struct BuildingMenu { std::uint32_t button = 0, include[4] = {}, exclude = 0, ordinance = 0, ordinanceExclude = 0; };
inline constexpr BuildingMenu kBuildingMenus[] = {
    {0x03, {0x1006}}, {0x34, {0x150b}}, {0x37, {0x1500, 0x1501}}, {0x38, {0x1502}}, {0x42, {0x1503, 0x1504, 0x1505, 0x1506}},
    {0x89dd5405, {0x1507}}, {0x09930709, {0x150a}},
    {0x29, {0x1300}}, {0x31, {}}, {0x299237bf, {0x130a}}, {0x2b730c5b, {}}, {0x6999bf56, {}}, {0xa99234a6, {0x1519}}, {0xe99234b3, {0x1508}},
    {0x40, {0x1402}, 0x1401}, {0x39, {0x1401}}, {0x35, {0x1400}, 0x1402, 0xe0d0722e, 0x6a650ffe},
};

// Ours, "Search": one read of what those menus list, made in parts by the city's owner.
struct SearchRead {
    std::vector<std::uint32_t> types;   // empty at the start: all of the city's
    std::size_t next = 0;               // the first of them not looked at yet
    std::vector<BuildingRow> rows;      // this part's
    bool Done() const { return next >= types.size(); }   // after a part
};

// Ours, the "Pick" key: what stands under the pointer as plain values, read by the city's owner.
struct Picked {
    enum Kind { kNone, kLot, kNetwork, kZone } kind = kNone;
    std::uint32_t id = 0;        // a lot's configuration (the menu item's number), a network's type, a zone's type
    int facing = 0;              // a lot's
    bool turningLane = false;    // a road's (mod "roadstyles")
    bool enabled = true;         // a lot: its menu item's; false with the item's name and its text, which ends in the reason
    int cellX = -1, cellZ = -1;        // what was read: the cell, its zone and its lot's configuration (0: none)
    std::uint32_t zone = 0, lot = 0;
    std::string name{}, text{};
};
// A network piece gives its first type; a building of the menus its lot, whatever zone its cells have; else a zoned cell (what grew on it too)
// its zone. networks: one bit for each type the piece has; zone: the cell's; lot: the menu item of the building that stands there, 0 without one.
Picked PickedOf(std::uint32_t networks, std::uint32_t zone, std::uint32_t lot, int facing);

// ---------------------------------------------------------------------------------------------------------------
// Everything the window reaches outside itself: one method per original call.
// ---------------------------------------------------------------------------------------------------------------
class IView3DWinHost {
public:
    virtual ~IView3DWinHost() = default;

    // --- SL globals
    virtual cIGZMessageServer2* MessageServer2() = 0;                 // SL::spMS2
    virtual std::uint8_t* Preferences() = 0;                          // SL::spPreferences (0x1734 bytes)
    // Port: a message whose handler shows the city's figures begins / ends: the getters answer from one copy, made at the beginning.
    virtual void FiguresNotice(bool begin) { (void)begin; }
    virtual bool CityExists() = 0;                                    // SL::spCity != nullptr
    virtual void HoldDataView(bool hold) { (void)hold; }              // port: the view manager's HoldView
    virtual void PostGameMessage(std::uint32_t type) = 0;             // SC4PostMessage2(type,0,0,0,0,null)
    // --- the notification helper at +0x1d0
    virtual INotificationHelper3D* NotificationHelper() = 0;
    // --- the framework command table (RZGetFramework vslot 0x28 -> service 0xeb903a32/iid 0xcb90253a)
    virtual void RegisterCommandTable() = 0;                          // ... RegisterCommands(kView3DCommandTable, 0x68)
    virtual void UnregisterCommandTable() = 0;                        // ... UnregisterCommands(kView3DCommandTable, 0x68)
    // --- SL::spCCM (the cheat-code manager)
    virtual void AddCheatCodeTarget(cIGZWin* target) = 0;             // vslot 0x28(target, 0)
    virtual void RemoveCheatCodeTarget(cIGZWin* target) = 0;          // vslot 0x30(target, 0)
    virtual bool RegisterCheatCode(std::uint32_t id, const char* text) = 0;   // vslot 0x18
    virtual bool UnregisterCheatCode(std::uint32_t id) = 0;                   // vslot 0x20
    virtual bool CheatCodeManagerPresent() = 0;                       // SL::spCCM != nullptr
    virtual bool LotPlopCheatsEnabled() = 0;                          // SL::spSC4 vslot 0xa8
    // --- key accelerator: exemplar 0x42e3ea4b then GZCOM create 0x42e967be / iid 0xe2c1b3c4
    virtual cIGZWinKeyAccelerator* CreateKeyAccelerator() = 0;
    // --- render properties (cSC4RenderProperties is recovered; these are the two instances)
    virtual cSC4RenderProperties* GlobalRenderProperties() = 0;       // SL::spRenderProperties
    virtual cSC4RenderProperties* AppRenderProperties() = 0;          // SL::spSC4 vslot 0x160
    virtual void SetScrollLightingHighlight() = 0;                    // lighting manager vslot 0x38 (0.1f, kColorYellow)
    virtual void RestoreLighting() = 0;                               // lighting manager vslot 0x40
    // --- limits taken from the app object
    virtual int VirtualZoomLimit() = 0;                               // SL::spSC4 vslot 0x130: null -> 5, else 5 - (byte 0xf10 == 0)
    virtual bool CityBeingObliterated() = 0;                          // SL::spSC4 vslot 0x138 (the new-city specification) -> +0x208 (its obliterated-city segment) != nullptr
    // --- objects Init creates and Shutdown tears down (each stands for one original call block)
    virtual cIGZUnknown* CreateProgressScreen(cIGZWin* parent, const cRZRect& area, bool flag) = 0;   // new cSC4ProgressScreen(area, flag)
    virtual void InitProgressScreen(cIGZUnknown* screen) = 0;         // cSC4ProgressScreen::Init @ 0x10032d23e
    virtual void SetProgressCaption(cIGZUnknown* screen, int id, const cIGZString& text) = 0;   // @ 0x10032d812
    virtual void ShutdownProgressScreen(cIGZUnknown* screen) = 0;     // @ 0x10032d0a8 + Release
    virtual void ShutdownValidationWindow(cIGZUnknown* window) = 0;   // +0x648 vslot 0x20 + Release
    virtual void ShutdownLotConfigurationEditors() = 0;               // +0x270 / +0x278 Shutdown + Release
    virtual void ShutdownModelMaker(cIGZUnknown* modelMaker) = 0;     // +0x190 Shutdown + Release
    // DoPreCityInit's model maker (+0x190): GZCOM create of cSC4ModelMaker (0xa9c741b3), AddRef'd, or null; then its Init.
    virtual cIGZUnknown* CreateModelMaker() = 0;
    virtual void InitModelMaker(cIGZUnknown* modelMaker) = 0;         // cSC4ModelMaker::Init
    virtual void ShutdownCameraObject(cIGZUnknown* camera) = 0;       // +0x178 cS3DCamera::Shutdown + Release
    // The view's animation tick manager (+0x170): DoPreCityInit makes one and Inits it (0x1007865fe, 0x100786644), Shutdown shuts it
    // down and releases it (0x100780c5c).
    virtual void StartAnimationTicks() = 0;
    virtual void StopAnimationTicks() = 0;
    // --- the animation recorder (cSC4WinAnimationRecorder, unrecovered)
    virtual bool UserDataDirectory(cIGZString& out) = 0;              // SL::UserDataDirectory @ 0x100040556
    virtual cIGZWin* CreateWinAnimationRecorder() = 0;                // new + ctor @ 0x1003728a4, AddRef'd
    virtual void RecorderSetAnimationOutputDirectory(cIGZWin* recorder, const cIGZString& directory, bool create) = 0;   // @ 0x1003754f2
    // --- SL::spCity / SL::spTerrain, reached by the mouse and tool paths
    virtual ICityMouseRouter* CityMouseRouter() = 0;                  // SL::spCity vslot 0x290
    virtual bool CanInvokeZoningTool() = 0;                           // SL::spCity vslot 0xb0 (0x100783d92)
    virtual ITerrainEditor* TerrainEditor() = 0;                      // SL::spTerrain
    virtual bool GraphicsSystemAllowsSelfScroll() = 0;                // SL::spGS IsFullScreenMode (i386 cIGZGraphicSystem vslot 0x30)
    virtual void RunChangeTerrainDialog(int& type) = 0;               // cSTEChangeTerrainUI @ 0x1007268f2 + DoDialog @ 0x10072690a
    // --- the four nSC4UI window-set helpers AddGUI runs around every script window (SC4UI.h is recovered; the
    // helpers go through the host so this file does not pull SC4UI.cpp and its whole UI chain into every link).
    virtual std::uint32_t GetWindowChildrenSet(cIGZWin* window, std::set<cIGZWin*>& children) = 0;   // @ 0x10030ae2d
    virtual std::uint32_t GetWindowChildrenNotInSet(cIGZWin* window, const std::set<cIGZWin*>& excluded,
                                                    std::set<cIGZWin*>& out) = 0;                    // @ 0x10030ae83
    virtual void AlignWindowSetToWindow(const std::set<cIGZWin*>& windows, cIGZWin* parent) = 0;      // @ 0x10030ad12
    virtual void ClearAcceptFocusFlagRecursive(cIGZWin* window) = 0;                                  // @ 0x10030b220
    // --- AddGUI's windows (0x1007892fc): one method per original construction / call block.
    // SC4CreateWindowFromScript(key, parent, id) @ 0x100039a9f: one reference on the window (null on failure).
    virtual cIGZWin* CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id) = 0;
    // SC4CreateWindowFromScript(key, parent, id, iid, out) @ 0x100039bf7: the window's `iid` view in `out`.
    virtual bool CreateWindowFromScript(const cGZPersistResourceKey& key, cIGZWin* parent, std::uint32_t id,
                                        std::uint32_t iid, void** out) = 0;
    // cSLBuffer(key, colorType, false) + its inner buffer (0x100043c72): one reference on the image, or null.
    virtual cIGZBuffer* LoadImageBuffer(std::uint32_t type, std::uint32_t group, std::uint32_t instance) = 0;
    // ReadTunableValues: SL::spRM GetResource(key, iid 0xa52160f5) -> the exemplar's properties for `read` (false when
    // absent), the application's ini path (SL::spSC4 vslot 0x74) and the framework's command line (vslot 0x54).
    virtual bool ReadExemplarProperties(const cGZPersistResourceKey& key, const std::function<void(const cISCPropertyHolder*)>& read) {
        (void)key; (void)read; return false;
    }
    virtual void AppIniFilePath(cIGZString& out) { (void)out; }
    virtual cIGZCmdLine* CommandLine() { return nullptr; }
    // GZCOM()->CreateInstance(exemplar 0x22ecfc47, iid cIGZWin / 0x22ba0121) @ 0x100789464: the toolbar button.
    virtual cIGZWin* CreateToolbarButton() = 0;
    // GZCOM()->CreateInstance(exemplar 0xca5d3294, iid 0xca5d3290) @ 0x10078a63d: the compass / alert border.
    virtual cIGZWin* CreateCompassWindow() = 0;
    // cSLString(group, instance, true) @ 0x1001215e4 (the toolbar button's tip text).
    virtual void LocalisedString(std::uint32_t group, std::uint32_t instance, cRZString& out) = 0;
    // new cSC4PanelUIWinProc @ 0x1003585ba (+ AddRef).
    virtual gz::cIGZWinProc* CreatePanelUIWinProc() = 0;
    // new cSC4NewsTickerWinProc @ 0x10031ba2c (+ AddRef).
    virtual INewsTickerWindow* CreateNewsTickerWinProc() = 0;
    // new cSC4MySimWinProc(panel) @ 0x10031552c (+ AddRef).
    virtual IMySimWindow* CreateMySimWinProc(gz::cIGZWinGen* panel) = 0;
    // new cSC4BudgetUIWinProc @ 0x1002e476c (+ AddRef).
    virtual IBudgetUIWindow* CreateBudgetUIWinProc() = 0;
    // new cSC4GraphsViewWinProc(window) @ 0x1002dfc9c (+ AddRef).
    virtual IGraphsViewWindow* CreateGraphsViewWinProc(cIGZWin* window) = 0;
    // new cSC4BuildingSelectWinProc(window) @ 0x10075913c (+ AddRef).
    virtual IBuildingSelectWindow* CreateBuildingSelectWinProc(cIGZWin* window) = 0;
    // new cSC4AdvisorPopupTracker @ 0x10032f2ac (+ AddRef).
    virtual IAdvisorPopupQueue* CreateAdvisorPopupTracker() = 0;
    // new cSC4CompassWinProc @ 0x10032ef20 + gen->SetWinProc(proc) @ 0x10078a76b.
    virtual void AttachCompassWinProc(gz::cIGZWinGen* window) = 0;
    // new cSC4WinCalloutBox @ 0x1003c5f5c (+ AddRef): the cursor-text box at +0x5d0.
    virtual cISC4WinCalloutBox* CreateCalloutBox() = 0;
    // new cGZWinBMP @ 0x1003304ec (+ AddRef): the cost indicator's text window at +0x5c8.
    virtual gz::cIGZWinBMP* CreateWinBMP() = 0;
    // cSC4WinMapView::InitWindow @ 0x10035266e on the map view window (the original passes window - 0x10).
    virtual void InitMapView(cIGZWin* window) = 0;
    // cRZKeyboard::IsKeyDownNowStatic @ 0x100241b76 (DoPanelCommandGUI's modifier test).
    virtual bool IsKeyDownNow(std::uint32_t key) = 0;
    // SL::spCommandServer vslot 0x98 ExecuteCommand(id, 0, 0) (the panel buttons' commands).
    virtual void ExecuteCommand(std::uint32_t command) = 0;
    virtual void AfterButtonActivated() {}   // the city-service tail of HandleButtonActivated (SL::spCity vslot 0x290 -> vslot 0x70), not modelled
    virtual void AlignWindowToWindow(std::uint32_t windowId, std::uint32_t childId, std::uint32_t alignId) {}   // nSC4UI @ 0x10030aaaa
    virtual cSC4ViewInputControl* CreateQueryTool(int type, std::uint32_t tipPeriod) { return nullptr; }   // cSC4ViewInputControlQuery @ 0x1002c1fcc
    // --- the city menus (DoDayNightMenu / DoLandscapeMenu / DoDisasterCopingMenu / DoVehicleMenu / DoTransportMenu / DoUtilitiesMenu)
    // SL::sp24HourClock vslot 0xe8(1), then vslot 0x28(mode) when mode >= 0, then the clock's vslot 0x30 into the preference byte that
    // SL::spSC4 vslot 0x130 returns (DoDayNightMenu @ 0x10078ca8c).
    virtual void SetDayNightMode(int mode) { (void)mode; }
    virtual void ReconcileTerrainEdges() {}                            // SL::spTerrain vslot 0x2c8(1, 1, 1): ReconcileEdgesWithNeighboringCities
    virtual void GoToNextDisaster() {}                                 // SL::spCity vslot 0x240 (disaster layer) -> vslot 0x58
    virtual cSC4ViewInputControl* CreateDispatchTool(int type) { (void)type; return nullptr; }   // new cSC4ViewInputControlDispatch(type) @ 0x1003c25ec
    virtual cSC4ViewInputControl* CreateNetworkTool(int type) { (void)type; return nullptr; }    // new cSC4ViewInputControlNetworkTool(type) @ 0x10038df4c
    // --- ProcessCommand (0x10078e2e0) / InvokeCatalogItemCommand (0x10078410a): the tools and dialogs they create, the app requests
    virtual ISimulatorPauseSink* Simulator() { return nullptr; }                       // SL::spSimulator (DoPostCityInit keeps it at +0x238)
    virtual cSC4ViewInputControl* CreateDemolishTool() { return nullptr; }             // new cSC4ViewInputControlDemolish @ 0x1003cb99c
    virtual cSC4ViewInputControl* CreateSignTool() { return nullptr; }                 // new cSC4ViewInputControlSignTool @ 0x1006ca19c
    virtual cSC4ViewInputControl* CreateLabelTool() { return nullptr; }                // new cSC4ViewInputControlLabelTool @ 0x1006c869c
    virtual cSC4ViewInputControl* CreateSignLabelDemolishTool() { return nullptr; }    // new cSC4ViewInputControlSignLabelDemolish @ 0x1006c9a8c
    virtual cSC4ViewInputControl* CreateObliterateCityTool() { return nullptr; }       // new cSC4ObliterateCity @ 0x100376d2c
    virtual cSC4ViewInputControl* CreateFloraTool(std::uint32_t type) { (void)type; return nullptr; }          // cSC4ViewInputControlFlora @ 0x1003b6e6e
    virtual cSC4ViewInputControl* CreateNetworkIntxTool(std::uint32_t type) { (void)type; return nullptr; }    // cSC4ViewInputControlNetworkIntxTool @ 0x10038ea4c
    // cSC4ViewInputControlPlaceLot(0, lot, 0, false) @ 0x1003bb93c. Ours: facing, the way it is turned at first (0 as the original)
    virtual cSC4ViewInputControl* CreatePlaceLotTool(std::uint32_t lot, int facing) { (void)lot; (void)facing; return nullptr; }
    // Ours: what the query tool would find at this place of the view, and for a lot its building's row of the menus (the city's owner).
    virtual Picked PickedAt(int x, int y) { (void)x; (void)y; return {}; }
    // the LotPlop (kind 0) / BuildingPlop (kind 1) cheats: cSC4ViewInputControlPlaceLot(kind, 0, 0, false), the pick dialog picks
    virtual cSC4ViewInputControl* CreatePlopTool(int toolKind) { (void)toolKind; return nullptr; }
    virtual cSC4ViewInputControl* CreateGameOfLifeTool() { return nullptr; }          // new cSC4ViewInputControlGameOfLife @ 0x00238b88
    virtual cSC4ViewInputControl* CreateTollBoothTool() { return nullptr; }           // new cSC4ViewInputControlTollBooth @ 0x004950dc
    // RZ::WM() cursor position in the view's coordinates, true when the window under it (GetChildWindowForCursorPosRecursive) is the view
    virtual bool CursorOverView(cIGZWin* view, int& x, int& y) { (void)view; (void)x; (void)y; return false; }
    // cSC4View3DWin::InvokeDisaster @ 0x100783e2a (i386 0x00521612): the menu item's tool becomes the view's current one
    virtual void InvokeDisaster(cSC4View3DWin& view, std::uint32_t type) { (void)view; (void)type; }
    virtual bool FocusVehicle(std::uint32_t vehicle) { (void)vehicle; return false; }  // the 0x0bb2e43e catalog branch (vehicle managers + CSI vslot 0xb8)
    virtual void RunPreferencesDialog(int which) { (void)which; }                      // 0 game, 1 video, 2 audio: new + DoModalWin + SetFocus
    virtual void ShowSnapshotAlbum(cIGZWin* parent) { (void)parent; }                  // cSC4WinSnapshotTaker::ShowSnapshotAlbum @ 0x1003a15f2 + DoModalWin
    virtual void CreateSnapshotTaker(cIGZWin* parent) { (void)parent; }                // cSC4WinSnapshotTaker::CreateWinSnapshotTaker @ 0x1003a0c84
    virtual void RequestSaveCity(bool announce, bool alternate) { (void)announce; (void)alternate; }   // SL::spSC4 vslot 0x48
    virtual bool SavesBeside() { return false; }   // port: that save is the simulation thread's, and to ask for it needs no city (either thread; that one with the city)
    virtual void RequestGoToRegionView(bool ask) { (void)ask; }                        // SL::spSC4 vslot 0x60
    virtual void RequestQuit(bool ask, bool save) { (void)ask; (void)save; }           // SL::spSC4 vslot 0x50
    virtual bool AnimationSystemPaused() { return false; }                             // SL::ATM() vslot 0x68
    virtual void PauseAnimationSystem(bool pause) { (void)pause; }                     // SL::ATM() vslot 0x60
    virtual void StepAnimationSystem() {}                                              // SL::ATM() vslot 0x80
    virtual void ToggleSignsAndLabels() {}                                             // SL::spPropDeveloper vslot 0x48
    virtual bool CitySituationIndicatorVisible() { return false; }     // SL::spCity vslot 0x188 -> GetCSIVisible (vslot 0xf0)
    virtual void SetCitySituationIndicatorVisible(bool visible) { (void)visible; }   // -> SetCSIVisible (vslot 0xe8)
    virtual void ShowMyStreetSim() {}                                  // SL::spAdvisorSystem GetAdvisor(0x1e) as cISC4MyStreetSim -> vslot 0x28
    virtual bool OrdinanceOn(std::uint32_t ordinance) { (void)ordinance; return false; }   // SL::spOrdinanceSim vslot 0x40 IsOrdinanceOn
    // --- DoMessage(cIGZMessage2*)'s unrecovered helpers (each one the view's member of the same name runs)
    virtual void PreCityInit() {}                                       // DoPreCityInit (the camera, the renderer: the native view builds them)
    virtual void PostCityInit() {}                                      // DoPostCityInit
    virtual void ShowTipOfTheDay() {}                                   // cSC4TipOfTheDayWinProc::DoModelessWin, unless shown already
    // DoLoad / DoSave: the view's camera control, 3D render, model maker and simulator (+0xfc / +0x100 / +0x104 / +0x16c in the
    // original, which reads the saved references straight into those pointers). Loaded: each as its QueryInterface answered
    // its id (0xc9c628ec / 0xe9c622d8 / 0xa9c741b3 / 0x8695664e) or null; the host owns the references. To save: the live
    // objects as serializables (borrowed); false when the view has none yet.
    virtual void ViewObjectsLoaded(void* camera, void* render, void* modelMaker, void* simulator) {
        (void)camera; (void)render; (void)modelMaker; (void)simulator;
    }
    virtual bool ViewObjectsToSave(cIGZSerializable*& camera, cIGZSerializable*& render, cIGZSerializable*& modelMaker,
                                   cIGZSerializable*& simulator) {
        camera = render = modelMaker = simulator = nullptr;
        return false;
    }
    virtual void ClockChanged(std::uint32_t hour, std::uint32_t minute) {
        (void)hour;
        (void)minute;
        SC4_UNWIRED("IView3DWinHost::ClockChanged: the view's 24-hour clock update is not wired (Update24HourClock 0x100788912)");
    }   // Update24HourClock
    // DoPostCityInit's Update24HourClock arguments: SL::sp24HourClock vslot 0x50 GetHour and vslot 0x68 GetMinute (0x1007868f5..0x10078690c);
    // false when there is no clock.
    virtual bool ClockTime(std::uint32_t& hour, std::uint32_t& minute) { (void)hour; (void)minute; return false; }
    virtual void AmbientLightChanged() { SC4_UNWIRED("IView3DWinHost::AmbientLightChanged: ambient light level update not wired (UpdateAmbientLightLevel 0x100788bfc)"); }                               // UpdateAmbientLightLevel
    virtual void MayorRatingChanged() {}                                // UpdateMayorRatingBar
    // The mission status panel's reads (Show/UpdateMissionStatusPanel, UpdateMissionProgress): SL::spCity vslot 0x188
    // (GetCitySituationManager); false when there is none. Then the manager's GetActiveSituation, GetCurrentTimeLimitSeconds,
    // GetCurrentTimeRemainingSeconds, and the active situation's GetSuccessConditionText + GetProgressText(GetCurrentTargetIndex).
    struct MissionPanelState {
        bool active = false;              // GetActiveSituation() != null
        float timeLimitSeconds = 0.0f;
        float timeRemainingSeconds = 0.0f;
        bool hasCondition = false;        // GetSuccessConditionText answered true
        cRZString condition;
        cRZString progress;               // GetProgressText(GetCurrentTargetIndex())
    };
    // Port: the first three as the shown city has them; the two texts (one runs a script) are read from the city.
    virtual bool MissionPanelStateNow(MissionPanelState& out) { (void)out; return false; }
    virtual void MissionPanelTexts(MissionPanelState& out) { (void)out; }
    // AddBackgroundImageToRenderer's services: the app's plug-in folder (cISC4App vslot 0xd4 GetPluginDirectory) and a picture
    // loaded as color type 8 (the view's image factory, i386 +0x168 vslot 0x10); a counted reference, null when it fails.
    virtual void PluginDirectory(cRZString& out) { out = cRZString(""); }
    virtual cIGZBuffer* LoadBackgroundImage(const cRZString&) { return nullptr; }
    // --- HandleButtonActivated's services
    virtual void PlayUISound(std::uint32_t sound) { (void)sound; }      // SL::spSS vslot 0x50(1, sound, 0, 0, 0) (AddRef / Release around it)
    virtual bool SignsAndLabelsVisible() { return true; }               // SL::spPropDeveloper vslot 0x50 AreSignsAndLabelsVisible
    // Port: a city's windows are about to be made: the height of the look "Modern"'s bar for them (app/UiPlaces.h), 0 without it.
    virtual int StartLowBar(int viewWidth, int viewHeight) { (void)viewWidth, (void)viewHeight; return 0; }
    // SL::spCity vslot 0x290 (tutorial system) vslot 0x40 (running) -> vslot 0x78(catalog): the tutorial follows an opened catalog
    // true while a tutorial runs (it takes the palette: no remembered item is run again)
    virtual bool TutorialCatalogOpened(cISC4WinCatalogView* catalog) { (void)catalog; return false; }
    // SL::spVehicleManager / spAircraftManager / spWatercraftManager (0 / 1 / 2): the earned-vehicle catalogs' source
    // (AddAutomataToItemList 0x100790e52, which makes the items; here their values). The city's owner's; nothing without the manager.
    virtual std::optional<std::vector<BuildingRow>> VehicleRows(int which) { (void)which; return {}; }
    // AddBuildingsToItemList (0x100791d86): the native host reads the buildings. BuildingRows is the city's owner's;
    // RewardsUnlocked, the view's +0x456 byte or the mod that does the same, is asked at the click.
    virtual bool RewardsUnlocked() { return false; }
    virtual std::vector<BuildingRow> BuildingRows(const std::set<std::uint32_t>& include, const std::set<std::uint32_t>& exclude,
                                                  bool rewardsUnlocked, const submenus::Request& request) {
        (void)include; (void)exclude; (void)rewardsUnlocked; (void)request;
        return {};
    }
    // Ours, "Search": the next part of `read` (the city's owner's), and the small window that shows it (the windows' thread's).
    virtual void SearchRows(SearchRead& read, bool rewardsUnlocked) { (void)read; (void)rewardsUnlocked; }
    virtual void OpenSearch(cSC4View3DWin& view) { (void)view; }
    // Ours, "Figures" (app/NativeFigures.h): the N key, and a city view that is up.
    virtual void ToggleFigures(cSC4View3DWin& view) { (void)view; }
    virtual void RestoreFigures(cSC4View3DWin& view) { (void)view; }
    // cSC4View3DWin::DoEstablishCityDialog @ 0x10078ff30: the modal city dialog (the native host builds it).
    virtual bool ShowEstablishCityDialog() = 0;
    // SL::spCity vslot 0x240 (cSC4City::GetDisasterLayer) -> the disaster layer's vslot 0x50 (IsADisasterOngoing).
    virtual bool DisasterAlertActive() = 0;
    // SL::spCity vslot 0x188 (cSC4City::GetCitySituationManager) -> the manager's vslot 0x30 (GetActiveSituation) is non-null.
    virtual bool SituationAlertActive() = 0;
    // SL::spSimulator vslot 0x78 (IsPaused).
    virtual bool SimulatorPaused() = 0;
    // SL::spGS vslot 0x20 @ 0x10078a53c: a graphics buffer for the cost indicator (+0x5c0), or null.
    virtual cIGZBuffer* CreateImageBuffer() = 0;
    // SL::spCity vslot 0x288 (cSC4City::GetAdvisorSystem): the mayor sub-panel's advisor window.
    virtual IAdvisorWindow* AdvisorWindow() = 0;
    // --- the input tools the mouse / tool invokers construct (each is one "new cSC4ViewInputControl*" block)
    virtual cSC4ViewInputControl* CreateZoningTool(std::uint32_t type) = 0;                 // cSC4ViewInputControlZone @ 0x1003c38fc
    virtual cSC4ViewInputControl* CreateTerrainScrubberTool(std::uint32_t type, bool flag) = 0;   // @ 0x100395cac
    virtual cSC4ViewInputControl* CreateLevelTerrainTool() = 0;                             // @ 0x1003b74d4
    virtual cSC4ViewInputControl* CreateCityScrollTool() = 0;                               // cSC4ViewInputControlCityScroll @ 0x1002c13a2
    virtual void CityScrollSetMouseScroll(cSC4ViewInputControl* tool, int x, int y) = 0;    // @ 0x1002c1930
    // --- SL::spSS + SL::spViewUtilities + cSC4AudioSoundManager: the global terrain tool's sound (0x100784a1e)
    virtual void PlayGlobalTerrainEffectSound() = 0;
    // --- SL::TerrainView() (cSTETerrainView3D, recovered in parallel): the contour display layer
    virtual int AddContourCallback() = 0;              // TerrainView()->Layer(0)->vslot 0x40(0x7f94205)
    virtual void RemoveContourCallback(int handle) = 0;   // TerrainView()->Layer(0)->vslot 0x78(handle)
    // --- SL::spViewUtilities->ProjectPointToViewportCoordinates2D @ 0x100173a1a; false without the global
    virtual bool ProjectPointToViewport(cS3DVector3& point) = 0;
    // --- per frame / per message
    virtual bool PopupModalDialogsSafe() = 0;                         // SC4GetPopupModalDialogsSafe
    // Port: work on the city that a paint asks for: made at once, or (built-in mod "simthread") later (platform::AskCity).
    virtual void AskCity(std::function<void()> call) { call(); }
    // Port (built-in mod "simthread"): this paint has not the city, so nothing of the view may move in it but what ScrollView moves: the
    // drawing's own view (cSC43DRender::ScrollView), while ScrollsFreely.
    virtual bool PaintsFreely() { return false; }
    virtual bool ScrollsFreely() { return false; }
    virtual bool ScrollView(float, float) { return false; }
    virtual int DrawnZoom() { return 0; }   // its zoom level, without the city
    virtual void BringClipboard() {}   // the main thread: the clipboard's text goes ahead of the key that pastes it
    // A zoom or a rotation that the player asks for is made by the simulation thread's next step, and no picture waits for it
    // (cSC43DRender::AskView). AskedView: the newest view, its zoom the virtual one; false: it is made at once. Also asked by the simulation
    // thread, for a key that it got with the tools' events.
    virtual bool AskedView(int&, int&) { return false; }
    virtual void AskView(int, int) {}
    virtual int NewestZoom() { return 0; }                   // its zoom, also where a zoom is made at once: for what shows it without the city
    virtual void ViewPlace(platform::ToolEvent&) {}          // notes the caller's view in a mouse event (platform::ToolEvent::view)
    virtual void DrawnNear(platform::ToolEvent&) {}          // what moves near a mouse event, where the picture has it (ToolEvent::drawn)
    virtual bool ShowsCityView() { return true; }   // the picture's zoom and rotation are the city's (not while an asked view is on its way)
    virtual bool ViewWaits() { return false; }      // one that was asked for is not shown yet, and its picture comes (not in a draw pause)
    virtual bool AwaitsPicture() { return false; }  // after a load: the first is not shown yet, and it comes
    // Port: the built-in mod "viewmovesim" is on: a scroll or a camera move leaves the simulator running (zooming and
    // rotating still pause it).
    virtual bool KeepSimulatorRunningWhileViewMoves() { return false; }
    // native: the "Terraforming in Mayor Mode" Cheats row: the God Mode button opens the whole god panel in an established
    // city, as the shipped Shift + Ctrl + Alt click does
    virtual bool MayorModeTerraforming() { return false; }
    // Port: the built-in mod "moderncamera" is on: the wheel zooms smoothly and a middle-button drag tilts the view
    // (sc4/ModernCamera.h).
    virtual bool ModernCameraOn() { return false; }
    virtual bool AskCamera(const sc4::moderncamera::Ask& ask) { (void)ask; return false; }   // with "simthread", as AskView: true: the next step does it
    // The city terrain's lowest and highest altitude (cSTETerrain +0x90 / +0x94); false without a terrain.
    virtual bool TerrainHeightRange(float& low, float& high) { (void)low; (void)high; return false; }
    virtual bool PopupModalDialogsEnabled() = 0;                      // SC4GetPopupModalDialogsEnabled
    virtual std::uint32_t DoAnimationTick() = 0;                      // SL::ATM() (+0x170) vslot 0x48
    virtual bool FilterUiCommandMessage(cGZMessage& message) = 0;     // nsSC4TutorialSystem @ 0x10006008e (true = keep it)
    virtual bool HandleUrl(cIGZString* link) = 0;                     // cSC4HTMLLinkHandler::DoURL @ 0x1001f22b6
    virtual void ProcessCheatCode(std::uint32_t id, const char* cmdLine) = 0;   // @ 0x10078526a (takes a cRZCmdLine)
    virtual void InvokeCatalogItemCommand(std::uint32_t item, std::uint32_t param, bool flag) = 0;   // @ 0x10078410a
    // spCommandServer vslot 0x28 + three empty parameters + vslot 0x98 ExecuteCommand (0x100784f1e).
    // Windows 0x007f3f58..0x007f3ff5: the command with the accelerator's three parameters appended (uint32 variants) to a set
    // from the command server (vslot 0x14), executed with no output set.
    virtual void ExecuteAcceleratorCommand(std::uint32_t command, std::uint32_t param1, std::uint32_t param2, std::uint32_t param3) = 0;
    virtual void Update24HourClockHover() = 0;                        // @ 0x1007858a2
    // Writes the animation tick's time into the draw context (+0x1c).
    virtual void SetDrawContextFrameMarker(void* drawContext, std::uint32_t frame) = 0;
    // --- service locator (src/sc4/ServiceLocator.cpp)
    virtual void OnView3DCreate(cISC4View3DWin* view) = 0;            // SL::OnView3DCreate  @ 0x100040fec
    virtual void OnView3DShutdown() = 0;                              // SL::OnView3DShutdown @ 0x10004107c
    virtual void OnView3DInit() = 0;                                  // SL::OnView3DInit (DoPreCityInit, after the model maker)
    // --- the panel refresh functions (UpdateCityName / UpdatePopulation / UpdateDayNightButtons / RemoveGUI)
    virtual void GetCityName(cIGZString& out) = 0;                    // SL::spCity vslot 0x60 (0x100787032)
    virtual bool CityEstablished() { return false; }                  // the city's GetEstablished (Windows 0x007ed32a: SL::spCity vslot 0x58)
    virtual int VisualTimeMode() = 0;                                 // SL::sp24HourClock vslot 0x30 (0x10078aa70)
    virtual int CityPopulation() = 0;                                 // SL::spResidentialSim vslot 0x80 (0x100787fca)
    virtual std::int64_t CityFunds() = 0;                             // SL::spCity vslot 0x1a0 -> vslot 0x30 (0x1007887f6)
    virtual void FormatNumber(std::int64_t value, cIGZString& out) = 0;   // RZ::LM() string 0 vslot 0x90 (0x100788046)
    virtual void MakeMoneyString(std::int64_t value, cIGZString& out) = 0;   // SC4MakeMoneyString @ 0x1000392b0
    // UpdateSimulationClock (0x100787e12): the simulator's date (+0x238 vslot 0x30 -> day 0x78 / month 0xb8 / year 0x68) and
    // its start date (SL::spSimulator vslot 0x28), then RZ::LM() vslot 0x50 formats day, month and the year since the start.
    virtual bool SimulationDate(int& day, int& month, int& year, int& startYear) { (void)day; (void)month; (void)year; (void)startYear; return false; }
    virtual void FormatDate(int day, int month, int year, cIGZString& out) { (void)day; (void)month; (void)year; (void)out; }
    virtual std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) = 0;   // RZ::GS() vslot 0x118
    virtual cIGZFont* WindowFont(std::uint32_t id) { (void)id; return nullptr; }   // RZ::WCM() vslot 0x28 (borrowed)
    virtual bool BudgetDialogOpen(cIGZUnknown* dialog) = 0;               // cSC4BudgetUIWinProc vslot 0x50 (0x10078883e)
    virtual void RefreshBudgetDialog(cIGZUnknown* dialog) = 0;            // cSC4BudgetUIWinProc vslot 0x48 (0x100788846)
    // --- the four window procedures RemoveGUI shuts down through their own Shutdown (the fifth, the panel UI
    // procedure, has none: cSC4PanelUIWinProc only has its destructor).
    virtual void ShutdownNewsTickerWinProc(cIGZUnknown* proc) = 0;    // cSC4NewsTickerWinProc::Shutdown @ 0x10031c016
    virtual void ShutdownMySimWinProc(cIGZUnknown* proc) = 0;         // cSC4MySimWinProc::Shutdown     @ 0x100315eb2
    virtual void ShutdownBudgetUIWinProc(cIGZUnknown* proc) = 0;      // cSC4BudgetUIWinProc::Shutdown  @ 0x1002e4872
    virtual void ShutdownGraphsViewWinProc(cIGZUnknown* proc) = 0;    // cSC4GraphsViewWinProc::Shutdown @ 0x1002dfdc0
    virtual void ShutdownBuildingSelectWinProc(cIGZUnknown* proc) = 0;   // cSC4BuildingSelectWinProc::Shutdown @ 0x100759232
};
IView3DWinHost* View3DWinHost();
void SetView3DWinHost(IView3DWinHost* host);

// ---------------------------------------------------------------------------------------------------------------
// cSC4View3DWin
// ---------------------------------------------------------------------------------------------------------------
// One entry of the list at +0x5d8 (SetCursorText / CursorTextChanged / ClearCursorText). The original's
// list node spends +0 / +8 on the links, so the record starts at +0x10: key, order, the two strings and the
// icon. The list is kept in the original's own order (the insert only scans from the back, 0x10079140a).
struct CursorTextInfo {
    std::uint32_t key = 0;          // +0x10
    std::uint32_t order = 0;        // +0x14
    cRZString line1;                // +0x18
    cRZString line2;                // +0x40
    int icon = 0;                   // +0x68 (1 = the +0x5f0 image)
};

class cSC4View3DWin : public cISC4View3DWin, public cIGZMessageTarget2, public cIGZWinMessageFilter, public cGZWin, public platform::ListenerNeeds, public platform::HearsInput {
public:
    explicit cSC4View3DWin(cIGZWinMgr* mgr);             // @ 0x10077efc2
    const std::list<CursorTextInfo>& CursorTextEntries() const { return cursorText_; }   // read-only view for kit reports
    ~cSC4View3DWin() override;                          // @ 0x10077f6f6 (+0x10077fb8e alias, +0x10077fba6 deleting, thunks)

    bool QueryInterface(std::uint32_t iid, void** out) override;   // @ 0x10078145a
    std::uint32_t AddRef() override { return cGZWin::AddRef(); }   // @ 0x1007814d6
    std::uint32_t Release() override { return cGZWin::Release(); } // @ 0x10078150a

    bool DoMessage(cGZMessage& message) override;                  // @ 0x100784ca4
    bool DoMessage(cIGZWin* window, cGZMessage& message) override; // @ 0x10078af10
    bool DoMessage(cIGZMessage2* message) override;                // @ 0x100785a5e (PARTIAL)
    Need Needs(cIGZMessage2* message) const override;              // port: the city for none
    bool Init() override;                                          // @ 0x10077fbe2
    bool Shutdown() override;                                      // @ 0x100780992
    bool GZPaint() override;                                       // @ 0x100781590

    // DoPreCityInit / DoPostCityInit (0x10078616c / 0x1007867d8) leave the camera, camera control and renderer to the host, which
    // builds them and attaches them here, then enables painting (the last step of the second).
    void AttachRenderStack(IRenderer3D* renderer, cIGZUnknown* camera, cSC4CameraControl* control);   // host-built render stack
    void EnablePainting(bool enable) { paintEnabled_ = enable; }

    // --- cISC4View3DWin (group +0)
    cIGZWin* AsIGZWin() override;                                  // @ 0x10078153e
    void* GetRenderer() override;                                  // @ 0x100781548
    cIGZUnknown* GetModelMaker() override;                         // @ 0x100793ab0
    cIGZUnknown* GetViewManager() override;                        // @ 0x100781556
    // Port: the same, borrowed and without counting a reference, for a tool on the simulation thread (mod "simthread").
    cISC4ViewManager* DataViews() const;
    bool SetZoom(int zoom) override;                               // @ 0x100781e1a
    bool ZoomIn() override;                                        // @ 0x100781fce
    bool ZoomOut() override;                                       // @ 0x100782014
    bool SetZoomLimits(int minZoom, int maxZoom) override;         // @ 0x100781e64
    bool CanZoomIn() override;                                     // @ 0x100781ef2
    bool CanZoomOut() override;                                    // @ 0x100781f18
    bool SetRotation(int rotation) override;                       // @ 0x100781f3e
    bool RotateLeft() override;                                    // @ 0x100781f6e
    bool RotateRight() override;                                   // @ 0x100781f9e
    bool SetZoomAndRotation(int zoom, int rotation) override;      // @ 0x10078205a
    // ProcessCommand (0x10078e2e0): the camera commands (keyboard scrolling, the one-step scrolls, zoom, rotation), the
    // tool commands and the game speed; see ProcessViewCommand.
    bool ProcessCommand(std::uint32_t command, cIGZCommandParameterSet& in, cIGZCommandParameterSet& out) override;
    // ProcessCommand without parameter sets (the buttons' commands): the bool parameters read false, the item parameter 0.
    bool ProcessViewCommand(std::uint32_t command, bool param0 = false, bool param1 = false, std::uint32_t item = 0);
    void ObliterateCity();                                         // @ 0x10078fe78
    void GetCurrentViewFilterInfo(cSC4ViewFilterInformation& out) override;   // @ 0x1007820a4
    bool SetCurrentViewFilterInfo(cSC4ViewFilterInformation& info) override;  // @ 0x1007820ba
    void GetCurrentViewLevelInfo(cSC4ViewLevelInformation& out) override;     // @ 0x100782230
    void SetCurrentViewLevelInfo(cSC4ViewLevelInformation& info) override;    // @ 0x10078223e
    std::uint32_t GetCurrentViewLevel() override;                  // @ 0x10078235c
    void SetCurrentViewLevel(std::uint32_t level) override;        // @ 0x100782368
    cSC4ViewInputControl* GetCurrentViewInputControl() override;   // @ 0x100782390
    bool SetCurrentViewInputControl(cSC4ViewInputControl* control, int operation) override;   // @ 0x1007823ae
    bool RemoveCurrentViewInputControl(bool keepCursor) override;  // @ 0x100782660
    bool RemoveAllViewInputControls(bool keepCursor) override;     // @ 0x100782790
    // Port (autosave): the tools are shut down for the save, as a save does, and started again after it. A tool that
    // cannot start again is removed.
    void SuspendViewInputControls();
    void ResumeViewInputControls();
    bool AddPersistentViewInputControl(cSC4ViewInputControl* control) override;      // @ 0x1007827b8
    bool RemovePersistentViewInputControl(cSC4ViewInputControl* control) override;   // @ 0x10078283e
    bool RemoveAllPersistentViewInputControls() override;          // @ 0x1007828c6
    cIGZWinKeyAccelerator* GetKeyAccelerator() const override;     // @ 0x100781ab2
    void SetKeyAccelerator(cIGZWinKeyAccelerator* accelerator) override;   // @ 0x100781ac0
    void SetScrolling(bool scrolling, float angle, float speed) override;   // @ 0x100781b06
    bool ScrollStop() override;                                    // @ 0x100781cb4
    void KillKeyboardScrolling() override;                         // @ 0x100781cee
    bool PickTerrain(int x, int y, float* out, bool arg4) override;         // @ 0x10078292c
    bool PickOccupant(int x, int y, cISC4Occupant*& out) override;          // @ 0x100782962
    void DisplayTerrainPickDebugString(int x, int y) override;              // @ 0x100783d74
    bool GetTerrainQueryEnabled() override;                        // @ 0x100783d7a
    void SetErrorReportString(const char* text) override;          // @ 0x100781454
    bool GetGlobalEffectTriggerState(std::uint32_t effectId) override;      // @ 0x100792974
    void AssertGlobalEffectTrigger(std::uint32_t effectId) override;        // @ 0x10079299e
    void RetractGlobalEffectTrigger(std::uint32_t effectId) override;       // @ 0x100792a6c
    cIGZUnknown* GetCoverageHelper() override;                     // @ 0x100793ad2
    std::uint32_t GetLastSelectedBuilding() override;              // @ 0x100793ae0
    std::uint32_t GetLastSelectedLot() override;                   // @ 0x100793afa
    void SetLastSelectedBuilding(std::uint32_t building) override; // @ 0x100793b14
    void SetLastSelectedLot(std::uint32_t lot) override;           // @ 0x100793b28

    // --- port (built-in mod "simthread", platform/ToolEvents.h): the mouse over the city, no button down or the left one
    bool InputFree(const cGZMessage& message) const override;   // its own mouse messages (gz/Win.h)
    bool KeyFree(const cGZMessage&) const override { return true; }   // a key or a character, by the tools' queue
    bool HearsFree(const cGZMessage& message) const override;   // those it filters
    int NewestZoom() const;      // port: the virtual zoom, with the city or without
    void CentreOn(int x, int y);   // port: the right click's work
    bool ToolsDownR(int x, int y, std::uint32_t modifiers);   // ... and what the tools hear of that button; true: one took it
    void ToolsUpR(int x, int y, std::uint32_t modifiers);
    void CentreOnGround(int x, int y);   // ... and the key's
    bool SeesCityView() const;   // port: a mouse event made now picks what the player sees
    bool PressWaits(const cGZMessage& message, double waitedMs);   // ... and a click in it (InputMouse's form) is held until it does (the main thread)
    void EndPress(const cGZMessage& up);               // ... a release behind one that is given up for a dialog
    void LosePress(bool left, bool right) {            // ... and presses that are, whose releases are still to come
        if (left) press_ = Press::Lost;
        if (right) draggedPastDeadZone_ = true;        // that one centres nothing
    }
    bool Centres(std::uint32_t modifiers) const { return (modifiers & 7) == 0 && !draggedPastDeadZone_; }   // the right button's release: the view
    bool PushMouse(platform::ToolEvent event) const;   // ... if it is so, to the tools
    void PushRelease(platform::ToolEvent up) const;    // ... in any case
    static cRZPoint ToolsPointer() { return {platform::ToolEventQueue().pointerX, platform::ToolEventQueue().pointerY}; }
    void PushCommand(std::uint32_t id, std::uint32_t item, std::function<void()>&& call = {});   // the main thread's, without the city (platform::ToolEvent::item)
    void ChangeTools(std::function<void()>&& change);       // a panel's own change of them (the My Sims'): a choice in its place among the clicks
    bool Shortcut(std::uint32_t key, std::uint32_t modifiers, bool down);   // the accelerator's command of a key that no tool took
    void ScriptCommand(std::uint32_t command, bool param0, bool param1, std::uint32_t item);
    void HandOn(std::uint32_t command, std::function<void()> step);
    void PassKeyOn(std::uint32_t key, std::uint32_t modifiers, bool down);  // ... and, unbound and down, the parent windows (the main thread)
    std::uint32_t CommandAbove(std::uint32_t key, std::uint32_t modifiers, bool down);   // a window above has one for the key (platform::KeyCommands)
    static platform::CityName TakesCityAs(std::uint32_t command);   // the name under which the main thread has the city for a key's command; none: without it
    void ToolsHandle(const platform::ToolEvent& event);   // the tools' part of an event (the city's owner)
    platform::ToolState ToolsNow() const;  // the same

    // --- cGZWin overrides
    bool GZOnCharacter(char c) override;                           // @ 0x1007829f8
    bool GZOnKeyDown(std::uint32_t key, std::uint32_t modifiers) override;   // @ 0x100782b82
    bool GZOnKeyUp(std::uint32_t key, std::uint32_t modifiers) override;     // @ 0x100782b92
    bool GZOnMouseWheel(int x, int y, std::uint32_t modifiers, int delta) override;   // @ 0x100783ae2
    bool GZOnMouseExit(cIGZWin* to) override;                       // @ 0x100783c7a
    bool GZOnCommand(std::uint32_t command, std::uint64_t param) override;    // @ 0x10078abdc
    bool GZOnMouseDownL(int x, int y, std::uint32_t modifiers) override;      // @ 0x100782e9e (thunk 0x100783056)
    bool GZOnMouseDownR(int x, int y, std::uint32_t modifiers) override;      // @ 0x100783068 (thunk 0x100783256)
    bool GZOnMouseUpL(int x, int y, std::uint32_t modifiers) override;        // @ 0x100783268 (thunk 0x100783462)
    bool GZOnMouseUpR(int x, int y, std::uint32_t modifiers) override;        // @ 0x100783474 (thunk 0x100783774)
    bool GZOnMouseMove(int x, int y, std::uint32_t modifiers) override;       // @ 0x100783786 (thunk 0x100783ad0)

    // --- cISC4View3DWin: the mission / cursor-text / cost-indicator and menu members
    void MinimizeUI(bool minimize) override;                       // @ 0x100792b4e (vslot 0x1b8)
    void HideMissionStatusPanel() override;                        // @ 0x100792e7e
    void ShowMissionStatusPanel(std::uint32_t id) override;        // i386 @ 0x00528864
    void UpdateMissionStatusPanel() override;                      // i386 @ 0x0051ef18 (the countdown)
    bool HasMissionPanel() const { return missionPanel_ != nullptr; }                 // port
    void ShowMissionClock(bool active, std::int32_t limit, std::int32_t remaining);   // port: its windows' part, with the seconds
    void SetCursorText(std::uint32_t id, std::uint32_t order, const cIGZString* line1,
                       const cIGZString* line2, int icon) override;   // @ 0x10079132c
    void ClearCursorText(std::uint32_t id) override;               // @ 0x100791772
    void CloseSecondaryMenu() override;                            // @ 0x100791d18
    void CloseTertiaryMenu() override;                             // @ 0x10079280e
    void InvokeSecondaryMenu(std::uint32_t script, std::uint32_t window, std::uint32_t alignTo);   // @ 0x10078c960
    void InvokeTertiaryMenu(std::uint32_t script, std::uint32_t window, std::uint32_t alignTo);    // @ 0x10078dfdc
    // The scroll position and selected item a catalog menu keeps while it is closed (the original's +0x378 block).
    struct CatalogState { std::int32_t scroll = 0; std::uint32_t selected = 0; };
    // @ 0x10078d1be: a tool palette beside `sender`'s button `alignId`, filled with `catalog`'s items.
    // `late` (port): the palette the city has answered for: what the click does was done then, and `late` points at toolChoices_ as it was.
    void InvokeTertiaryMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, class cISC4WinCatalogView* catalog,
                            std::uint32_t backgroundImage, CatalogState* state, const std::uint32_t* late = nullptr);
    bool IsCatalogItemInAnotherViewLevel(std::uint32_t itemType, std::uint32_t id) const;   // Windows 0x007e5960
    // @ 0x10078d762: the same in the secondary slot (another frame image and anchor; the catalog shows at most six rows).
    void InvokeSecondaryMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, class cISC4WinCatalogView* catalog,
                             std::uint32_t backgroundImage, CatalogState* state);
    void DoZoneCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t propertyFilter, std::uint32_t catalogId,
                           CatalogState* state);                            // @ 0x100790c4a
    void DoZoningMenu(cIGZWin* sender, std::uint32_t button);               // @ 0x10078cb24
    void DoDayNightMenu(std::uint32_t button);                              // @ 0x10078ca8c
    void DoLandscapeMenu(cIGZWin* sender, std::uint32_t button);            // @ 0x10078c690
    void DoDisasterCopingMenu(cIGZWin* sender, std::uint32_t button);       // @ 0x10078dbb0
    void InvokeButtonTool(std::uint32_t button);                            // port: a dispatch or power-line button's tool
    void CountToolChoice();                                                 // port: toolChoices_
    void AskMenuToggle(std::uint32_t button);                               // port: the signs palette's or the vehicle palette's
    void SendMenuToggle(std::uint32_t button);                              // ... its value from the city
    void DoVehicleMenu(cIGZWin* sender, std::uint32_t button);              // @ 0x10078e108
    // data3: the message's third word (memo.submenus.dll's submenu id for its submenu buttons)
    void DoTransportMenu(cIGZWin* sender, std::uint32_t button, std::uint32_t data3 = 0);   // @ 0x10078dd12
    void DoUtilitiesMenu(cIGZWin* sender, std::uint32_t button);            // @ 0x10078cbb4
    void DoLandscapeCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t menuId, std::uint32_t catalogId,
                                CatalogState* state);                       // @ 0x100790aa0
    void DoFloraCatalogView(cIGZWin* sender, std::uint32_t alignId, std::uint32_t menuId, std::uint32_t catalogId,
                            CatalogState* state);                           // @ 0x100790b98
    void DoEarnedVehicleCatalogView(cIGZWin* sender, std::uint32_t button, int which, CatalogState* state);   // @ 0x100790cfc
    struct BuildingList {   // which buildings a palette lists
        std::set<std::uint32_t> include{}, exclude{};
        std::uint32_t lotItemType = 0;                                  // ... after the lot items of this type
        int zoneItemType = -1;                                          // ... and the zone items
        std::uint32_t ordinance = 0, ordinanceExclude = 0;              // the group also left out while this ordinance is on
    };
    // Port: a palette of buildings beside `sender`'s button (civic, transport, utilities, submenus), listed by the city's owner.
    void OpenBuildingMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, BuildingList list, std::uint32_t backgroundImage,
                          CatalogState* state);
    using CatalogRows = std::function<std::optional<std::vector<BuildingRow>>()>;
    void OpenListedMenu(std::uint32_t menuId, cIGZWin* sender, std::uint32_t alignId, std::uint32_t backgroundImage, CatalogState* state,
                        const CatalogRows& work, const std::function<class cSC4WinCatalogView*(const CatalogRows&)>& make);
    void AddRowsToItemList(const std::vector<BuildingRow>& rows, std::uint32_t itemType, std::multimap<int, cISC4CatalogItem*>& items);
    class cSC4WinCatalogView* CreateBuildingMenu(const BuildingList& list, const submenus::Request& request, const CatalogRows& rows);   // @ 0x10078d074
    void CancelPendingMenu();
    void PlaceGroups();
    bool LayOnShelf(class cSC4WinTertiaryMenuFrame& frame, class cISC4WinCatalogView& catalog, cIGZWin& sender);
    void InvokeCatalogItemCommand(std::uint32_t itemType, std::uint32_t id, bool closeMenu, int facing = -1);   // @ 0x10078410a; ours: a lot's facing
    void Pick(const platform::ToolEvent* key = nullptr);   // ours: the key's command, on the windows' thread; key: the event, with its place
    void PickAt(int x, int y);   // ... and its step with the city, in the line of the tools' events
    void Search();        // ours: the "Search" key's window (app/NativeSearch.h), in Mayor mode
    void CloseSearch();
    void Figures();       // ours: the "Figures" key's panel, open or closed
    static int ClockYear(int year, int startYear);   // the year as the city's clock shows it
    IView3DWinHost* Host() const { return host_; }
    void SetCursorTextPosition3D(const cS3DVector3& position) override;   // @ 0x100791cc4

    // --- not virtual in the original
    void DoScrollBegin();                                          // @ 0x100781b86
    void DoScrollEnd();                                            // @ 0x100781908
    void RecalcScrollVelocity();                                   // @ 0x100781d04
    // Port: the built-in mod "moderncamera" (sc4/ModernCamera.h). UpdateModernCamera runs once per frame before the draw.
    void UpdateModernCamera();
    bool AskView(std::optional<int> zoom, int zoomBy, int turnBy);   // port: false: the caller has the city and does it
    void SwitchModernCamera(bool on);   // may change the zoom
    bool AskCamera(moderncamera::Ask ask);
    void ModernCameraZoom(float wheelNotches);
    void DoTemporarySimHiddenPause();                              // @ 0x1007819e0
    // the frame log's view state (SC4_PERFLOG)
    bool IsScrolling() const { return scrolling_; }
    bool IsScrollStopping() const { return scrollStopping_; }
    bool IsSimHiddenPaused() const { return simHiddenPaused_; }
    void DoTemporarySimHiddenResume();                             // @ 0x100781a20
    void ScrollStep(float dt, bool city);                          // GZPaint's
    bool ProcessKeyDown(std::uint32_t key, std::uint32_t modifiers);   // @ 0x100782ba2
    bool ProcessKeyUp(std::uint32_t key, std::uint32_t modifiers);     // @ 0x100782d20
    void SendViewInputControlChangeMessage(cSC4ViewInputControl* previous, cSC4ViewInputControl* next);   // @ 0x100782556
    void UpdateCursorTextPositions(int x, int y);                  // @ 0x100783a60
    void CursorTextChanged();                                      // @ 0x10079155e
    void UpdateCostIndicator(float dt);                            // @ 0x10078178a
    // The cost indicator: the money string beside the cursor, yellow while affordable (alpha 0x96), red when it is not (alpha
    // 0xff); a paid cost turns white and floats 200 pixels up while it fades out over 1.5 s.
    void SetCostIndicator(std::uint32_t cost) override;            // Mac i386 0x00825b96: (cost, cost)
    void SetCostIndicator(std::uint32_t cost, std::uint32_t required) override;   // Mac i386 0x0051ff7a
    void ClearCostIndicator(bool paid) override;                   // Mac i386 0x0051fef2
    void RenderCostIndicator();                                    // Mac i386 0x0051fbee
    void ToolsMove(int x, int y, std::uint32_t modifiers);   // the tools' parts of GZOnMouseMove, GZOnMouseDownL and GZOnMouseUpL
    void ToolsDownL(int x, int y, std::uint32_t modifiers);
    void ToolsUpL(int x, int y, std::uint32_t modifiers, bool late);
    void ToolsExit();
    void ShowCostIndicator(std::uint32_t cost, std::uint32_t color);   // the windows' part of SetCostIndicator (main thread)
    void SetCostIndicatorAlpha(std::uint8_t alpha);                // Mac i386 0x0051c988
    void CreateProgressScreen(bool flag);                          // @ 0x100780910
    void UpdateProgressMessage();                                  // @ 0x100788d98
    void ReadTunableValues();                                      // i386 0x005201fe
    void DeleteProgressScreen();                                   // Mac i386 0x0051c8f2
    // DoLoad's flag: the city's view record (0xa9c8647c, 0xe9c8647e, 1, version below 5) was read, so the progress screen titles
    // the load with the city's name (a new city keeps the "new city" title).
    void MarkViewStateRead() { viewStateUnread_ = false; }
    bool ViewStateRead() const { return !viewStateUnread_; }
    void InvokeZoningTool(std::uint32_t type);                     // @ 0x100783d86
    void InvokeLandscapeTool(std::uint32_t type, bool flag);       // @ 0x10078408e
    void ApplyDefaultTerrainBrush(int brush, bool flag);           // @ 0x100790b4a
    void ChangeTerrainType();                                      // @ 0x1007928da
    void RunGlobalTerrainTool(int tool);                           // @ 0x1007849bc
    bool ToggleContourDisplay();                                   // @ 0x10078fe00
    void AddWinAnimationRecorder(bool enable);                     // @ 0x100780d78
    // --- the GUI: AddGUI builds the 42 windows, RemoveGUI tears them down, and the refresh functions poke them.
    void AddGUI();                                                 // @ 0x1007892fc
    void RemoveGUI();                                              // @ 0x100780eaa
    bool SetRenderProperties(const cIGZString& name, const cIGZString& value);   // @ 0x10079064e
    bool ProcessCheatCode(std::uint32_t id, const cRZCmdLine& line);             // @ 0x10078526a
    cSC4CameraControl* CameraControl() const { return cameraControl_; }       // +0x180
    static void SetRenderPropertiesStatic(const cRZString& name, const cRZString& value, void* context);   // @ 0x100792b3a
    void UpdateZoomButtons();                                      // @ 0x1007872e8
    void UpdateSpeedButtons();                                     // @ 0x100787896
    void UpdateAlertBorder();                                      // @ 0x100787a1c
    void ShowSpeedAndPause();                                      // the pause and speed buttons and the border, as the simulator is
    void DoCityEstablished();                                      // @ 0x100786f3e
    void DoCityObliterated();                                      // @ 0x100786fbe
    void UpdateCityName();
    void UpdateSimulationClock();                                  // @ 0x100787e12                                         // @ 0x10078700a
    void UpdateDayNightButtons();                                  // @ 0x10078aa58
    void ShowDayNightMode(int mode);                               // port: the palette's three toggles
    void UpdatePopulation();                                       // @ 0x100787fb6
    void UpdateBudget();                                           // @ 0x1007887bc
    // DoMessage(cIGZMessage2*)'s helpers that are not recovered yet: each runs the host's hook (PARTIAL).
    void DoPreCityInit();                                          // @ 0x10078616c (PARTIAL: host)
    void DoPostCityInit();                                         // @ 0x1007867d8 (PARTIAL: host)
    void DoLoad(cIGZPersistDBSegment* segment, cIGZVariant* version);   // @ 0x100787092 (PARTIAL: host)
    void DoSave(cIGZPersistDBSegment* segment);                    // @ 0x1007871e4 (PARTIAL: host)
    void DoBudgetFailure();                                        // @ 0x100788d0e
    void Defer(cIGZMessage2* message);                             // for GZPaint, one of a type
    void PostDeferred();                                           // GZPaint's: the first of deferredMessages_ is posted again
    void Update24HourClock(std::uint32_t hour, std::uint32_t minute);   // @ 0x100788912 (PARTIAL: host)
    void UpdateAmbientLightLevel();                                // @ 0x100788bfc (PARTIAL: host)
    void UpdateMayorRatingBar();                                   // @ 0x100788084 (PARTIAL: host)
    void UpdateMissionProgress(cIGZUnknown* mission, std::uint32_t state);   // @ 0x100787b66 (i386 0x005285e6)
    void ShowMissionProgress(bool mission, bool texts, const IView3DWinHost::MissionPanelState& now);   // port: its windows' half
    platform::CityToken missionToken_;                                        // port
    bool AddBackgroundImageToRenderer();                           // @ 0x100787334 (i386 0x005232b4)
    // --- the panel commands (PARTIAL: the menu builders behind HandleButtonActivated / DoPanelCommandGUI)
    void HandleButtonActivated(cIGZWin* window, cGZMessage& message);   // @ 0x10078afde (PARTIAL)
    void DoPanelCommandGUI(std::uint32_t command);                 // @ 0x10078c2dc (PARTIAL)
    cIGZWin* PanelWindow() const { return panelWindow_; }        // the toolbar panel (+0x280) holding the panel toggles
    cIGZWin* TertiaryMenu() const { return tertiaryMenu_; }       // the open palette (kits)
    std::uint32_t TertiaryMenuState() const { return tertiaryMenuState_; }
    void ShowPanel(std::uint32_t panel);                           // @ 0x10078ac02
    void HidePanel(std::uint32_t panel);                           // @ 0x10078aade
    void ShowMayorSubPanel(std::uint32_t panel);                   // @ 0x10078ad68
    void HandleAdviceLinkMessage(cGZMessage& message);             // i386 0x0051e5f0 (64-bit 0x100785070)
    void HearLink(cGZMessage message);   // port: an advice link's message to this window, from the script that a page's link runs

protected:
    void ApplyScrollSpeed();                                       // the shared tail of RecalcScrollVelocity

    // ---- original members (offsets are the original's; the port's cGZWin is at +0x18 like the original's)
    bool initialized_ = false;                          // +0x168
    bool cityLoading_ = false;                          // +0x169 (i386 +0xf1, Windows +0xe5): from DoPreCityInit to DoPostCityInit; GZPaint skips the animation tick
    void WindowMove(int x, int y);                      // the window's own parts of a move, before and after the tools'
    bool ProcessCursorMessage(cGZMessage& message) override;
    void EdgeScrollMove(int x, int y, bool allowed, bool selfScrolling);
    cIGZUnknown* cameraObject_ = nullptr;               // +0x178 (cS3DCamera, referenced)
    cSC4CameraControl* cameraControl_ = nullptr;        // +0x180 (referenced)
    IRenderer3D* renderer_ = nullptr;                   // +0x188 (referenced)
    cIGZUnknown* modelMaker_ = nullptr;                 // +0x190 (referenced; cSC4ModelMaker)
    float frameTimeThreshold_ = 0.0f;                   // +0x198 seconds
    cRZTimer frameTimer_{cRZTimer::kMicroseconds};      // +0x1a0
    std::uint8_t focusState_ = 0;                       // +0x1b8
    int backgroundKind_ = 0;                            // i386 +0x170: the player's background picture, 0 not found yet, 1 2-D, 2 3-D
    std::uint32_t lastMessageModifiers_ = 0;            // +0x1bc
    std::uint32_t toolsPress_ = 0;                      // port: the last press the tools heard of (platform::ToolEvent::press), the city's owner
    bool pressGone_ = false;                            // port: of a press that the tools do not hear (ToolsHandle), the city's owner
    enum class Press : std::uint8_t { None, Heard, Lost };
    Press press_ = Press::None;                         // port: the left button's. Lost: it was no tool's (SeesCityView, givenUp_), nor is its drag
    bool givenUp_ = false;                              // port: the click that is handled next has waited for its picture in vain (PressWaits)
    bool picksNothing_ = false;                         // port: the tools hear a release made on a picture of an earlier view, the city's owner
    bool refreshesView_ = false;                        // port: the move is the view's own, after it changed (DoMessage)
    bool restingMove_ = false;                          // port: the same, in a drag too
    bool BehindStep(bool (cSC4View3DWin::*remove)(bool), bool keepCursor);
    void DropCapture();                                 // port: GZReleaseCapture; from the simulation thread unless a press came since
    // Port (built-in mod "simthread"): the right button's scroll control is the main thread's, beside the stack: it moves the view, no tool. On
    // the stack a mark stands for it (PanMark), put there and taken away by the city's owner in the events' order: so the tool in hand and Escape
    // find the stack as they do with the mod off. The pan ends itself, never what is on top; whoever takes the mark away ends it too.
    struct PanMark;
    void BeginPan(int x, int y);
    void EndPan();
    void TakePanMark();                                 // the city's owner
    cSC4ViewInputControl* pan_ = nullptr;               // main thread only, as the next two; referenced
    std::uint32_t panPress_ = 0;                        // its number (platform::ToolEvents::NextPress)
    bool pressCapture_ = false;                         // the capture is that of a press, and ends with its release
    bool dragUnderPan_ = false;                         // it was when the pan began: a drag still held goes on with it after the pan
    void ShowToolCursor(cSC4ViewInputControl* control); // port: the tool's, null: the view's own
    std::atomic<cIGZWinKeyAccelerator*> keyAccelerator_{nullptr};   // +0x1c0 (referenced); port: a tool changes it with the city, on either thread
    std::uint16_t unknown1c8_ = 0x0100;                 // +0x1c8 (bytes 0x00, 0x01)
    bool terrainQueryEnabled_ = false;                  // +0x1ca
    INotificationHelper3D* notifications_ = nullptr;    // +0x1d0 (borrowed from the host, like the inline object)
    std::vector<cSC4ViewInputControl*> tools_;           // +0x1e8 (each holds one reference)
    std::vector<cSC4ViewInputControl*> suspendedTools_;  // port: SuspendViewInputControls took them off tools_, with their references
    std::vector<cSC4ViewInputControl*> persistentTools_; // +0x200 (each holds one reference)
    std::list<cRZAutoRefCount<cIGZMessage2>> deferredMessages_;   // +0x218
    double deferredAt_ = 0;                             // port: from then on a paint without the city posts them again (PerfNowMs)
    cIGZUnknown* windowService_ = nullptr;              // +0x230 (referenced)
    ISimulatorPauseSink* simulatorToPause_ = nullptr;   // +0x238 (borrowed; vslots 0x50 / 0x68)
    cRZTimer simHiddenTimer_{cRZTimer::kMilliseconds};  // +0x248
    bool simHiddenPaused_ = false;                      // +0x260
    bool SimHiddenOver() const { return simHiddenPaused_ && simHiddenTimeoutMs_ < simHiddenTimer_.GetElapsedTimeU32(); }
    std::uint32_t simHiddenTimeoutMs_ = 2000;           // +0x264
    bool paintEnabled_ = false;                         // +0x244 (Init and Shutdown clear it; GZPaint needs it)
    cIGZWin* viewManagerSource_ = nullptr;              // +0x498 (set by AddGUI; GetViewManager queries it, RemoveGUI shuts it down)

    // ---- the GUI windows (the original's +0x280..+0x4d0 block; AddGUI @ 0x1007892fc builds them and
    // RemoveGUI tears them down). The host allocates the recovered window procedures behind the I*Window
    // interfaces above; the plain windows come from the UI-script factory / GZCOM.
    cIGZWin* panelWindow_ = nullptr;                    // +0x280 (the toolbar; every SetWindowEnabled target)
    gz::cIGZWinGen* panelInterface_ = nullptr;          // +0x288 (its cIGZWinGen view 0x5386d516)
    cIGZWin* toolbarWindow_ = nullptr;                  // +0x290 (the GZCOM toolbar button, a cIGZWinBtn)
    std::vector<cIGZWin*> guiWindows_;                  // +0x298 (each holds one reference)
    std::vector<cIGZWin*> panelWindows_[5];             // +0x2b0..+0x328 (panel i's windows, stride 0x18)
    gz::cIGZWinGen* panelAttach_[5] = {};               // +0x328..+0x350 (each holds one reference)
    bool panelShown_[3] = {};                           // +0x440 mayor sub-panel / +0x441 my sim / +0x442 tertiary
    gz::cIGZWinProc* panelUIWinProc_ = nullptr;         // +0x448 cSC4PanelUIWinProc (referenced)
    INewsTickerWindow* newsTickerWinProc_ = nullptr;    // +0x450 cSC4NewsTickerWinProc
    IMySimWindow* mySimWinProc_ = nullptr;              // +0x460 cSC4MySimWinProc
    IBudgetUIWindow* budgetUIWinProc_ = nullptr;        // +0x468 cSC4BudgetUIWinProc
    cIGZWin* window470_ = nullptr;                      // +0x470
    cIGZWin* window478_ = nullptr;                      // +0x478
    IGraphsViewWindow* graphsViewWinProc_ = nullptr;    // +0x488 cSC4GraphsViewWinProc
    IBuildingSelectWindow* buildingSelectWinProc_ = nullptr;   // +0x490 cSC4BuildingSelectWinProc
    cIGZWin* window4a0_ = nullptr;                      // +0x4a0
    cIGZWin* window4a8_ = nullptr;                      // +0x4a8
    cIGZWin* window4b0_ = nullptr;                      // +0x4b0 (the mayor panel's window)
    gz::cIGZWinText* dateText_ = nullptr;               // +0x4b8 (SetCaption = vslot 0x20)
    gz::cIGZWinText* budgetText_ = nullptr;             // +0x4c0
    gz::cIGZWinText* populationText_ = nullptr;         // +0x4c8
    IAdvisorPopupQueue* advisorPopups_ = nullptr;       // +0x4d0 cSC4AdvisorPopupTracker (APT-6: not a tool tip manager)
    int currentPanel_ = -1;                             // +0x350
    std::uint32_t mayorSubPanelState_ = 0;              // +0x530 (ShowMayorSubPanel's state word)
    ICoverageHelper3D* coverageHelper_ = nullptr;        // +0x5f8 the helper object (ownedCoverageHelper_)
    std::unique_ptr<cSC4CoverageRadiusEffectHelper> ownedCoverageHelper_;   // the original embeds it at +0x5f8
    cIGZUnknown* filterInfo_ = nullptr;                 // +0x4d8 (the cSC4ViewFilterInformation's object)
    std::uint32_t viewLevel_ = 1;                       // +0x4e0 (constructor)
    float scrollAngle_ = 0.0f;                          // +0x4e4
    float scrollSpeed_ = 0.0f;                          // +0x4e8
    bool scrolling_ = false;                            // +0x4ec
    float scrollStopFactor_ = kScrollStopFactor;        // +0x4f0
    bool scrollStopScaled_ = false;                     // +0x4f4
    bool scrollStopping_ = false;                       // +0x4f5
    float scrollStopSpeed_ = 0.0f;                      // +0x4f8
    float edgeScrollSpeed_ = kScrollDefaultSpeed;       // +0x4fc (used when only the edge scroll is active)
    float keyboardScrollSpeed_ = kScrollDefaultSpeed;   // +0x500 (used when a keyboard scroll input is set)
    int keyboardScrollX_ = 0;                           // +0x504
    int keyboardScrollY_ = 0;                           // +0x508
    int edgeScrollX_ = 0;                               // +0x50c
    int edgeScrollY_ = 0;                               // +0x510
    int mouseDownX_ = 0;                                // +0x514
    int mouseDownY_ = 0;                                // +0x518
    bool draggedPastDeadZone_ = false;                  // +0x51c
    // Port: the built-in mod "moderncamera"
    float modernCameraTilt_ = 0.0f;                     // the pitch the frame's middle-button drag added up
    int modernCameraDragY_ = 0;                         // the drag's last y
    bool modernCameraDragging_ = false;
    bool modernCameraRefresh_ = false;                  // the camera changed: settle the view before the next draw
    std::atomic<int> zoomMin_ = 0;                      // +0x520 (port: a drive on the simulation thread sets them, AskView reads them)
    std::atomic<int> zoomMax_ = 5;                      // +0x524
    std::uint32_t mayorSubPanel_ = 0x15200003;          // +0x52c
    cSC4RenderProperties renderProperties_;             // +0x540 (the scroll snapshot)
    std::uint32_t renderPropertiesAux_ = 0;             // +0x550 (the dword next to the property vectors)
    cIGZUnknown* progressScreen_ = nullptr;             // +0x630 (referenced)
    bool viewStateUnread_ = true;                       // +0x638 (set by the constructor; DoLoad clears it when the city's view record is read)
    cIGZWin* missionPanel_ = nullptr;                   // +0x640 (referenced; HideMissionStatusPanel ChildDeletes it)
    cIGZUnknown* validationWindow_ = nullptr;           // +0x648 (referenced)
    cRZString errorReport_;                             // +0x650
    // The cost-indicator state (+0x5a0..+0x5ac) and its two windows (+0x5c0 the backing buffer, +0x5c8 the
    // cGZWinBMP that shows it).
    std::uint32_t costValue_ = 0;                       // +0x5a0 (the amount SetCostIndicator was given)
    std::int32_t costState_ = 0;                        // +0x5a4 (0 = off, 1 = shown, 2 = fading after a payment)
    std::uint32_t costColorState_ = 0;                  // +0x5a8 (0 = affordable, 1 = cannot afford, 2 = paid, fading)
    float costTimer_ = 0.0f;                            // +0x5ac (the paid cost's countdown, milliseconds)
    cIGZBuffer* costIndicatorBuffer_ = nullptr;         // +0x5c0 (0x80 x 0x20, SL::spGS vslot 0x20)
    gz::cIGZWinBMP* costIndicatorText_ = nullptr;       // +0x5c8 (the cGZWinBMP that shows it)
    // The cursor-text block (+0x5b0..+0x5f0). The +0x5d0 window is a cSC4WinCalloutBox (its interface is the
    // one CursorTextChanged calls); the icon is the +0x5f0 image.
    int cursorTextX_ = 0;                               // +0x5b0
    int cursorTextY_ = 0;                               // +0x5b4
    int costTextX_ = 0;                                 // +0x5b8 (where the paid cost starts floating up: the cursor x then)
    int costTextY_ = 0;                                 // +0x5bc (its y)
    cISC4WinCalloutBox* cursorTextBox_ = nullptr;       // +0x5d0 (referenced; AddGUI creates it)
    std::list<CursorTextInfo> cursorText_;              // +0x5d8
    cIGZBuffer* cursorTextIcon_ = nullptr;              // +0x5f0 (the icon image of CursorTextInfo::icon == 1)
    // The secondary menu window (+0x358) and its state word (+0x368).
    cIGZWin* secondaryMenu_ = nullptr;                  // +0x358 (referenced; CloseSecondaryMenu ChildDeletes it)
    std::uint32_t secondaryMenuState_ = 0;              // +0x368
    CatalogState catalogStates_[25];                    // +0x378..+0x440, one per catalog menu (index = (offset - 0x378) / 8)
    std::map<std::uint32_t, CatalogState> submenuCatalogStates_;   // memo.submenus.dll: per submenu (and the reward menu)
    CatalogState* tertiaryState_ = nullptr;             // +0x370
    cIGZWin* tertiaryMenu_ = nullptr;                   // +0x360 (referenced)
    std::uint32_t tertiaryMenuState_ = 0;               // +0x36c
    cRZCallbackTimer pickTextTimer_;                    // the "Pick" key's text at the cursor ends by itself
    platform::CityToken menuToken_;                     // port: the palette whose items the city has yet to list
    std::uint32_t groupButton_ = 0;                     // port: the button of the secondary menu whose list is open or coming
    bool vehicleAsked_ = false;                         // ... or that waits for a chosen vehicle's answer
    bool menuPending_ = false;                          // ... tertiaryMenuState_ has its id meanwhile
    std::uint32_t toolChoices_ = 0;                     // port: the player's choices of a tool, each counted where it is made or sent
    bool contourDisplay_ = false;                       // +0x628
    int contourCallback_ = -1;                          // +0x62c (the contour layer's callback handle)
    std::unordered_map<std::uint32_t, std::uint32_t> globalEffects_;   // +0x678
    float unknown698_ = 1.0f;                           // +0x698
    std::uint32_t lastSelectedBuilding_ = 0;            // +0x6a0
    std::uint32_t lastSelectedLot_ = 0;                 // +0x6a4
    bool hasLastSelectedBuilding_ = false;              // +0x6a8
    bool hasLastSelectedLot_ = false;                   // +0x6a9
    std::uint8_t unknown6aa_ = 0;                       // +0x6aa

private:
    IView3DWinHost* host_ = nullptr;                    // port-only: the SL globals the original reads directly
    friend struct View3DWinTestAccess;
};

}  // namespace sc4
