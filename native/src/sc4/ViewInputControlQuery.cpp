#include "sc4/PathInfo.h"
#include "sc4/DllMods.h"
#include "sc4/CellKey.h"
#include "sc4/ViewInputControlQuery.h"
#include "sc4/NamSettings.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "platform/Unwired.h"

#include <algorithm>
#include <cmath>
#include "sc4/Lot.h"
#include "sc4/CompressedRouteReader.h"
#include "sc4/LotConfiguration.h"
#include "sc4/TractDeveloper.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZDate.h"
#include "rz/cRZOFStream.h"
#include <initializer_list>
#include <utility>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gz/Buffer.h"
#include "gz/DrawContext.h"
#include "gz/StreamOps.h"
#include "gz/Win.h"
#include "gz/WinUtils.h"
#include "gz/WinBMP.h"
#include "gz/WinGen.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "gz/WinTextEdit.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZPoint.h"
#include "rz/cRZVariant.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/MySim.h"
#include "sc4/SLBuffer.h"
#include "sc4/SCProperty.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/cSC4ResponseCurve.h"
#include "sc4/SC4Utilities.h"

namespace sc4 {
namespace {

IQueryHost* g_queryHost = nullptr;

// The three tip strings the original keeps as file-scope cRZString globals (gsQueryString, gsQueryString2, gsQueryString3).
cRZString gsQueryString1;
cRZString gsQueryString2;
cRZString gsQueryString3;

// Message types the tool listens to (registered in Init, removed in Shutdown).
constexpr std::uint32_t kMsgTick = 0xa456d95;           // refresh the mouse tip
constexpr std::uint32_t kMsgCoverage = 0xa456d96;       // recompute the coverage rings
constexpr std::uint32_t kMsgDisableTip = 0x26d31ec2;    // the view left query mode
constexpr std::uint32_t kMsgMouseMove = 0xa6b79602;     // the window manager forwarded a mouse move
constexpr std::uint32_t kMsgDialogTick = 0x66956814;    // periodic dialog row refresh
constexpr std::uint32_t kMsgUpdatePaths = 0x69247dc7;   // routes changed
constexpr std::uint32_t kMsgAutomatonPick = 0x2acd2cf3; // click that missed an automaton: send it to the automaton code
constexpr std::uint32_t kTipOwner = 0x2a456cb1;         // the view's tool-tip id for the query tool
constexpr std::uint32_t kPropQueryUi = 0x2a499f85;      // an occupant's query dialog (UI script instance)
constexpr std::uint32_t kQueryDialogId = 0x10000005;    // the query dialogs' window id
constexpr std::uint32_t kEnumRowIidDialog = 0x22ba0121; // EnumChildren argument of the dialog passes
constexpr std::uint32_t kSoundNothingToQuery = 0xaa62c9d5;

// iids the tool queries
constexpr std::uint32_t kIID_cISC4Automaton = 0xa9b40f05;
constexpr std::uint32_t kIID_cISC4PropOccupant = 0xe9793a65;
constexpr std::uint32_t kIID_cISC4BuildingOccupant = 0x87dda3a9;

// String instances (group 0xea5524eb).
constexpr std::uint32_t kStringGroup = 0xea5524eb;
constexpr std::uint32_t kStrYes = 0xca5d4f33;
constexpr std::uint32_t kStrNo = 0x6a5d4f37;
constexpr std::uint32_t kStrSimoleon = 0xa7c204;
constexpr std::uint32_t kStrRatingBad = 0x4a5fe266;
constexpr std::uint32_t kStrRatingFair = 0xa5fe260;
constexpr std::uint32_t kStrRatingGood = 0xaa5fe249;
constexpr std::uint32_t kStrAbandoned[7] = {0, 0xcc06a5de, 0xcc06a5df, 0xcc06a5e0,
                                            0xcc06a5e1, 0, 0xcc06a5e2};

// Properties the tool reads off occupants and lots.
constexpr std::uint32_t kPropHighlighted = 0x6a95e503;   // bool: occupant takes part in the highlight sweep
constexpr std::uint32_t kPropQuerySound = 0xaa1dd397;    // the default query sound of an occupant
constexpr std::uint32_t kPropLotQuerySound = 0xa902434;  // sound when the lot state is 4 (abandoned / derelict?)
constexpr std::uint32_t kPropBuildingQuerySound = 0xaa905ab9;   // sound for lot states 2 and 3

template <typename T>
T* ChildAs(cIGZWin* win, std::uint32_t id, std::uint32_t iid) {
    if (!win) return nullptr;
    void* out = nullptr;
    if (!win->GetChildAsRecursive(id, iid, &out)) return nullptr;
    return static_cast<T*>(out);
}

void HideWindow(cIGZWin* win) {
    if (win) win->HideWindow();
}
void ShowWindow(cIGZWin* win) {
    if (win) win->ShowWindow();
}

// nsGZWinUtils::SetWindowVisible (@ 0x1006a1f74): show or hide a child and re-layout.
void SetWindowVisible(cIGZWin* parent, std::uint32_t id, bool visible) {
    cIGZWin* child = ChildAs<cIGZWin>(parent, id, kGZIID_cIGZWin);
    if (!child) return;
    if (visible) child->ShowWindow();
    else child->HideWindow();
    child->Release();
}

std::uint32_t StringLength(const cIGZString* s) { return s ? s->Strlen() : 0; }

}  // namespace

IQueryHost* QueryHost() { return g_queryHost; }
void SetQueryHost(IQueryHost* host) { g_queryHost = host; }

cIGZWin* cSC4ViewInputControlQuery::sQueryDialog_ = nullptr;
cIGZWin::EnumChildFn cSC4ViewInputControlQuery::sEnumSetFunction_ = nullptr;
void* cSC4ViewInputControlQuery::sEnumContext1_ = nullptr;
void* cSC4ViewInputControlQuery::sEnumContext2_ = nullptr;

cIGZWin* cSC4ViewInputControlQuery::QueryDialogWindow() { return sQueryDialog_; }
void cSC4ViewInputControlQuery::SetQueryDialogWindow(cIGZWin* window) { sQueryDialog_ = window; }
cIGZWin::EnumChildFn cSC4ViewInputControlQuery::EnumSetFunction() { return sEnumSetFunction_; }
void cSC4ViewInputControlQuery::SetEnumSetFunction(cIGZWin::EnumChildFn fn, void* context1, void* context2) {
    sEnumSetFunction_ = fn;
    sEnumContext1_ = context1;
    sEnumContext2_ = context2;
}

// @ 0x1002c1ec2
cSC4ViewInputControlQuery::cSC4ViewInputControlQuery(EQueryType type, std::uint32_t tipPeriod) {
    queryType_ = type;
    tipPeriod_ = tipPeriod;
    tipEnabled_ = true;
    showCoordinates_ = false;
    routeMode_ = 3;
    pathView_ = nullptr;
    occupant_ = nullptr;
    callout_ = nullptr;
    legendMinimized_ = nullptr;
    legendExpanded_ = nullptr;
    occupantHighlight_ = 0;
    pickX_ = pickY_ = pickZ_ = 0.0f;
    hoverValid_ = false;
    mouseDown_ = false;
}

// @ 0x1002dc524 (the deleting variant at 0x1002dbdc8 only adds the delete)
cSC4ViewInputControlQuery::~cSC4ViewInputControlQuery() {
    if (pathView_) { pathView_->Release(); pathView_ = nullptr; }
    // Quirk kept: the original releases the hovered occupant (+0x48) only when the hover moves, never here.
    if (legendExpanded_) { legendExpanded_->Release(); legendExpanded_ = nullptr; }
    if (legendMinimized_) { legendMinimized_->Release(); legendMinimized_ = nullptr; }
    if (callout_) { callout_->Release(); callout_ = nullptr; }
}

std::uint32_t cSC4ViewInputControlQuery::AddRef() { return ++refCount_; }

std::uint32_t cSC4ViewInputControlQuery::Release() {
    if (refCount_ > 1) return --refCount_;
    FinalRelease();
    return 0;
}

bool cSC4ViewInputControlQuery::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cSC4ViewInputControlQuery || iid == kGZIID_cIGZUnknown) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else if (iid == kGZIID_cISC4ViewInputControl) {
        *out = static_cast<cSC4ViewInputControl*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

// The message-target sub-object (this + 0x40 in the original) has its own vtable; these four thunks forward to the
// primary object.
std::uint32_t cSC4ViewInputControlQuery::AddRefFromMessageTarget() { return AddRef(); }
std::uint32_t cSC4ViewInputControlQuery::ReleaseFromMessageTarget() { return Release(); }
bool cSC4ViewInputControlQuery::QueryInterfaceFromMessageTarget(std::uint32_t iid, void** out) {
    return QueryInterface(iid, out);
}
bool cSC4ViewInputControlQuery::DoMessageFromMessageTarget(cIGZMessage2* message) { return DoMessage(message); }

// @ 0x1002c2078
bool cSC4ViewInputControlQuery::Init() {
    if (initialized_) return true;
    const bool network = queryType_ == kQueryNetwork;
    id_ = network ? (0xc7af928e | 1) : 0xc7af928e;
    cursorId_ = network ? 0xcb8d5b54 : 0x816d7f74;
    cSC4ViewInputControl::Init();
    IQueryHost* host = QueryHost();
    if (!host) return true;
    if (cIGZMessageServer2* messages = host->MessageServer()) {
        cIGZMessageTarget2* target = static_cast<cIGZMessageTarget2*>(this);
        messages->AddNotification(target, kMsgTick);
        messages->AddNotification(target, kMsgCoverage);
        messages->AddNotification(target, kMsgDisableTip);
        messages->AddNotification(target, kMsgMouseMove);
        messages->AddNotification(target, kMsgDialogTick);
        messages->AddNotification(target, kMsgUpdatePaths);
    }
    tipTimer_.SetCallbackFunction(&cSC4ViewInputControlQuery::MouseTipCallback, this);
    tipTimer_.SetSide(cRZCallbackTimer::kCity);   // port: its callback posts to the tool; armed and stopped with the city too
    if (IQueryView* view = host->QueryView()) showCoordinates_ = view->ShowCoordinates();
    tipEnabled_ = true;   // the city's owner's, as all of the tip but the callout
    platform::ToolReplyQueue().Make([this] { CreateCallout(); });   // port: the callout is the main thread's
    if (network) platform::ToolReplyQueue().Make([this, asked = legendUse_, use = legendUse_->load()] { if (*asked == use) CreateLegendWindows(); });
    return true;
}

void cSC4ViewInputControlQuery::CreateCallout() {
    if (cISC4WinCalloutBox* callout = QueryHost()->CreateCalloutBox()) {
        callout->SetTextFontStyle(0xa85f1a83);
        callout->SetTitleFontStyle(0x0a52f5c6);
        cRZRect avoid;
        avoid.left = -40;
        avoid.top = -40;
        avoid.right = 40;
        avoid.bottom = 40;
        callout->SetAvoidanceRect(avoid);
        HideWindow(callout->AsIGZWin());
        if (cIGZWin* viewWin = ViewWindow()) viewWin->ChildAdd(callout->AsIGZWin());
        callout_ = callout;
    }
}

void cSC4ViewInputControlQuery::EndTip() {
    HideTip();
    tipEnabled_ = false;
    // The call waits (Shutdown): it holds the tool.
    platform::ToolReplyQueue().Make([this, kept = cRZAutoRefCount<cSC4ViewInputControl>(this)]() mutable {
        DeleteCallout();
        DeleteLegendWindows();
        // Without the city its count is not this thread's: the city's owner lets the tool go.
        platform::ToolEventQueue().Return([kept = std::move(kept)] {});
    });
}

void cSC4ViewInputControlQuery::DeleteCallout() {
    if (!callout_) return;
    if (cIGZWin* viewWin = ViewWindow()) viewWin->ChildDelete(callout_->AsIGZWin());
    callout_->Release();
    callout_ = nullptr;
}

cIGZWin* cSC4ViewInputControlQuery::ViewWindow() {
    IQueryHost* host = QueryHost();
    if (!host) return nullptr;
    IQueryView* view = host->QueryView();
    return view ? view->ViewWindow() : nullptr;
}

// The network-mode legend (i386 Init 0x00218642): one script window with the two legend children, which move to the view; one
// cSC4LegendDialogWinProc drives both; the emptied script window is deleted.
void cSC4ViewInputControlQuery::CreateLegendWindows() {
    IQueryHost* host = QueryHost();
    cIGZWin* viewWin = ViewWindow();
    if (!host || !viewWin) return;
    cIGZWin* created = host->CreateWindowFromScript(kLegendInstance, viewWin, kLegendWindowId);
    if (!created) return;
    legendView_.tool = this;
    legendView_.use = *legendUse_;
    auto* proc = new cSC4LegendDialogWinProc(&legendView_);
    proc->AddRef();
    cIGZWin* minimised = ChildAs<cIGZWin>(created, kLegendMinimizedChild, kGZIID_cIGZWin);
    cIGZWin* expanded = ChildAs<cIGZWin>(created, kLegendExpandedChild, kGZIID_cIGZWin);
    if (minimised) {
        created->ChildRemove(minimised);
        viewWin->ChildAdd(minimised);
        minimised->GZWinMoveTo(viewWin->GetW() - 2 - minimised->GetW(), 2);
        host->AttachLegendWinProc(minimised, proc);
        minimised->PullToFront();
        minimised->ShowWindow();
        legendMinimized_ = minimised;
    }
    if (expanded) {
        created->ChildRemove(expanded);
        viewWin->ChildAdd(expanded);
        const int x = legendMinimized_ ? legendMinimized_->GetR() - expanded->GetW() : 2;
        const int y = legendMinimized_ ? legendMinimized_->GetT() : 2;
        expanded->GZWinMoveTo(x, y);
        host->AttachLegendWinProc(expanded, proc);
        expanded->PullToFront();
        expanded->HideWindow();
        legendExpanded_ = expanded;
    }
    viewWin->ChildDelete(created);   // view vslot 0x40: the emptied script window goes (the port used to add it back)
    if (platform::CityHasSteps()) legendView_.UpdatePaths();   // port: a press may have come before it: its routes are drawn again
    proc->Release();
    created->Release();
}

// The legend's buttons: the reverse trips, then the travel types, each with its bits of the mask.
static constexpr std::pair<std::uint32_t, std::uint32_t> kLegendToggles[] = {{0xebb0f666, 0}, {0x2bb0f616, 0x1}, {0x4bb0f628, 0x2}, {0xebb0f630, 0x4},
                                                                             {0x4bb91326, 0x8}, {0x6bb91318, 0x10}, {0x2bb9131f, 0x20}, {0xabb0f639, 0xc0},
                                                                             {0x4c081783, 0x100}, {0x00000001, 0x80000000u}};

void cSC4ViewInputControlQuery::NoteLegend() {
    IQueryRoutes* routes = platform::CityHasSteps() ? QueryHost()->Routes() : nullptr;
    if (!routes) return;
    std::uint32_t on = 0;
    for (std::size_t i = 0; i < std::size(kLegendToggles); ++i) on |= std::uint32_t{routes->ButtonToggled(legendMinimized_, kLegendToggles[i].first)} << i;
    legendOn_ = on;
}

// `noted`: legendOn_, read once for one drawing.
bool cSC4ViewInputControlQuery::LegendToggled(std::size_t at, std::uint32_t noted) {
    return platform::OnSimThread() ? (noted >> at & 1) != 0 : QueryHost()->Routes()->ButtonToggled(legendMinimized_, kLegendToggles[at].first);
}

void cSC4ViewInputControlQuery::DeleteLegendWindows() {   // Shutdown's part
    IQueryHost* host = QueryHost();
    if (legendMinimized_) {
        if (host) host->DetachWinProc(legendMinimized_);
        if (cIGZWin* viewWin = ViewWindow()) viewWin->ChildDelete(legendMinimized_);
        legendMinimized_->Release();
        legendMinimized_ = nullptr;
    }
    if (legendExpanded_) {
        if (host) host->DetachWinProc(legendExpanded_);
        if (cIGZWin* viewWin = ViewWindow()) viewWin->ChildDelete(legendExpanded_);
        legendExpanded_->Release();
        legendExpanded_ = nullptr;
    }
}

cIGZWin* cSC4ViewInputControlQuery::LegendView::LegendPanel() { return tool ? tool->legendMinimized_ : nullptr; }
cIGZWin* cSC4ViewInputControlQuery::LegendView::LegendMinimizedPanel() { return tool ? tool->legendExpanded_ : nullptr; }
// Port: the routes are the city's owner's. The tool may have been put away before the call, or go before it: then its use is over.
void cSC4ViewInputControlQuery::LegendView::UpdatePaths() {
    if (!tool) return;
    tool->NoteLegend();
    platform::CityCall([tool = tool, asked = tool->legendUse_, use = use] { if (*asked == use) tool->UpdatePaths(); });
}
void cSC4ViewInputControlQuery::LegendView::SetLegendMinimized(bool minimized) { if (tool) tool->SetLegendMinimized(minimized); }
void cSC4ViewInputControlQuery::LegendView::SetButtonToggleState(cIGZWin* dialog, std::uint32_t buttonId, bool on) {
    if (dialog) nsGZWinUtils::SetButtonToggleState(dialog, buttonId, on);
}

// @ 0x1002c2642
bool cSC4ViewInputControlQuery::Shutdown() {
    if (!initialized_) return true;
    IQueryHost* host = QueryHost();
    ++*legendUse_;
    // Port: on the simulation thread, and ahead of a save, the callout, the legend and the timer are the main thread's, later. Elsewhere the original's order.
    const bool later = platform::ToolReplies::Wait();
    if (later) {
        EndTip();
    } else {
        if (IQueryView* view = host ? host->QueryView() : nullptr) view->ClearTip(kTipOwner);
        DeleteCallout();
        DeleteLegendWindows();
    }
    if (pathView_) {
        if (host && host->Renderer()) host->Renderer()->RemoveLayer(pathView_);
        pathView_->ShutdownView();
        pathView_->Release();
        pathView_ = nullptr;
    }
    if (occupant_) {
        occupant_->SetHighlight(static_cast<int>(occupantHighlight_), false);
        SetHighlightState(0);
        occupantHighlight_ = 0;
        occupant_->Release();
        occupant_ = nullptr;
    }
    if (cIGZMessageServer2* messages = host ? host->MessageServer() : nullptr) {
        cIGZMessageTarget2* target = static_cast<cIGZMessageTarget2*>(this);
        messages->RemoveNotification(target, kMsgTick);
        messages->RemoveNotification(target, kMsgCoverage);
        messages->RemoveNotification(target, kMsgDisableTip);
        messages->RemoveNotification(target, kMsgMouseMove);
        messages->RemoveNotification(target, kMsgDialogTick);
        messages->RemoveNotification(target, kMsgUpdatePaths);
    }
    if (!later && tipTimer_.IsRunning()) {
        tipEnabled_ = false;
        tipTimer_.Stop();
    }
    cSC4ViewInputControl::Shutdown();
    return true;
}

// @ 0x1002c28f6: highlight every occupant of the hovered lot that carries the highlight property, then the occupant
// itself (the original calls SetHighlight(state, false) on each lot occupant with property 0x6a95e503 set).
void cSC4ViewInputControlQuery::SetHighlightState(int state) {
    if (!occupant_) return;
    IQueryHost* host = QueryHost();
    IQueryLotManager* lots = host ? host->LotManager() : nullptr;
    if (!lots) return;
    IQueryLot* lot = lots->GetLotForOccupant(occupant_);
    if (!lot) return;
    lot->AddRef();
    std::vector<cISC4Occupant*> occupants;
    lot->GetOccupants(occupants);
    for (cISC4Occupant* o : occupants) {
        if (!o) continue;
        bool highlighted = false;
        cISCPropertyHolder* holder = o->AsPropertyHolder();
        if (holder && cSCPropertyHelp::GetPropertyValue(holder, kPropHighlighted, highlighted) && highlighted) {
            o->SetHighlight(state, false);
        }
    }
    lot->Release();
}

// @ 0x1002c1dca
void cSC4ViewInputControlQuery::UpdatePaths() {
    if (!pathView_) return;
    pathView_->ClearPaths();
    ShowAllRoutesThatIntersectCityRect(cityCellRect_);
}

// @ 0x1002c1dfe
void cSC4ViewInputControlQuery::SetLegendMinimized(bool minimized) {   // i386 0x00208eae
    // +0x48 (legendMinimized_) is the panel with the route toggles, +0x4c (legendExpanded_) the small button: minimising
    // hides the panel and shows the button at the panel's top right; restoring shows the panel and hides the button. (The
    // port hid both windows on minimise.)
    if (!legendMinimized_ || !legendExpanded_) return;
    if (minimized) {
        legendMinimized_->HideWindow();
        legendExpanded_->ShowWindow();
        legendExpanded_->GZWinMoveTo(legendMinimized_->GetR() - legendExpanded_->GetW(), legendMinimized_->GetT());
    } else {
        legendMinimized_->ShowWindow();
        legendExpanded_->HideWindow();
    }
}

// @ 0x1002c2596
void cSC4ViewInputControlQuery::MouseTipCallback(void* self) {
    auto* tool = static_cast<cSC4ViewInputControlQuery*>(self);
    IQueryHost* host = QueryHost();
    if (!host || !tool) return;
    cIGZMessageServer2* messages = host->MessageServer();
    if (!messages) return;
    // The server keeps the posted message by reference until it delivers it, so it lives on the heap (as the original).
    auto* message = new cRZMessage2Standard();
    message->AddRef();
    message->SetType(kMsgTick);
    messages->GeneralMessagePostToTarget(message, static_cast<cIGZMessageTarget2*>(tool));
    message->Release();
}

// @ 0x1002d4eb0
// The dialog's ring timer passes no tool (the original's user data is 0): the message goes to every listener.
void cSC4ViewInputControlQuery::CoverageRingCallback(void*) {
    IQueryHost* host = QueryHost();
    if (!host) return;
    cIGZMessageServer2* messages = host->MessageServer();
    if (!messages) return;
    auto* message = new cRZMessage2Standard();   // heap: the queue holds it until delivery
    message->AddRef();
    message->SetType(kMsgCoverage);
    messages->MessagePost(message, false);
    message->Release();
}

// @ 0x1002c2a0e
bool cSC4ViewInputControlQuery::DoMessage(cIGZMessage2* message) {
    platform::AssertCityOwner("the query tool");   // port: the occupant under the cursor is counted, its texts are the city's
    IQueryHost* host = QueryHost();
    if (!message || !host) return false;
    // The original compares the message type as a SIGNED 32-bit int (0xa6b79602 is negative).
    const std::int32_t type = static_cast<std::int32_t>(message->GetType());
    if (type > 0x26d31ec1) {
        if (type == kMsgUpdatePaths) {
            UpdatePaths();
            return false;
        }
        if (type == kMsgDialogTick) {
            IQuerySimulator* sim = host->Simulator();
            if (!sim || sim->FrameCount() % 10 != 0) return false;
            cIGZWin* dialog = sQueryDialog_;
            if (!dialog || !sEnumSetFunction_) return false;
            platform::AssertMainSide("the query dialog's rows");   // the simulation stands while it is open (cGZWinMgrBase::DoModalWin)
            if (sEnumContext1_) dialog->EnumChildren(kGZIID_cIGZWin, sEnumSetFunction_, sEnumContext1_);
            if (!sEnumContext2_) return false;
            dialog->EnumChildren(kGZIID_cIGZWin, sEnumSetFunction_, sEnumContext2_);
            return false;
        }
        if (type == kMsgDisableTip) {
            tipEnabled_ = false;
            return false;
        }
        return false;
    }
    if (type == static_cast<std::int32_t>(kMsgMouseMove)) {
        int x = 0, y = 0;
        if (platform::OnSimThread()) {   // where it was at the last event that the tools heard
            if (IQueryView* view = host->QueryView()) {
                view->ToolsPointer(x, y);
                OnMouseMove(x, y, 0);
            }
        } else if (cIGZWinMgr* wm = ViewInputHost() ? ViewInputHost()->WindowManager() : nullptr) {
            wm->GetMousePosition(x, y);
            OnMouseMove(x, y, 0);
        }
        return false;
    }
    if (type == kMsgCoverage) {
        if (IQueryView* view = host->QueryView()) view->RecalcCoverage();
        return false;
    }
    if (type != kMsgTick) return false;
    if (!tipEnabled_) return false;

    cRZString title, text;
    std::uint32_t icon = 0;
    std::uint32_t meter = 0;
    float meterValue = 0.5f;
    if (!occupant_) {
        if (hoverValid_) {
            GetTerrainSummaryInfo(title, text);
        } else if (!showCoordinates_) {
            return false;
        }
    } else {
        const std::uint32_t occupantType = occupant_->GetType();
        if (queryType_ == kQueryNetwork) {
            if (occupantType == 0xc772bf98) GetNetworkOccupantTrafficInfo(title, text);
            else if (occupantType == 0x278128a0) GetBuildingOccupantTrafficInfo(title, text, icon);
        } else {
            if (occupantType == 0xa823821e) GetPropOccupantSummaryInfo(title);
            else if (occupantType == 0xc772bf98) GetNetworkOccupantSummaryInfo(title, text);
            else if (occupantType == 0x278128a0) {
                if (!CustomBuildingToolTip(title, text, icon, meter, meterValue)) GetBuildingOccupantTipInfo(title, text, icon, meter, meterValue);
            }
            else if (occupantType == 0x2890d4de) { host->LoadString(kStringGroup, 0x0a5bb9fd, title); }
            else if (occupantType == 0x6a11bd2b) { host->LoadString(kStringGroup, 0x4a5bba21, title); }
            else if (occupantType == 0x74758926) GetFloraOccupantSummaryInfo(title);
        }
    }
    if (showCoordinates_) {
        if (StringLength(&title) == 0) title.AssignFromCString("Terrain");
        cRZString coords;
        coords.Sprintf("x=%.1f y=%.1f z=%.1f\ncell x=%d cell z=%d", pickX_, pickY_, pickZ_,
                       static_cast<int>(pickX_ * 0.0625f), static_cast<int>(pickZ_ * 0.0625f));
        text.AppendString(coords);
    }
    platform::ToolReplyQueue().Make([this, asked = legendUse_, use = legendUse_->load(), title, text, icon, meter, meterValue] {
        if (*asked == use) ShowTip(title, text, icon, meter, meterValue);   // else the tool has gone
    });
    return false;
}

void cSC4ViewInputControlQuery::ShowTip(const cRZString& title, const cRZString& text, std::uint32_t icon, std::uint32_t meter, float meterValue) {
    IQueryHost* host = QueryHost();
    if (!callout_ || icon == 0) {
        HideWindow(callout_ ? callout_->AsIGZWin() : nullptr);
        if (IQueryView* view = host->QueryView()) view->SetTip(kTipOwner, 0, &title, &text, 0);
    } else {
        // i386 0x0021e8a4: the icon as the callout's picture (12, 10), the meter image with its fill (5, value) or none
        cIGZBuffer* image = host->LoadTipImage(icon);
        callout_->SetBackgroundImage(image, 12, 10);
        if (meter == 0) {
            callout_->SetIconMeter(nullptr, 0, 0.0f);
        } else {
            cIGZBuffer* meterImage = host->LoadTipImage(meter);
            callout_->SetIconMeter(meterImage, 5, meterValue);
            if (meterImage) meterImage->Release();
        }
        if (image) image->Release();
        SetTip(&title, &text);
        if (IQueryView* view = host->QueryView()) view->ClearTip(kTipOwner);
    }
}

// @ 0x1002c5b68 (title, text; either may be null or empty)
void cSC4ViewInputControlQuery::SetTip(const cIGZString* title, const cIGZString* text) {
    if (StringLength(title) != 0 || StringLength(text) != 0) {
        if (!callout_) return;
        cRZString empty;
        callout_->SetTitle(title ? *title : empty);
        callout_->SetText(text ? *text : empty);
        cIGZWin* win = callout_->AsIGZWin();
        if (!win->IsVisible()) {
            if (cIGZWinMgr* wm = ViewInputHost() ? ViewInputHost()->WindowManager() : nullptr) {
                int x = 0, y = 0;
                wm->GetCursorPos(ViewWindow(), x, y);
                cRZPoint point;
                point.x = x;
                point.y = y;
                callout_->SetPointOfInterest(point);
            }
            ShowWindow(win);
        }
        return;
    }
    IQueryHost* host = QueryHost();
    if (host && host->QueryView()) host->QueryView()->ClearTip(kTipOwner);
    HideWindow(callout_ ? callout_->AsIGZWin() : nullptr);
}

// @ 0x1002c5ca0
bool cSC4ViewInputControlQuery::OnKeyDown(std::uint32_t, std::uint32_t) { return false; }

// @ 0x1002d4ea8
bool cSC4ViewInputControlQuery::ShouldStack() { return false; }

// @ 0x1002cf312: the debug query needs the SC4 debug flag and the three debug keys (shift, control, alt) held.
bool cSC4ViewInputControlQuery::IsDebugQueryEnabled() {
    IQueryHost* host = QueryHost();
    if (!host || !host->IsDebugMode()) return false;
    return host->IsKeyDown(0x10) && host->IsKeyDown(0x11) && host->IsKeyDown(0x12);
}

// @ 0x1002cdd7e
bool cSC4ViewInputControlQuery::PickQueriableOccupant(int x, int y, cISC4Occupant** out, IOccupantFilter* filter) {
    *out = nullptr;
    IQueryHost* host = QueryHost();
    IQueryRenderer* renderer = host ? host->Renderer() : nullptr;
    if (!renderer) return false;
    IPickResult* result = renderer->Pick(x, y, filter);
    if (!result) return false;
    bool found = false;
    if (cIGZUnknown* object = result->GetObject()) {
        void* occupant = nullptr;
        if (object->QueryInterface(kGZIID_cISC4Occupant, &occupant)) {
            *out = static_cast<cISC4Occupant*>(occupant);
            found = true;
        }
    }
    result->Release();
    return found;
}

// @ 0x1002d45fc / 0x1002d470a (same body, different filter and interface)
bool cSC4ViewInputControlQuery::PickAutomaton(int x, int y, cIGZUnknown** out) {
    *out = nullptr;
    IQueryHost* host = QueryHost();
    IQueryRenderer* renderer = host ? host->Renderer() : nullptr;
    if (!renderer) return false;
    IOccupantFilter* filter = renderer->CreateFilter(2);   // cSC4AutomatonFilter
    if (!filter) return false;
    bool found = false;
    if (IPickResult* result = renderer->Pick(x, y, filter)) {
        if (cIGZUnknown* object = result->GetObject()) {
            void* automaton = nullptr;
            if (object->QueryInterface(kIID_cISC4Automaton, &automaton)) {
                *out = static_cast<cIGZUnknown*>(automaton);
                found = true;
            }
        }
        result->Release();
    }
    filter->Release();
    return found;
}

bool cSC4ViewInputControlQuery::PickStoplightProp(int x, int y, cIGZUnknown** out) {
    *out = nullptr;
    IQueryHost* host = QueryHost();
    IQueryRenderer* renderer = host ? host->Renderer() : nullptr;
    if (!renderer) return false;
    IOccupantFilter* filter = renderer->CreateFilter(3);   // cStoplightPropFilter
    if (!filter) return false;
    bool found = false;
    if (IPickResult* result = renderer->Pick(x, y, filter)) {
        if (cIGZUnknown* object = result->GetObject()) {
            void* prop = nullptr;
            if (object->QueryInterface(kIID_cISC4PropOccupant, &prop)) {
                *out = static_cast<cIGZUnknown*>(prop);
                found = true;
            }
        }
        result->Release();
    }
    filter->Release();
    return found;
}

void cSC4ViewInputControlQuery::HideTip() {   // what a press, the release and the exit begin with
    tipTimer_.Stop();   // port: the timer is the city's, the callout the main thread's
    platform::ToolReplyQueue().Make([this] {
        IQueryHost* host = QueryHost();
        if (IQueryView* view = host ? host->QueryView() : nullptr) view->ClearTip(kTipOwner);
        HideWindow(callout_ ? callout_->AsIGZWin() : nullptr);
    });
}

// @ 0x1002d4342
bool cSC4ViewInputControlQuery::OnMouseDownL(int x, int y, std::uint32_t modifiers) {
    IQueryHost* host = QueryHost();
    HideTip();
    cIGZUnknown* automaton = nullptr;
    if (modifiers & 1) {
        if (PickAutomaton(x, y, &automaton)) {
            if (host->City()) host->City()->FollowAutomaton(automaton);
            automaton->Release();
        } else if (cIGZMessageServer2* messages = host->MessageServer()) {
            cRZMessage2Standard message;
            message.SetType(kMsgAutomatonPick);
            message.SetData1(static_cast<std::uint64_t>(x));
            message.SetData2(static_cast<std::uint64_t>(y));
            messages->MessageSend(&message);
        }
        cIGZUnknown* prop = nullptr;
        if (PickStoplightProp(x, y, &prop)) {
            if (host->City()) host->City()->SelectStoplightProp(prop);
            prop->Release();
        }
    }
    if (modifiers & 2) {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        if (IQueryView* view = host->QueryView()) view->PickTerrain(x, y, pos, false);
        int cellX = 0, cellZ = 0;
        if (host->City()) host->City()->PositionToCell(pos[0], pos[2], cellX, cellZ);
        if (host->ResidentialSim()) host->ResidentialSim()->SetQueryCell(cellX >> 2, cellZ >> 2);
    }
    mouseDown_ = true;
    if (queryType_ == kQueryNetwork) {
        GetOccupantPaths();
    } else {
        mouseDown_ = false;
        DescribePick(x, y, gsQueryString1, gsQueryString2, gsQueryString3, IsDebugQueryEnabled());
        // i386 0x0021ad32: vslot 0x74 is PlayResultSound(0) (no sound). It was ported as SetCapture(): the query tool kept the
        // mouse after every query, so once a query window closed every click went to the city view (the tutorial's Continue,
        // the panels).
        PlayResultSound(0);
    }
    return true;
}

// @ 0x1002d4818
bool cSC4ViewInputControlQuery::OnMouseUpL(int, int, std::uint32_t) {
    HideTip();
    mouseDown_ = false;
    return true;
}

// @ 0x1002d4e2a
bool cSC4ViewInputControlQuery::OnMouseExit() {
    HideTip();
    if (occupant_) {
        occupant_->SetHighlight(static_cast<int>(occupantHighlight_), false);
        SetHighlightState(0);
        occupant_->Release();
        occupant_ = nullptr;
    }
    hoverValid_ = false;
    return true;
}

// @ 0x1002d4862
bool cSC4ViewInputControlQuery::OnMouseMove(int x, int y, std::uint32_t modifiers) {
    (void)modifiers;
    IQueryHost* host = QueryHost();
    hoverValid_ = false;
    if (!host || !view3D_) return true;
    cISC4Occupant* picked = nullptr;
    IOccupantFilter* filter = nullptr;
    if (IQueryRenderer* renderer = host->Renderer()) filter = renderer->CreateFilter(queryType_ == kQueryNetwork ? 0 : 1);
    if (filter && PickQueriableOccupant(x, y, &picked, filter)) {
        hoverValid_ = true;
        // A building occupant is replaced by the occupant of its lot.
        bool highlighted = false;
        cISCPropertyHolder* holder = picked->AsPropertyHolder();
        if (holder && cSCPropertyHelp::GetPropertyValue(holder, kPropHighlighted, highlighted) && highlighted) {
            if (IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotForOccupant(picked) : nullptr) {
                lot->AddRef();
                std::vector<cISC4Occupant*> occupants;
                lot->GetOccupants(occupants);
                if (!occupants.empty() && occupants.front()) {
                    cISC4Occupant* lotOccupant = occupants.front();
                    lotOccupant->AddRef();
                    picked->Release();
                    picked = lotOccupant;
                }
                lot->Release();
            }
        }
    }
    float pos[3] = {0.0f, 0.0f, 0.0f};
    if (!hoverValid_) {
        IQueryView* view = host->QueryView();
        if (view && view->PickTerrain(x, y, pos, false)) {
            int cellX = 0, cellZ = 0;
            if (host->City()) host->City()->PositionToCell(pos[0], pos[2], cellX, cellZ);
            if (IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotAtCell(cellX, cellZ, 0) : nullptr) {
                lot->AddRef();
                std::vector<cISC4Occupant*> occupants;
                lot->GetOccupants(occupants);
                cISC4Occupant* candidate = occupants.empty() ? nullptr : occupants.front();
                if (queryType_ == kQueryNetwork) {
                    if (candidate && candidate->IsOccupantGroup(0x1006)) {
                        candidate->AddRef();
                        picked = candidate;
                        hoverValid_ = true;
                    }
                } else if (candidate) {
                    candidate->AddRef();
                    picked = candidate;
                    hoverValid_ = true;
                }
                lot->Release();
            }
            if (queryType_ != kQueryNetwork) hoverValid_ = true;
        }
        if (std::fabs(pickX_ - pos[0]) >= 0.0001f || std::fabs(pickY_ - pos[1]) >= 0.0001f ||
            std::fabs(pickZ_ - pos[2]) >= 0.0001f) {
            pickX_ = pos[0];
            pickY_ = pos[1];
            pickZ_ = pos[2];
        }
    } else if (showCoordinates_) {
        if (IQueryView* view = host->QueryView()) {
            view->PickTerrain(x, y, pos, false);
            pickX_ = pos[0];
            pickY_ = pos[1];
            pickZ_ = pos[2];
        }
    }
    if (picked != occupant_) {
        if (occupant_) {
            occupant_->SetHighlight(static_cast<int>(occupantHighlight_), false);
            SetHighlightState(0);
            occupant_->Release();
        }
        occupant_ = picked;
        if (occupant_) {
            occupantHighlight_ = occupant_->GetHighlight();
            occupant_->SetHighlight(7, false);
            SetHighlightState(7);
            occupant_->AddRef();      // the member's own reference
        } else {
            occupantHighlight_ = 0;
        }
        if (picked) picked->Release();   // drop the reference the pick handed back
    } else if (picked) {
        picked->Release();
    }
    if (!mouseDown_) {
        tipTimer_.Stop();
        tipEnabled_ = true;
        // With the simulation thread the timer holds no reference, whose count is the city's: Shutdown stops it.
        tipTimer_.StartOneShot(tipPeriod_, platform::CityWorkerExists() ? nullptr : static_cast<cIGZUnknown*>(static_cast<cSC4ViewInputControl*>(this)));
    }
    platform::ToolReplyQueue().Make([this, x, y] {   // port: the callout is the main thread's
        if (callout_) {
            cIGZWin* win = callout_->AsIGZWin();
            if (win && win->IsVisible()) {
                cRZPoint point;
                point.x = x;
                point.y = y;
                callout_->SetPointOfInterest(point);
            }
        }
    });
    if (filter) filter->Release();
    return true;
}

// @ 0x1002cde0c
void cSC4ViewInputControlQuery::PlayOccupantQuerySound(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IViewInputHost* base = ViewInputHost();
    if (!occupant || !host || !base) return;
    std::uint32_t sound = 0;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotForOccupant(occupant) : nullptr;
    if (lot) {
        lot->AddRef();
        if (lot->GetState() == 4 && holder && cSCPropertyHelp::GetPropertyValue(holder, kPropLotQuerySound, sound)) {
            base->PlaySound(1, sound);
            lot->Release();
            return;
        }
        const int state = lot->GetState();
        if ((state == 2 || state == 3) && holder &&
            cSCPropertyHelp::GetPropertyValue(holder, kPropBuildingQuerySound, sound)) {
            base->PlaySound(1, sound);
            lot->Release();
            return;
        }
    }
    if (holder && cSCPropertyHelp::GetPropertyValue(holder, kPropQuerySound, sound)) base->PlaySound(1, sound);
    if (lot) lot->Release();
}

// @ 0x1002d4f40
bool cSC4ViewInputControlQuery::SetEditControlText(cIGZWin* win, std::uint32_t id, cIGZString& text) {
    gz::cIGZWinTextEdit* edit = ChildAs<gz::cIGZWinTextEdit>(win, id, gz::kGZIID_cIGZWinTextEdit);
    if (!edit) return false;
    edit->SetText(text, false);
    edit->ClearFlag(8);       // vslot 0x270
    edit->SetFlag(0x200);     // vslot 0x260
    edit->Release();
    return true;
}

// @ 0x1002d4fb2
bool cSC4ViewInputControlQuery::GetEditControlText(cIGZWin* win, std::uint32_t id, cIGZString& text,
                                                   std::uint32_t& length) {
    gz::cIGZWinTextEdit* edit = ChildAs<gz::cIGZWinTextEdit>(win, id, gz::kGZIID_cIGZWinTextEdit);
    if (!edit) return false;
    length = edit->GetTextLength();
    text.Resize(length);
    text.AssignFromCString(edit->GetText());
    edit->Release();
    return true;
}

// @ 0x1002d5094
bool cSC4ViewInputControlQuery::SetStaticControlText(cIGZWin* win, std::uint32_t id, const cIGZString& text) {
    gz::cIGZWinText* control = ChildAs<gz::cIGZWinText>(win, id, gz::kGZIID_cIGZWinText);
    if (!control) return false;
    static const bool trace = std::getenv("SC4_QUERYDEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "query: text %08x '%s'\n", id, text.ToChar());
    control->SetCaption(text);
    control->Release();
    return true;
}

// @ 0x1002d50dc
bool cSC4ViewInputControlQuery::SetStaticControlNumeric(cIGZWin* win, std::uint32_t id, std::uint32_t value) {
    cRZString text;
    text.Sprintf("%d", static_cast<int>(value));
    return SetStaticControlText(win, id, text);
}

// @ 0x1002d5168
bool cSC4ViewInputControlQuery::SetStaticControlNumericPercent(cIGZWin* win, std::uint32_t id, std::uint32_t value) {
    cRZString text;
    text.Sprintf("%d%%", static_cast<int>(value));
    return SetStaticControlText(win, id, text);
}

// @ 0x1002d51f4
bool cSC4ViewInputControlQuery::SetStaticControlSimoleons(cIGZWin* win, std::uint32_t id, std::int64_t value) {
    cRZString text;
    SC4MakeMoneyString(value, text);
    return SetStaticControlText(win, id, text);
}

// @ 0x1002d527a: the locale-formatted amount with the simoleon symbol appended.
bool cSC4ViewInputControlQuery::SetStaticControlSimoleonsFloat(cIGZWin* win, std::uint32_t id, double value) {
    IQueryHost* host = QueryHost();
    if (!host) return false;
    cRZString text;
    host->FormatMoneyFloat(value, text);
    cRZString symbol;
    host->LoadString(kStringGroup, kStrSimoleon, symbol);
    text.AppendString(symbol);
    return SetStaticControlText(win, id, text);
}

namespace {
// The sliders take fraction * 100 rounded to the nearest even integer: the compiled code adds 1.5 * 2^23 in float and reads the
// low mantissa bits back (@ 0x1002d5e6c, 0x1002d60e4, 0x1002d7267 ...).
int RoundedPercentForSlider(float fraction) {
#pragma clang fp contract(off)   // the multiply and the add round separately on x86 (an arm64 fused multiply-add would not)
    const float shifted = fraction * 100.0f + 12582912.0f;
    std::uint32_t bits;
    std::memcpy(&bits, &shifted, sizeof bits);
    return static_cast<int>(bits + 0xb4c00000u);
}
}  // namespace

// @ 0x1002d54a0
bool cSC4ViewInputControlQuery::SetSliderControlValue(cIGZWin* win, std::uint32_t id, int minimum, int maximum,
                                                      int value, std::int64_t money, cISC4Occupant* occupant,
                                                      tSetOrGetFn callback, std::uint32_t* array,
                                                      std::uint32_t arraySize) {
    gz::cIGZWinSlider* slider = ChildAs<gz::cIGZWinSlider>(win, id, gz::kGZIID_cIGZWinSlider);
    if (!slider) return false;
    if (minimum < maximum) {
        slider->SetMinimumValue(minimum);
        slider->SetMaximumValue(maximum);
    }
    // Quirk kept: the original sets maximum + 1 and then value, both through SetValue.
    slider->SetValue(value + 1);
    slider->SetValue(value);
    cIGZWin* sliderWin = slider->AsIGZWin();
    sliderWin->PullToFront();
    // The window keeps a counted reference to every parameter, so the variants are heap-allocated.
    cIGZVariant* existing = nullptr;
    if (sliderWin->GetParam(0x6a8cc9d6, &existing) && existing) existing->Release();
    auto* fn = new cRZVariant();
    fn->SetValVoidPtr(reinterpret_cast<void*>(callback));
    sliderWin->SetParam(0x6a8cc9d6, fn);
    auto* amount = new cRZVariant();
    amount->SetValSint64(money);
    sliderWin->SetParam(0x2aa6e8ad, amount);
    if (array) {
        auto* list = new cRZVariant();
        list->SetValVoid(array, arraySize * static_cast<std::uint32_t>(sizeof(std::uint32_t)));
        sliderWin->SetParam(0x0ab3f6db, list);
    }
    (void)occupant;
    slider->Release();
    return SetStaticControlSimoleons(
        win, id + 0x100, static_cast<std::int64_t>(static_cast<float>(money) * (static_cast<float>(value) / 100.0f) + 0.5f));
}

// @ 0x1002d5758
bool cSC4ViewInputControlQuery::GetSliderControlValue(cIGZWin* win, std::uint32_t id, int& value) {
    gz::cIGZWinSlider* slider = ChildAs<gz::cIGZWinSlider>(win, id, gz::kGZIID_cIGZWinSlider);
    if (!slider) return false;
    value = slider->GetValue();
    slider->Release();
    return true;
}

// @ 0x1002d5926
bool cSC4ViewInputControlQuery::SetPerformanceMeterValue(cIGZWin* win, std::uint32_t id, float value) {
    gz::cIGZWinBMP* meter = ChildAs<gz::cIGZWinBMP>(win, id, gz::kGZIID_cIGZWinBMP);
    if (!meter) return false;
    auto* variant = new cRZVariant();
    variant->SetValFloat32(value);
    static const bool trace = std::getenv("SC4_QUERYDEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "query: meter %08x value %.3f\n", id, value);
    meter->AsIGZWin()->SetParam(0xea563ab0, variant);   // the window keeps the counted reference
    meter->Release();
    return true;
}

// @ i386 0x0020c23c (see the header). The image is the meter's two states stacked: the full meter above, the empty one below.
void cSC4ViewInputControlQuery::DrawPerformanceMeter(gz::cIGZWinBMP* meter, float value) {
    auto* window = dynamic_cast<cGZWin*>(meter->AsIGZWin());
    void* raw = nullptr;
    if (!window || !meter->GetBMP(kGZIID_cIGZBuffer, &raw) || !raw) return;
    auto* image = static_cast<cIGZBuffer*>(raw);
    if (auto* context = static_cast<gz::cIGZDrawContext*>(window->BeginPaintFrame())) {
        cRZRect area{0, 0, window->GetW(), window->GetH()};
        const int height = area.bottom - area.top;
        const int half = static_cast<int>(image->Height() >> 1);
        const int width = static_cast<int>(image->Width());
        context->BltTiled(image, cRZRect{0, half, width, half + height}, area, 0, 0);   // the empty meter
        area.right = area.left + static_cast<int>(static_cast<float>(area.right - area.left) * value);
        if (area.right > area.left) context->BltTiled(image, cRZRect{0, 0, width, height}, area, 0, 0);   // the full part
        window->EndPaintFrame(context);
    }
    image->Release();
}

// @ i386 0x0020c3d8
bool cSC4QueryMessageFilter::DoMessage(cIGZWin* window, cGZMessage& message) {
    if (message.type != kGZMsgPaint || !window) return false;
    cIGZVariant* variant = nullptr;
    if (!window->GetParam(0xea563ab0, &variant) || !variant) return false;
    void* raw = nullptr;
    bool handled = false;
    if (window->QueryInterface(gz::kGZIID_cIGZWinBMP, &raw) && raw) {
        auto* meter = static_cast<gz::cIGZWinBMP*>(raw);
        cSC4ViewInputControlQuery::DrawPerformanceMeter(meter, variant->AsFloat32());   // variant i386 0x140: the stored scalar
        meter->Release();
        handled = true;
    }
    variant->Release();   // GetParam's reference
    return handled;
}

// ---- airport / seaport rows ------------------------------------------------------------------------------------------------
// The occupant forms read the occupant's bounding city cells (vslot 0x58) and pass the first cell to the cell form; no occupant
// answers false. The cell forms look the lot up (lot manager vslot 0x28, flag 0) and ask the port developer.
namespace {
bool PortCellOfOccupant(cISC4Occupant* occupant, int& x, int& z) {
    if (!occupant) return false;
    SC4CellRect cells{};
    occupant->GetBoundingCityCells(cells);
    x = cells.x0;
    z = cells.z0;
    return true;
}
IQueryLot* PortLotAt(int x, int z) {
    IQueryHost* host = QueryHost();
    return host && host->LotManager() ? host->LotManager()->GetLotAtCell(x, z, 0) : nullptr;
}
// The traffic meter: full below 80 % use, then falling linearly to empty at capacity (the compiled constants are 0.8f and
// 0.19999999f). An unanswered or zero-capacity developer leaves the meter empty.
float PortTrafficMeter(IQueryPortDeveloper* developer, IQueryLot* lot) {
    float meter = 0.0f;
    if (!lot || !developer) return meter;
    std::uint32_t usage = 0, capacity = 0;
    if (!developer->GetUsageAndCapacity(lot, usage, capacity) || capacity == 0) return meter;
    const float capacityF = static_cast<float>(capacity);
    if (static_cast<float>(usage) <= 0.8f * capacityF) return 1.0f;
    const float free = capacity > usage ? static_cast<float>(static_cast<std::uint64_t>(capacity - usage)) : 0.0f;
    return free / (capacityF * 0.19999999f);
}
bool PortNumeric(cIGZWin* win, std::uint32_t id, bool set, IQueryPortDeveloper* developer, int x, int z, bool wantCapacity) {
    if (!set) return true;
    IQueryLot* lot = PortLotAt(x, z);
    if (!lot) return false;
    std::uint32_t usage = 0, capacity = 0;
    if (developer) developer->GetUsageAndCapacity(lot, usage, capacity);
    return cSC4ViewInputControlQuery::SetStaticControlNumeric(win, id, wantCapacity ? capacity : usage);
}
bool PortMaintenance(cIGZWin* win, std::uint32_t id, bool set, IQueryPortDeveloper* developer, int x, int z) {
    if (!set) return true;
    IQueryLot* lot = PortLotAt(x, z);
    if (!lot || !developer) return false;
    return cSC4ViewInputControlQuery::SetStaticControlSimoleons(win, id, developer->GetMaintenanceCost(lot));
}
IQueryPortDeveloper* Airport() { IQueryHost* host = QueryHost(); return host ? host->AirportDeveloper() : nullptr; }
IQueryPortDeveloper* Seaport() { IQueryHost* host = QueryHost(); return host ? host->SeaportDeveloper() : nullptr; }
}  // namespace


// @ 0x1002d655a
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantAirTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetAirportAirTrafficVolume(win, id, set, x, z);
}

// @ 0x1002d6a9e
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetAirportMaintenanceCost(win, id, set, x, z);
}

// @ 0x1002d6b6e
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetAirportUsage(win, id, set, x, z);
}

// @ 0x1002d6c4c
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetAirportCapacity(win, id, set, x, z);
}

// @ 0x1002d6d2a
bool cSC4ViewInputControlQuery::SetOrGetSeaportOccupantUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetSeaportUsage(win, id, set, x, z);
}

// @ 0x1002d6e08
bool cSC4ViewInputControlQuery::SetOrGetSeaportOccupantCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetSeaportCapacity(win, id, set, x, z);
}

// @ 0x1002d6ee6
bool cSC4ViewInputControlQuery::SetOrGetSeaportOccupantSeaTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetSeaportSeaTrafficVolume(win, id, set, x, z);
}

// @ 0x1002d7016
bool cSC4ViewInputControlQuery::SetOrGetSeaportOccupantMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetSeaportMaintenanceCost(win, id, set, x, z);
}

// @ 0x1002d65ae
bool cSC4ViewInputControlQuery::SetOrGetAirportAirTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    if (!set) return true;
    return SetPerformanceMeterValue(win, id, PortTrafficMeter(Airport(), PortLotAt(x, z)));
}
// @ 0x1002d6f3a
bool cSC4ViewInputControlQuery::SetOrGetSeaportSeaTrafficVolume(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    if (!set) return true;
    return SetPerformanceMeterValue(win, id, PortTrafficMeter(Seaport(), PortLotAt(x, z)));
}
// @ 0x1002d6af2
bool cSC4ViewInputControlQuery::SetOrGetAirportMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortMaintenance(win, id, set, Airport(), x, z);
}
// @ 0x1002d706a
bool cSC4ViewInputControlQuery::SetOrGetSeaportMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortMaintenance(win, id, set, Seaport(), x, z);
}
// @ 0x1002d6bc2
bool cSC4ViewInputControlQuery::SetOrGetAirportUsage(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortNumeric(win, id, set, Airport(), x, z, false);
}
// @ 0x1002d6ca0
bool cSC4ViewInputControlQuery::SetOrGetAirportCapacity(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortNumeric(win, id, set, Airport(), x, z, true);
}
// @ 0x1002d6d7e
bool cSC4ViewInputControlQuery::SetOrGetSeaportUsage(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortNumeric(win, id, set, Seaport(), x, z, false);
}
// @ 0x1002d6e5c
bool cSC4ViewInputControlQuery::SetOrGetSeaportCapacity(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    return PortNumeric(win, id, set, Seaport(), x, z, true);
}

// ---- school / hospital / library rows ---------------------------------------------------------------------------------------
namespace {
IQueryResidentialSim* ResidentialSim() { IQueryHost* host = QueryHost(); return host ? host->ResidentialSim() : nullptr; }
bool GetEducationRecord(cISC4Occupant* occupant, bool hospital, QueryEducationRecord& record) {
    IQueryResidentialSim* sim = ResidentialSim();
    if (!sim) return false;
    return hospital ? sim->GetHospitalQueryData(occupant, record) : sim->GetSchoolQueryData(occupant, record);
}
std::uint32_t gSchoolSliderIds[4] = {0x101a, 0x101b, 0x101d, 0x101f};   // 0x100b05330: rows refreshed when the staff slider moves
std::uint32_t gHospitalSliderIds[4] = {0x1023, 0x1024, 0, 0};           // 0x100b05340
// The meter rows: the grade of the school or hospital, false when the simulator has no data for the occupant.
bool EducationGrade(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, bool hospital) {
    if (!set) return true;
    QueryEducationRecord record;
    if (!GetEducationRecord(occupant, hospital, record)) return false;
    return cSC4ViewInputControlQuery::SetPerformanceMeterValue(win, id, record.grade);
}
// The count rows (students, patients, books borrowed): the record's count, printed when the simulator answered.
bool EducationCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, bool hospital) {
    QueryEducationRecord record;
    bool answered = GetEducationRecord(occupant, hospital, record);
    if (set && answered) answered = cSC4ViewInputControlQuery::SetStaticControlNumeric(win, id, record.count);
    return answered;
}
// The capacity rows ask the simulator whether or not they print.
bool EducationCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, bool wantSecond) {
    std::uint32_t first = 0, second = 0;
    if (IQueryResidentialSim* sim = ResidentialSim()) sim->EstimateCurrentOccupantCapacity(occupant, first, second);
    if (!set) return true;
    return cSC4ViewInputControlQuery::SetStaticControlNumeric(win, id, wantSecond ? second : first);
}
// The funding sliders: set shows the record's fraction and cost; get reads the slider back (percent * 0.01) and stores both
// fractions, the one that moved and the other from the record.
bool EducationFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, bool hospital, bool second,
                      cSC4ViewInputControlQuery::tSetOrGetFn self, std::uint32_t* ids, std::uint32_t idCount) {
    QueryEducationRecord record;
    if (!GetEducationRecord(occupant, hospital, record)) return false;
    if (set) {
        const float fraction = second ? record.secondFunding : record.staffFunding;
        const std::int32_t cost = second ? record.secondCost : record.staffCost;
        cSC4ViewInputControlQuery::SetSliderControlValue(win, id, 1, 0, RoundedPercentForSlider(fraction),
                                                         static_cast<std::int64_t>(static_cast<std::uint32_t>(cost)), occupant, self, ids,
                                                         idCount);
        return true;
    }
    int value = 0;
    cSC4ViewInputControlQuery::GetSliderControlValue(win, id, value);
    const float moved = static_cast<float>(value) * 0.01f;
    if (IQueryResidentialSim* sim = ResidentialSim())
        sim->SetOccupantFundingPercentages(occupant, second ? record.staffFunding : moved, second ? moved : record.secondFunding,
                                           !hospital);
    return true;
}
}  // namespace

// @ 0x1002d7142
bool cSC4ViewInputControlQuery::SetOrGetSchoolGrade(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationGrade(win, id, set, occupant, false);
}
// @ 0x1002d76e8
bool cSC4ViewInputControlQuery::SetOrGetHospitalGrade(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationGrade(win, id, set, occupant, true);
}
// @ 0x1002d7530
bool cSC4ViewInputControlQuery::SetOrGetSchoolStudentCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCount(win, id, set, occupant, false);
}
// @ 0x1002d75ea (the library reads the school record's count too)
bool cSC4ViewInputControlQuery::SetOrGetLibraryBooksBorrowedCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCount(win, id, set, occupant, false);
}
// @ 0x1002d7ad0
bool cSC4ViewInputControlQuery::SetOrGetHospitalPatientCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCount(win, id, set, occupant, true);
}
// @ 0x1002d748c
bool cSC4ViewInputControlQuery::SetOrGetSchoolTeacherCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCapacity(win, id, set, occupant, true);
}
// @ 0x1002d74de
bool cSC4ViewInputControlQuery::SetOrGetSchoolDeskCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCapacity(win, id, set, occupant, false);
}
// @ 0x1002d75dc: the museum's tickets are the desk count
bool cSC4ViewInputControlQuery::SetOrGetMuseumExhibitTicketsAvailable(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetSchoolDeskCount(win, id, set, occupant);
}
// @ 0x1002d7696
bool cSC4ViewInputControlQuery::SetOrGetLibraryBooksInCollectionCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCapacity(win, id, set, occupant, false);
}
// @ 0x1002d7a2c
bool cSC4ViewInputControlQuery::SetOrGetHospitalDoctorCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCapacity(win, id, set, occupant, true);
}
// @ 0x1002d7a7e
bool cSC4ViewInputControlQuery::SetOrGetHospitalBedCount(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationCapacity(win, id, set, occupant, false);
}
// @ 0x1002d71fc
bool cSC4ViewInputControlQuery::SetOrGetSchoolLocalStaffFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationFunding(win, id, set, occupant, false, false, &SetOrGetSchoolLocalStaffFunding, gSchoolSliderIds, 4);
}
// @ 0x1002d7346
bool cSC4ViewInputControlQuery::SetOrGetSchoolLocalBusFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationFunding(win, id, set, occupant, false, true, &SetOrGetSchoolLocalBusFunding, nullptr, 0);
}
// @ 0x1002d77a2
bool cSC4ViewInputControlQuery::SetOrGetHospitalLocalStaffFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationFunding(win, id, set, occupant, true, false, &SetOrGetHospitalLocalStaffFunding, gHospitalSliderIds, 4);
}
// @ 0x1002d78e8
bool cSC4ViewInputControlQuery::SetOrGetHospitalLocalAmbulanceFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return EducationFunding(win, id, set, occupant, true, true, &SetOrGetHospitalLocalAmbulanceFunding, nullptr, 0);
}

// ---- landfill / incinerator / recycling / power rows ------------------------------------------------------------------------
namespace {
IQueryPollutionSim* PollutionSim() { IQueryHost* host = QueryHost(); return host ? host->PollutionSim() : nullptr; }
IQueryPowerSim* PowerSim() { IQueryHost* host = QueryHost(); return host ? host->PowerSim() : nullptr; }
IQueryLandfillDeveloper* Landfill() { IQueryHost* host = QueryHost(); return host ? host->LandfillDeveloper() : nullptr; }
// full up to 80 % use, then falling to empty at capacity (compiled constants 0.8f / 0.19999999f); no capacity leaves it empty
float UsageMeter(std::uint32_t usage, std::uint32_t capacity) {
    if (capacity == 0) return 0.0f;
    const float capacityF = static_cast<float>(capacity);
    if (static_cast<float>(usage) <= capacityF * 0.8f) return 1.0f;
    const float free = capacity > usage ? static_cast<float>(static_cast<std::uint64_t>(capacity - usage)) : 0.0f;
    return free / (capacityF * 0.19999999f);
}
// cvttss2si r64 then the low 32 bits: out-of-range and NaN give INT64_MIN, whose low half is 0
std::uint32_t TruncatedUnsigned(float value) {
    if (!(value > -9.2233720368547758e18f && value < 9.2233720368547758e18f)) return 0;
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(value));
}
}  // namespace

// @ 0x1002d7b7c
bool cSC4ViewInputControlQuery::SetOrGetLandfillUsage(cIGZWin* win, std::uint32_t id, bool set, int, int) {
    if (!set) return true;
    std::uint32_t usage = 0, capacity = 0;
    if (IQueryLandfillDeveloper* landfill = Landfill()) landfill->GetLandfillUsage(usage, capacity);
    SetPerformanceMeterValue(win, id, UsageMeter(usage, capacity));
    return true;
}
// @ 0x1002d7c22: last month's landfilled garbage scaled by the garbage factor
bool cSC4ViewInputControlQuery::SetOrGetLandfillNetTrashThisMonth(cIGZWin* win, std::uint32_t id, bool set, int, int) {
    if (!set) return true;
    IQueryPollutionSim* pollution = PollutionSim();
    if (!pollution) return false;
    const std::int64_t landfilled = pollution->GarbageLandfilledPrevMonth();
    const float scale = pollution->GarbageScalingFactor();
    return SetStaticControlNumeric(win, id, TruncatedUnsigned(scale * static_cast<float>(landfilled)));
}

// @ 0x1002d7c92: the meter takes the efficiency as a whole number of percent
bool cSC4ViewInputControlQuery::SetOrGetIncineratorEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    float efficiency = 0.0f;
    if (IQueryPollutionSim* pollution = PollutionSim()) pollution->CurrentOccupantEfficiency(occupant, efficiency);
    return SetPerformanceMeterValue(win, id, static_cast<float>(TruncatedUnsigned(efficiency * 100.0f)));
}
// @ 0x1002d7cfe
bool cSC4ViewInputControlQuery::SetOrGetIncineratorPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t used = 0, capacity = 0, percent = 0;
    if (IQueryPollutionSim* pollution = PollutionSim()) {
        pollution->IncineratorUsedCapacity(occupant, used);
        pollution->IncineratorCurrentCapacity(occupant, capacity);
    }
    if (capacity != 0) percent = (used * 100u) / capacity;
    return SetStaticControlNumericPercent(win, id, percent);
}
// @ 0x1002d7d84
bool cSC4ViewInputControlQuery::SetOrGetIncineratorTrashIncinerated(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t used = 0;
    float scale = 0.0f;
    if (IQueryPollutionSim* pollution = PollutionSim()) {
        pollution->IncineratorUsedCapacity(occupant, used);
        scale = pollution->GarbageScalingFactor();
    }
    return SetStaticControlNumeric(win, id, TruncatedUnsigned(scale * static_cast<float>(used)));
}
// @ 0x1002d8378
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyTrashIncinerated(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t used = 0;
    float scale = 0.0f;
    if (IQueryPollutionSim* pollution = PollutionSim()) {
        pollution->WasteToEnergyUsedCapacity(occupant, used);
        scale = pollution->GarbageScalingFactor();
    }
    return SetStaticControlNumeric(win, id, TruncatedUnsigned(scale * static_cast<float>(used)));
}

// @ 0x1002d7e5c: current over maximum capacity, at most 1
bool cSC4ViewInputControlQuery::SetOrGetRecyclingCenterEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    float maximum = 0.0f, current = 0.0f;
    if (IQueryPollutionSim* pollution = PollutionSim()) {
        pollution->RecyclingCenterMaxCapacity(occupant, maximum);
        pollution->RecyclingCenterCurrentCapacity(occupant, current);
    }
    float efficiency = 0.0f;
    if (current > 0.0f) efficiency = current / maximum;   // kSC4PercentageZero
    return SetPerformanceMeterValue(win, id, efficiency < 1.0f ? efficiency : 1.0f);
}
// @ 0x1002d7ef6: the share of the garbage that was recycled, over the centre's current capacity, as a percent
bool cSC4ViewInputControlQuery::SetOrGetRecyclingCenterPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPollutionSim* pollution = PollutionSim();
    float recycledShare = 0.0f, current = 0.0f;
    if (pollution) {
        const std::int64_t produced = pollution->GarbageProducedPrevMonth();
        const std::int64_t recycled = pollution->GarbageRecycledPrevMonth();
        if (produced != 0) recycledShare = static_cast<float>(recycled) / static_cast<float>(produced);
        pollution->RecyclingCenterCurrentCapacity(occupant, current);
    }
    float fraction = 0.0f;
    if (current > 0.0f) {
        fraction = recycledShare / current;
        if (fraction > 1.0f) fraction = 1.0f;
    }
    return SetStaticControlNumericPercent(win, id, TruncatedUnsigned(fraction * 100.0f));
}
// @ 0x1002d7fc8: the recycled garbage shared between the recycling centres
bool cSC4ViewInputControlQuery::SetOrGetRecyclingCenterTrashRecycled(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant*) {
    if (!set) return true;
    IQueryPollutionSim* pollution = PollutionSim();
    std::uint32_t result = 0;
    if (pollution) {
        const std::int64_t recycled = pollution->GarbageRecycledPrevMonth();
        const float scale = pollution->GarbageScalingFactor();
        const int centres = pollution->RecyclingCenterCount();
        if (centres != 0) result = static_cast<std::uint32_t>(static_cast<std::int64_t>(scale * static_cast<float>(recycled)) / centres);
    }
    return SetStaticControlNumeric(win, id, result);
}

// @ 0x1002d8064 and its power plant twin @ 0x1002d80a2
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPowerSim* power = PowerSim();
    return SetPerformanceMeterValue(win, id, power ? power->GetCurrentPlantEfficiencyPercent(occupant) : 0.0f);
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantEfficiency(win, id, set, occupant);
}
// @ 0x1002d80ee (the waste-to-energy plant @ 0x1002d80e0 forwards): used over capacity as a whole percent
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t capacity = 0, used = 0, percent = 0;
    if (IQueryPowerSim* power = PowerSim()) power->GetOccupantPowerProduced(occupant, capacity, used);
    if (capacity != 0) percent = (used * 100u) / capacity;
    return SetStaticControlNumericPercent(win, id, percent);
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPercentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantPercentCapacity(win, id, set, occupant);
}
// @ 0x1002d81ae / 0x1002d8162: always answers true, even when the number could not be shown
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantMaxPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (set) {
        std::uint32_t maximum = 0;
        if (IQueryPowerSim* power = PowerSim()) power->GetOccupantMaxPowerProduced(occupant, maximum);
        SetStaticControlNumeric(win, id, maximum);
    }
    return true;
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyMaxPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantMaxPowerOutputCapacity(win, id, set, occupant);
}
// @ 0x1002d8208 (twin @ 0x1002d81fa): the first figure of the produced pair
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantCurrentPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t capacity = 0, used = 0;
    if (IQueryPowerSim* power = PowerSim()) power->GetOccupantPowerProduced(occupant, capacity, used);
    return SetStaticControlNumeric(win, id, capacity);
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyCurrentPowerOutputCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantCurrentPowerOutputCapacity(win, id, set, occupant);
}
// @ 0x1002d8272 (twin @ 0x1002d8264): the second figure of the produced pair
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantPowerUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (set) {
        std::uint32_t capacity = 0, used = 0;
        if (IQueryPowerSim* power = PowerSim()) power->GetOccupantPowerProduced(occupant, capacity, used);
        SetStaticControlNumeric(win, id, used);
    }
    return true;
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPowerUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantPowerUsed(win, id, set, occupant);
}
// @ 0x1002d82d8 (twin @ 0x1002d82ca): the monthly cost over the first figure of the produced pair
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    std::uint32_t capacity = 0, used = 0;
    double perUnit = 0.0;
    IQueryPowerSim* power = PowerSim();
    if (power) power->GetOccupantPowerProduced(occupant, capacity, used);
    if (capacity != 0) {
        std::int64_t cost = 0;
        if (power) power->GetMonthlyPowerGenerationCost(occupant, cost);
        perUnit = static_cast<double>(cost) / static_cast<double>(capacity);
    }
    return SetStaticControlSimoleonsFloat(win, id, perUnit);
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantCostPerUnit(win, id, set, occupant);
}
// @ 0x1002d843e (twin @ 0x1002d83f4)
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPowerSim* power = PowerSim();
    const float condition = power ? power->GetCurrentPlantConditionPercent(occupant) : 0.0f;
    return SetStaticControlNumericPercent(win, id, TruncatedUnsigned(condition * 100.0f));
}
bool cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetPowerPlantPercentCondition(win, id, set, occupant);
}
// @ 0x1002d8488: the funding slider shows the plant's funding fraction and monthly cost; moving it stores the fraction
bool cSC4ViewInputControlQuery::SetOrGetPowerPlantLocalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    IQueryPowerSim* power = PowerSim();
    if (set) {
        float fraction = 0.0f;
        std::int64_t cost = 0;
        if (!power || !power->GetPowerPlantFundingPercentage(occupant, fraction)) return false;
        if (!power->GetMonthlyPowerGenerationCost(occupant, cost)) return false;
        return SetSliderControlValue(win, id, 1, 0, RoundedPercentForSlider(fraction), cost, occupant,
                                     &SetOrGetPowerPlantLocalFunding, nullptr, 0);
    }
    int value = 0;
    GetSliderControlValue(win, id, value);
    if (power) power->SetPowerPlantFundingPercentage(occupant, static_cast<float>(value) * 0.01f);
    return true;
}

// ---- water building rows ---------------------------------------------------------------------------------------------------
namespace {
IQueryPlumbingSim* PlumbingSim() { IQueryHost* host = QueryHost(); return host ? host->PlumbingSim() : nullptr; }
// The water source (0x48f23a7e: 0 fresh, 1 salt, 2 aquifer) is fresh or salt water (SC4SIM's WaterBuildingPropertyUtil).
bool IsNonAquiferWaterSource(cISC4Occupant* occupant) {
    std::uint8_t source = 0;
    cISCPropertyHolder* holder = occupant ? occupant->AsPropertyHolder() : nullptr;
    return holder && cSCPropertyHelp::GetPropertyValue(holder, 0x48f23a7e, source) && source != 2;
}
constexpr std::uint32_t kStrPumpWorking = 0x0a5d4f43, kStrPumpBroken = 0x2a5d4f3b;
}  // namespace

// SC4QueryUIHooks.dll's SendCustomToolTipMessage with SC4SIM.dll's water building target (AdvancedWater WaterToolTipTarget):
// a water producer's name, the utility tool tip picture (0x1441620a) and the water meter (0x14416219) at its efficiency; a fresh
// or salt water pump that produces nothing shows 0, one shut down by pollution says so instead.
bool cSC4ViewInputControlQuery::CustomBuildingToolTip(cRZString& title, cRZString& text, std::uint32_t& icon, std::uint32_t& meter,
                                                      float& meterValue) {
    const native::DllMods& mods = native::DllModsOn();
    if (!mods.queryUiHooks || !mods.sim || !mods.simSettings.advancedWater) return false;
    IQueryHost* host = QueryHost();
    IQueryPlumbingSim* plumbing = PlumbingSim();
    if (!host || IsDebugQueryEnabled() || !plumbing || !occupant_ || !occupant_->IsOccupantGroup(0x1401)) return false;
    cRZString name;
    GetOccupantName(occupant_, name);
    if (name.Strlen() == 0) return false;
    std::uint32_t current = 0, maximum = 0;
    float efficiency = 0.0f;
    bool polluted = false;
    if (!plumbing->GetWaterProducerInfo(occupant_, &current, &maximum, &efficiency, &polluted, nullptr)) return false;
    cRZString message;
    if (polluted) {
        host->LoadString(0xea5524eb, 0x4a5fb66a, message);
        if (message.Strlen() == 0) return false;
    }
    title = name;
    text = message;
    icon = 0x1441620a;
    meter = 0x14416219;
    meterValue = efficiency;
    if (!polluted && current == 0 && maximum > 0 && IsNonAquiferWaterSource(occupant_)) meterValue = 0.0f;
    return true;
}

// @ 0x1002d859e (the treatment plant @ 0x1002daf82 forwards)
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    float efficiency = 0.0f;
    if (const native::DllMods& mods = native::DllModsOn(); mods.sim && mods.simSettings.advancedWater) {
        // SC4SIM.dll's Advanced Water Management (Windows hook of 004c42f0 in both query table entries): the meter shows the
        // efficiency as a percent, and a fresh or salt water pump that produces nothing (too far from its water, not
        // shut down by pollution) shows 0.
        std::uint32_t current = 0, maximum = 0;
        bool polluted = false;
        if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, &current, &maximum, &efficiency, &polluted, nullptr)) return false;
        float percent = efficiency * 100.0f;
        if (current == 0 && maximum > 0 && !polluted && IsNonAquiferWaterSource(occupant)) percent = 0.0f;
        return SetPerformanceMeterValue(win, id, percent);
    }
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, nullptr, nullptr, &efficiency, nullptr, nullptr)) return false;
    return SetPerformanceMeterValue(win, id, efficiency);
}
bool cSC4ViewInputControlQuery::SetOrGetWaterTreatmentPlantEfficiency(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetWaterBuildingEfficiency(win, id, set, occupant);
}
// @ 0x1002d860e: water used over the current capacity, as a whole percent
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingUsagePercent(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    std::uint32_t current = 0, used = 0, percent = 0;
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, &current, nullptr, nullptr, nullptr, &used)) return false;
    if (current != 0) percent = (used * 100u) / current;
    return SetStaticControlNumericPercent(win, id, percent);
}
// @ 0x1002d868e / 0x1002d86f2 / 0x1002d875a: one figure of the producer info
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingMaxCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    std::uint32_t maximum = 0;
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, nullptr, &maximum, nullptr, nullptr, nullptr)) return false;
    return SetStaticControlNumeric(win, id, maximum);
}
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingCurrentCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    std::uint32_t current = 0;
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, &current, nullptr, nullptr, nullptr, nullptr)) return false;
    return SetStaticControlNumeric(win, id, current);
}
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingWaterUsed(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    std::uint32_t used = 0;
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, nullptr, nullptr, nullptr, nullptr, &used)) return false;
    return SetStaticControlNumeric(win, id, used);
}
// @ 0x1002d87c0: the monthly upkeep over the current capacity
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingCostPerUnit(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    std::uint32_t current = 0;
    std::int64_t cost = 0;
    if (!plumbing || !plumbing->GetWaterProducerInfo(occupant, &current, nullptr, nullptr, nullptr, nullptr) ||
        !plumbing->GetOccupantMonthlyUpkeepCost(occupant, cost))
        return false;
    const double perUnit = current == 0 ? 0.0 : static_cast<double>(cost) / static_cast<double>(current);
    return SetStaticControlSimoleonsFloat(win, id, perUnit);
}
// @ 0x1002d8860: the pump's state as a word
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingPumpCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPlumbingSim* plumbing = PlumbingSim();
    bool pumpWorking = false;
    if (!host || !plumbing || !plumbing->GetWaterProducerInfo(occupant, nullptr, nullptr, nullptr, &pumpWorking, nullptr)) return false;
    cRZString text;
    host->LoadString(kStringGroup, pumpWorking ? kStrPumpWorking : kStrPumpBroken, text);
    return SetStaticControlText(win, id, text);
}
// @ 0x1002d894c: the producer's condition as a whole percent (0 when the simulator has none)
bool cSC4ViewInputControlQuery::SetOrGetWaterBuildingPercentCondition(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryPlumbingSim* plumbing = PlumbingSim();
    float condition = 0.0f;
    std::uint32_t percent = 0;
    if (plumbing && plumbing->GetWaterProducerConditionPercent(occupant, condition)) percent = TruncatedUnsigned(condition * 100.0f);
    return SetStaticControlNumericPercent(win, id, percent);
}

// ---- landmark rows / the transit station's global funding ---------------------------------------------------------------------
namespace {
constexpr std::uint32_t kPurposeTransitFunding = 0xc921ceeb;   // the department the transit rows read (GetDepartmentBudget argument)
constexpr std::uint32_t kPropLandmarkBudgetPurpose = 0xaa59670c;
constexpr std::uint32_t kPropLandmarkHomage = 0xaa5c23fa;
IQueryBudgetSim* BudgetSim() { IQueryHost* host = QueryHost(); return host ? host->BudgetSim() : nullptr; }
}  // namespace

// @ 0x1002d8e3c: the department's funding fraction as a whole percent (0 without a department)
bool cSC4ViewInputControlQuery::SetOrGetTransitStationGlobalFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant*) {
    if (!set) return true;
    IQueryBudgetSim* budget = BudgetSim();
    float fraction = 0.0f;
    std::uint32_t percent = 0;
    if (budget && budget->DepartmentFundingFraction(kPurposeTransitFunding, fraction)) percent = TruncatedUnsigned(fraction * 100.0f);
    return SetStaticControlNumericPercent(win, id, percent);
}
// @ 0x1002d8e9e: the landmark's budget item cost
bool cSC4ViewInputControlQuery::SetOrGetLandmarkFunding(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryBudgetSim::Item item;
    if (IQueryBudgetSim* budget = BudgetSim()) budget->GetBudgetItemForPurpose(occupant->AsPropertyHolder(), kPropLandmarkBudgetPurpose, item);
    return SetStaticControlSimoleons(win, id, item.cost);
}
// @ 0x1002d8f14: the item's cost scaled by its department's funding fraction (float multiply, truncated)
bool cSC4ViewInputControlQuery::SetOrGetLandmarkMaintenance(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryBudgetSim* budget = BudgetSim();
    IQueryBudgetSim::Item item;
    float fraction = 0.0f;
    if (budget) {
        budget->GetBudgetItemForPurpose(occupant->AsPropertyHolder(), kPropLandmarkBudgetPurpose, item);
        budget->DepartmentFundingFraction(item.department, fraction);
    }
    return SetStaticControlSimoleons(win, id, static_cast<std::int64_t>(static_cast<float>(item.cost) * fraction));
}
// @ 0x1002d8fc4: the landmark's homage text, a string named by a resource key property
bool cSC4ViewInputControlQuery::SetOrGetLandmarkHomage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    cGZPersistResourceKey key;
    if (!host || !cSCPropertyHelp::GetPropertyValue(occupant->AsPropertyHolder(), kPropLandmarkHomage, key)) return false;
    cRZString text;
    host->LoadString(key.group, key.instance, text);
    return SetStaticControlText(win, id, text);
}

// ---- transit station rows ---------------------------------------------------------------------------------------------------
namespace {
// The station data under the occupant: its position -> city cell -> the traffic simulator's query (vslot 0x118).
bool TransitDataOf(cISC4Occupant* occupant, IQueryTrafficSim::TransitData& data) {
    IQueryHost* host = QueryHost();
    IQueryCity* city = host ? host->City() : nullptr;
    IQueryTrafficSim* traffic = host ? host->TrafficSim() : nullptr;
    float position[3] = {0.0f, 0.0f, 0.0f};
    occupant->GetPosition(position);
    int cellX = 0, cellZ = 0;
    if (city) city->PositionToCell(position[0], position[2], cellX, cellZ);
    return traffic && traffic->GetTransitSwitchQueryData(cellX, cellZ, data);
}
}  // namespace

// @ 0x1002d89b0: served over actual usage, at most 1 (full when nothing is in use); nothing served leaves the meter empty
bool cSC4ViewInputControlQuery::SetOrGetTransitStationServiceQuality(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryTrafficSim::TransitData data;
    float quality = 0.0f;
    if (TransitDataOf(occupant, data) && data.served != 0) {
        if (data.usage == 0) {
            quality = 1.0f;
        } else {
            quality = static_cast<float>(static_cast<std::uint32_t>(data.served)) / static_cast<float>(static_cast<std::uint32_t>(data.usage));
            if (quality > 1.0f) quality = 1.0f;
        }
    }
    return SetPerformanceMeterValue(win, id, quality);
}
// @ 0x1002d8aae: usage over capacity as a whole percent
bool cSC4ViewInputControlQuery::SetOrGetTransitStationUsagePercent(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryTrafficSim::TransitData data;
    std::uint32_t percent = 0;
    if (TransitDataOf(occupant, data) && data.capacity != 0) {
        const float ratio = static_cast<float>(static_cast<std::uint32_t>(data.usage)) / static_cast<float>(static_cast<std::uint32_t>(data.capacity));
        percent = TruncatedUnsigned(ratio * 100.0f);
    }
    return SetStaticControlNumericPercent(win, id, percent);
}
// @ 0x1002d8ba2 / 0x1002d8c80 / 0x1002d8d5e: one figure each; false when the simulator has no station there
bool cSC4ViewInputControlQuery::SetOrGetTransitStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryTrafficSim::TransitData data;
    if (!TransitDataOf(occupant, data)) return false;
    return SetStaticControlSimoleons(win, id, static_cast<std::int64_t>(static_cast<std::uint32_t>(data.maintenance)));
}
bool cSC4ViewInputControlQuery::SetOrGetTransitStationActualUsage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryTrafficSim::TransitData data;
    if (!TransitDataOf(occupant, data)) return false;
    return SetStaticControlNumeric(win, id, static_cast<std::uint32_t>(data.usage));
}
bool cSC4ViewInputControlQuery::SetOrGetTransitStationMaxCapacity(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryTrafficSim::TransitData data;
    if (!TransitDataOf(occupant, data)) return false;
    return SetStaticControlNumeric(win, id, static_cast<std::uint32_t>(data.capacity));
}

// ---- RCI building rows: occupancy, customers, land value, the goofy stat -------------------------------------------------------
namespace {
// The lot under an occupant: position -> city cell -> lot manager (flag 0).
IQueryLot* LotUnder(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IQueryCity* city = host ? host->City() : nullptr;
    float position[3] = {0.0f, 0.0f, 0.0f};
    occupant->GetPosition(position);
    int cellX = 0, cellZ = 0;
    if (city) city->PositionToCell(position[0], position[2], cellX, cellZ);
    return host && host->LotManager() ? host->LotManager()->GetLotAtCell(cellX, cellZ, 0) : nullptr;
}
}  // namespace

// @ 0x1002d9baa: the lot's capacity for its occupant wealth, else the building's profile capacity
std::uint32_t cSC4ViewInputControlQuery::GetOccupantCapacity(cISC4Occupant* occupant) {
    IQueryLot* lot = LotUnder(occupant);
    if (!lot) return 0;
    std::uint16_t capacity = lot->GetCapacity(lot->GetOccupantWealth());
    if (capacity == 0) {
        void* building = nullptr;
        if (occupant->QueryInterface(kIID_cISC4BuildingOccupant, &building)) {
            auto* profile = static_cast<cISC4BuildingOccupant*>(building);   // interface 0x87dda3a9 (the real class's)
            capacity = profile->GetBuildingProfile().capacity;
            profile->Release();
        }
    }
    return capacity;
}
// @ 0x1002d9a92: capacity times the lot's occupancy (the original also looks up the building profile and developer type and
// drops them), 0 without a lot or a building
std::uint32_t cSC4ViewInputControlQuery::GetCurrentOccupancyValue(cISC4Occupant* occupant) {
    IQueryLot* lot = LotUnder(occupant);
    if (!lot) return 0;
    lot->GetOccupantWealth();
    if (lot->GetBuildingType(true) == 0) return 0;
    const float occupancy = lot->GetOccupancy();
    return TruncatedUnsigned(static_cast<float>(GetOccupantCapacity(occupant)) * occupancy);
}
// @ 0x1002da05e
int cSC4ViewInputControlQuery::GetLandValue(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IQueryCity* city = host ? host->City() : nullptr;
    float position[3] = {0.0f, 0.0f, 0.0f};
    occupant->GetPosition(position);
    int cellX = 0, cellZ = 0;
    if (city) city->PositionToCell(position[0], position[2], cellX, cellZ);
    IQueryLandValueSim* landValue = host ? host->LandValueSim() : nullptr;
    return landValue ? landValue->GetLandValueType(cellX, cellZ) : 0;
}

// @ 0x1002d9ca8: "current/capacity"
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingCurrentOccupancy(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (occupant && set) {
        const std::uint32_t current = GetCurrentOccupancyValue(occupant);
        const std::uint32_t capacity = GetOccupantCapacity(occupant);
        cRZString text;
        text.Sprintf("%d/%d", current, capacity);
        SetStaticControlText(win, id, text);
    }
    return true;
}
// @ 0x1002d9d5e: the capacity, left alone when it is 0
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingMaxOccupancy(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (occupant && set) {
        const std::uint32_t capacity = GetOccupantCapacity(occupant);
        if (capacity != 0) {
            cRZString text;
            text.Sprintf("%d", capacity);
            SetStaticControlText(win, id, text);
        }
    }
    return true;
}
// @ 0x1002dac26: occupancy over capacity as a number (a zero capacity divides to infinity, as compiled)
bool cSC4ViewInputControlQuery::SetOrGetCommercialServiceBuildingCustomers(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (occupant && set) {
        const std::uint32_t current = GetCurrentOccupancyValue(occupant);
        const std::uint32_t capacity = GetOccupantCapacity(occupant);
        SetStaticControlNumeric(win, id, TruncatedUnsigned((static_cast<float>(current) * 100.0f) / static_cast<float>(capacity)));
    }
    return true;
}
// @ 0x1002da28c: land value in three words (the lowest word also stands for anything unknown)
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingLandValue(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (occupant && set) {
        IQueryHost* host = QueryHost();
        const int value = GetLandValue(occupant);
        cRZString text;
        std::uint32_t instance = 0x4a5fe266;
        if (value == 3) instance = 0xaa5fe249;
        else if (value == 2) instance = 0x0a5fe260;
        if (host) host->LoadString(kStringGroup, instance, text);
        SetStaticControlText(win, id, text);
    }
    return true;
}

// @ 0x1002d6944: the mayor rating pushed through the property's curve (identity 0..256 without one)
bool cSC4ViewInputControlQuery::SetOrGetGoofyStat(cIGZWin* win, std::uint32_t id, bool set, cISCPropertyHolder* holder, std::uint32_t propertyId) {
    if (!set) return true;
    cSC4ResponseCurve curve;
    curve.SetResponseCurveData(std::vector<SC4Point>{SC4Point{0.0f, 0.0f}, SC4Point{256.0f, 256.0f}});
    if (holder) {
        if (cISCProperty* property = holder->GetProperty(propertyId)) {
            const cIGZVariant* value = property->GetPropertyValue();
            curve.SetResponseCurveData(value->RefFloat32(), value->GetCount());
        }
    }
    IQueryHost* host = QueryHost();
    IQueryAuraSim* aura = host ? host->AuraSim() : nullptr;
    const int rating = aura ? aura->GetMayorRating() : 0;
    return SetStaticControlNumeric(win, id, TruncatedUnsigned(curve.GetOutputValue(static_cast<float>(rating))));
}
// @ 0x1002dac96
bool cSC4ViewInputControlQuery::SetOrGetOccupantGoofyStat(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return SetOrGetGoofyStat(win, id, set, occupant->AsPropertyHolder(), 0xaa60e745);
}
// @ 0x1002d68bc: the tuning exemplar {0x6534284a, 0x67cd5fa1, 0xca270e9d}'s goofy stat curve; false when it is missing, also when clearing
bool cSC4ViewInputControlQuery::SetOrGetAirportLostLuggage(cIGZWin* win, std::uint32_t id, bool set, int, int) {
    IQueryHost* host = QueryHost();
    cGZPersistResourceKey key;
    key.type = 0x6534284a;
    key.group = 0x67cd5fa1;
    key.instance = 0xca270e9d;
    cISCPropertyHolder* holder = host ? host->GetTuningProperties(key) : nullptr;
    if (!holder) return false;
    return SetOrGetGoofyStat(win, id, set, holder, 0xaa60e745);
}
// @ 0x1002d6876
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantLostLuggage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    int x = 0, z = 0;
    if (!PortCellOfOccupant(occupant, x, z)) return false;
    return SetOrGetAirportLostLuggage(win, id, set, x, z);
}

// ---- RCI rating rows --------------------------------------------------------------------------------------------------------
namespace {
// cvttss2si r32: out-of-range and NaN give INT32_MIN
int TruncatedInt(float value) {
    if (!(value > -2147483648.0f && value < 2147483648.0f)) return INT32_MIN;
    return static_cast<int>(value);
}
// The three-way ranking the "bad is high" maps share (pollution, garbage): below the low threshold the rating is bad (2) with the
// magnitude negated, below the high one neutral (1), else good (0) with half the value.
std::uint32_t RankBadWhenHigh(int value, int low, int high, int& out) {
    if (value < low) { out = -value; return 2; }
    if (value < high) { out = 0; return 1; }
    out = value / 2;
    return 0;
}
// The mirror for the "good is high" maps (school, hospital): bad 0, neutral 1, good 2.
std::uint32_t RankGoodWhenHigh(int value, int low, int high, int& out) {
    if (value < low) { out = -value; return 0; }
    if (value < high) { out = 0; return 1; }
    out = value / 2;
    return 2;
}
}  // namespace

// @ 0x1002cf38e: the pollution curves (index 2 is never added; the original reaches index 3 through it) over the pollution maps
std::uint32_t cSC4ViewInputControlQuery::GetSubjectivePollution(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(0, low, high);
    int sum = 0;
    for (int map = 0; map < 4; ++map) {
        const cSC4ResponseCurve* curve = developer->PollutionCurve(map);
        if (!curve || map == 2) continue;
        const float reading = static_cast<float>(host ? host->PollutionMapValue(map, x, z) : 0);
        sum = TruncatedInt(static_cast<float>(sum) + curve->GetOutputValue(reading));
    }
    return RankBadWhenHigh(sum, low, high, value);
}
// @ 0x1002cf488: pollution map 2 through the third curve
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveGarbage(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(1, low, high);
    int reading = 0;
    if (const cSC4ResponseCurve* curve = developer->PollutionCurve(2))
        reading = TruncatedInt(curve->GetOutputValue(static_cast<float>(host ? host->PollutionMapValue(2, x, z) : 0)));
    return RankBadWhenHigh(reading, low, high, value);
}
// @ 0x1002cf544 / 0x1002cf5fe: with no curve the rating is neutral and the value 0
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveSchoolGrade(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(2, low, high);
    const cSC4ResponseCurve* curve = developer->SchoolCurve();
    if (!curve) { value = 0; return 1; }
    return RankGoodWhenHigh(TruncatedInt(curve->GetOutputValue(host ? host->SchoolGradeValue(x, z) : 0.0f)), low, high, value);
}
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveHospitalGrade(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(3, low, high);
    const cSC4ResponseCurve* curve = developer->HospitalCurve();
    if (!curve) { value = 0; return 1; }
    return RankGoodWhenHigh(TruncatedInt(curve->GetOutputValue(host ? host->HospitalGradeValue(x, z) : 0.0f)), low, high, value);
}
// @ 0x1002cf6b8: crime is bad when high (bad 2, good 0), a missing curve neutral
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveCrimeLevel(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(4, low, high);
    const cSC4ResponseCurve* curve = developer->CrimeCurve();
    if (!curve) { value = 0; return 1; }
    return RankBadWhenHigh(TruncatedInt(curve->GetOutputValue(static_cast<float>(host ? host->CrimeValue(x, z) : 0))), low, high, value);
}
// @ 0x1002cf776: the curve at the traffic byte and at the next one decide the rating from the slope. The value is only written for
// the bad and good ends; a missing curve or the middle band leaves it alone and answers neutral.
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveTrafficLevel(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(5, low, high);
    const cSC4ResponseCurve* curve = developer->TrafficCurve();
    if (!curve) return 1;
    const std::uint32_t reading = host ? host->TrafficValue(x, z) : 0;
    const float here = curve->GetOutputValue(static_cast<float>(reading));
    const float next = curve->GetOutputValue(static_cast<float>(reading + 1));
    if (static_cast<float>(low) > here) {
        value = TruncatedInt(-here);
        return here > next ? 2u : 0u;
    }
    if (here < static_cast<float>(high)) return 1;
    value = TruncatedInt(here * 0.5f);
    return here <= next ? 2u : 0u;
}
// @ 0x1002cf87c: a zero trip length reads as 255
std::uint32_t cSC4ViewInputControlQuery::GetSubjectiveTripLength(IQueryGrowthDeveloper* developer, int x, int z, int& value) {
    IQueryHost* host = QueryHost();
    int low = 0, high = 0;
    developer->GetRatingThresholds(6, low, high);
    const cSC4ResponseCurve* curve = developer->TripLengthCurve();
    if (!curve) { value = 0; return 1; }
    const std::uint32_t reading = host ? host->TripLengthValue(x, z) : 0;
    const int rated = TruncatedInt(curve->GetOutputValue(reading == 0 ? 255.0f : static_cast<float>(reading)));
    if (low > rated) { value = -rated; return 2; }
    if (high <= rated) { value = rated / 2; return 0; }
    value = 0;
    return 1;
}

// @ 0x1002d99be: the lot of the occupant, its centre cell, the best growth developer for the lot; the rating picks one of three strings
void cSC4ViewInputControlQuery::GetSubjectiveOccupantRatingString(cISC4Occupant* occupant, tSubjectiveFn rating, const std::uint32_t* strings,
                                                                  cRZString& out) {
    IQueryHost* host = QueryHost();
    if (!host || !host->LotManager() || !host->City()) return;
    IQueryLot* lot = host->LotManager()->GetLotForOccupant(occupant);
    if (!lot) return;
    float center[3] = {0.0f, 0.0f, 0.0f};
    lot->GetCenter(center);
    int cellX = 0, cellZ = 0;
    host->City()->PositionToCell(center[0], center[2], cellX, cellZ);
    IQueryGrowthDeveloper* developer = host->FindBestDeveloper(lot);
    if (!developer) return;
    int value = 0;
    const std::uint32_t index = rating(developer, cellX, cellZ, value);
    host->LoadString(kStringGroup, strings[index], out);
}

namespace {
constexpr std::uint32_t kGeneralRatingStrings[3] = {0x4a5fe266, 0x0a5fe260, 0xaa5fe249};   // sGeneralRatingStringGUIDs 0x100a1c798
constexpr std::uint32_t kCommuteRatingStrings[3] = {0xaa71fae3, 0x6a71fadc, 0x0a71fad3};   // sCommuteRatingStringGUIDs 0x100a1c7a4
constexpr std::uint32_t kStrCommuteAbandoned = 0x0a71fad3;
bool RatingRow(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, cSC4ViewInputControlQuery::tSubjectiveFn rating) {
    if (occupant && set) {
        cRZString text;
        cSC4ViewInputControlQuery::GetSubjectiveOccupantRatingString(occupant, rating, kGeneralRatingStrings, text);
        cSC4ViewInputControlQuery::SetStaticControlText(win, id, text);
    }
    return true;
}
}  // namespace
// @ 0x1002da0e2 / 0x1002da170 / 0x1002da1fe / 0x1002da462 / 0x1002da724 / 0x1002da7b2
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingPollution(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectivePollution);
}
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingGarbage(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectiveGarbage);
}
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingCrime(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectiveCrimeLevel);
}
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingTraffic(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectiveTrafficLevel);
}
bool cSC4ViewInputControlQuery::SetOrGetResidentialBuildingEQ(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectiveSchoolGrade);
}
bool cSC4ViewInputControlQuery::SetOrGetResidentialBuildingHQ(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return RatingRow(win, id, set, occupant, &GetSubjectiveHospitalGrade);
}
// @ 0x1002da38a: an abandoned lot (reason 4) has its own word; otherwise the trip length rating over the commute strings
bool cSC4ViewInputControlQuery::SetOrGetResidentialBuildingCommute(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!occupant || !set) return true;
    IQueryHost* host = QueryHost();
    cRZString text;
    IQueryLot* lot = host && host->LotManager() ? host->LotManager()->GetLotForOccupant(occupant) : nullptr;
    if (lot && lot->GetAbandonReason() == 4) {
        host->LoadString(kStringGroup, kStrCommuteAbandoned, text);
    } else {
        GetSubjectiveOccupantRatingString(occupant, &GetSubjectiveTripLength, kCommuteRatingStrings, text);
    }
    SetStaticControlText(win, id, text);
    return true;
}

// Windows 0x004cc120 (row 0x1012): the by-cell noise row at the top-left cell of the occupant's bounding cells
// (occupant slot 0x2c GetBoundingCityCells); with no occupant the row is declined.
bool cSC4ViewInputControlQuery::SetOrGetAirportOccupantNoisePollution(cIGZWin* win, std::uint32_t id, bool set,
                                                                      cISC4Occupant* occupant) {
    if (!occupant) return false;
    SC4CellRect cells;
    occupant->GetBoundingCityCells(cells);
    return SetOrGetAirportNoisePollution(win, id, set, cells.x0, cells.z0);
}

namespace {
// Windows 0x004c7910 / 0x004c8420: the occupant's pollution-at-center property 0x27812851 (property holder slot 0x24,
// property slot 0x14, variant slot 0x1a4 RefSint32), one of its values as a number; false when the occupant has none.
bool PollutionVolumeRow(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant, int index) {
    if (!set) return true;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    cISCProperty* property = holder ? holder->GetProperty(0x27812851) : nullptr;
    if (!property) return false;
    cIGZVariant* value = property->GetPropertyValue();
    const std::int32_t* values = value ? value->RefSint32() : nullptr;
    return cSC4ViewInputControlQuery::SetStaticControlNumeric(win, id, values ? static_cast<std::uint32_t>(values[index]) : 0);
}
}  // namespace

// Windows 0x004c7910 (row 0x1016): the second value (water). The GOG Windows build also makes and frees an empty
// 8-byte string buffer around the call; nothing reads it.
bool cSC4ViewInputControlQuery::SetOrGetWaterPollutionVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return PollutionVolumeRow(win, id, set, occupant, 1);
}

// Windows 0x004c8420 (row 0x102c): the first value (air).
bool cSC4ViewInputControlQuery::SetOrGetAirPollutionVolume(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    return PollutionVolumeRow(win, id, set, occupant, 0);
}

// Windows 0x004d3500 (row 0x1053): the building's wealth. The meter shows the occupants' wealth over the building's
// (lot slot 0xa4 GetOccupantWealth over GetBuildingWealth, at most 1); the wealth picture in the same control keeps its
// rightmost wealth/3 of its width: its first left edge is kept in the control's parameter 0x8adc29d4 and the left edge
// moved right by the rest. No lot or a building wealth of 0 fills the meter.
bool cSC4ViewInputControlQuery::SetOrGetRCIBuildingWealth(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryLot* lot = occupant && host && host->LotManager() ? host->LotManager()->GetLotForOccupant(occupant) : nullptr;
    const std::uint32_t buildingWealth = lot ? GetBuildingWealth(lot) : 0;
    if (buildingWealth == 0) return SetPerformanceMeterValue(win, id, 1.0f);
    const std::uint32_t occupantWealth = static_cast<std::uint32_t>(lot->GetOccupantWealth());
    float shown = static_cast<float>(buildingWealth) * 0.33333334f;
    if (shown > 1.0f) shown = 1.0f;
    float meter = static_cast<float>(occupantWealth) / static_cast<float>(buildingWealth);
    if (meter > 1.0f) meter = 1.0f;
    if (gz::cIGZWinBMP* picture = ChildAs<gz::cIGZWinBMP>(win, id, gz::kGZIID_cIGZWinBMP)) {
        cIGZWin* window = picture->AsIGZWin();
        cRZRect area;
        window->GetArea(area);
        cIGZVariant* saved = nullptr;
        if (window->GetParam(0x8adc29d4, &saved) && saved) {
            area.left = saved->AsSint32();
            saved->Release();
        } else {
            auto* variant = new cRZVariant();
            variant->SetValUint32(static_cast<std::uint32_t>(area.left));
            window->SetParam(0x8adc29d4, variant);   // the window keeps the counted reference
        }
        const int width = area.right - area.left;
        area.left += static_cast<int>(static_cast<double>(width) - static_cast<double>(shown) * width);
        window->SetArea(area);
        static const bool trace = std::getenv("SC4_QUERYDEBUG") != nullptr;
        if (trace) std::fprintf(stderr, "query: wealth %08x building %u occupants %u picture left %d of %d\n", id, buildingWealth,
                                occupantWealth, area.left, area.right);
        picture->Release();
    }
    return SetPerformanceMeterValue(win, id, meter);
}

// Windows 0x004cdcc0 (row 0x105b): the portrait of the MySim living in the building: its picture {0, 0x46a006b0, bitmap
// id}, or without an id the image file it names in the MySim directory (color type 8). With a portrait the frame
// (the parent's child id + 0x100) is shown and the picture pulled to the front; otherwise the picture, the frame and the
// caption (id + 0x200) are hidden.
bool cSC4ViewInputControlQuery::SetOrGetResidentialBuildingMySim(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    bool shown = false;
    void* raw = nullptr;
    if (occupant && occupant->QueryInterface(kGZIID_cISC4BuildingOccupant, &raw) && raw) {
        auto* building = static_cast<cISC4BuildingOccupant*>(raw);
        if (cISC4MySim* sim = host ? host->MySimLivesHere(building) : nullptr) {
            auto showPicture = [&](cIGZBuffer* image) {
                if (gz::cIGZWinBMP* picture = ChildAs<gz::cIGZWinBMP>(win, id, gz::kGZIID_cIGZWinBMP)) {
                    picture->SetBMP(image);
                    picture->Release();
                    shown = true;
                }
            };
            if (const std::uint32_t bitmapId = sim->GetBitmapID()) {
                cSLBuffer image(0, 0x46a006b0, bitmapId, 1, false);
                showPicture(image.GetBuffer());
            } else {
                const cRZString& file = sim->GetBitmapFile();
                cRZString path;
                host->MySimDirectory(path);
                path.AppendString(file);
                cSLBuffer image(path, 8, false);
                showPicture(image.GetBuffer());
            }
            if (shown) {
                if (cIGZWin* parent = win->GetParentWin()) {
                    if (gz::cIGZWinBMP* frame = ChildAs<gz::cIGZWinBMP>(parent, id + 0x100, gz::kGZIID_cIGZWinBMP)) {
                        frame->AsIGZWin()->ShowWindow();
                        frame->Release();
                    }
                }
                if (gz::cIGZWinBMP* picture = ChildAs<gz::cIGZWinBMP>(win, id, gz::kGZIID_cIGZWinBMP)) {
                    picture->AsIGZWin()->PullToFront();
                    picture->Release();
                }
            }
        }
        building->Release();
    }
    static const bool trace = std::getenv("SC4_QUERYDEBUG") != nullptr;
    if (trace) std::fprintf(stderr, "query: mysim %08x portrait %s\n", id, shown ? "shown" : "hidden");
    if (!shown) {
        nsGZWinUtils::SetWindowVisible(win, id, false, false);
        nsGZWinUtils::SetWindowVisible(win, id + 0x100, false, false);
        nsGZWinUtils::SetWindowVisible(win, id + 0x200, false, false);
    }
    return true;
}

// @ 0x1002daf96
// The original is a switch over the cell-based control ids (0x1011..0x1015 airport/seaport traffic, 0x1026 /
// 0x1027 landfill, 0x1028 the landfill developer's monthly cost, 0x104b..0x104e the neighbour-connection rows and
// 0x1066..0x107e the neighbour deals / airport / seaport rows). The airport, seaport, landfill and neighbour-connection rows
// below are all dispatched. The dispatcher always answers false, like the original.
bool cSC4ViewInputControlQuery::SetOrGetControlValue(cIGZWin* win, std::uint32_t id, bool set, tCellInfo* info) {
    if (!info) return false;
    const std::uint32_t rowId = static_cast<std::uint32_t>(info->idOffset);
    switch (id) {
    case 0x1026: SetOrGetLandfillUsage(win, 0x1026, set, info->x, info->z); return false;
    case 0x1027: SetOrGetLandfillNetTrashThisMonth(win, 0x1027, set, info->x, info->z); return false;
    case 0x1011: SetOrGetAirportAirTrafficVolume(win, 0x1011, set, info->x, info->z); return false;
    case 0x1013: SetOrGetAirportMaintenanceCost(win, 0x1013, set, info->x, info->z); return false;
    case 0x1014: SetOrGetAirportLostLuggage(win, 0x1014, set, info->x, info->z); return false;
    case 0x1015: SetOrGetSeaportSeaTrafficVolume(win, 0x1015, set, info->x, info->z); return false;
    case 0x1078: SetOrGetSeaportMaintenanceCost(win, 0x1078, set, info->x, info->z); return false;
    case 0x107b: SetOrGetAirportUsage(win, 0x107b, set, info->x, info->z); return false;
    case 0x107c: SetOrGetAirportCapacity(win, 0x107c, set, info->x, info->z); return false;
    case 0x107d: SetOrGetSeaportUsage(win, 0x107d, set, info->x, info->z); return false;
    case 0x107e: SetOrGetSeaportCapacity(win, 0x107e, set, info->x, info->z); return false;
    case 0x1028:
        if (set) {
            IQueryLandfillDeveloper* landfill = Landfill();
            SetStaticControlSimoleons(win, 0x1028, landfill ? landfill->GetCurrentBudget() : 0);
        }
        return false;
    case 0x104b:
        SetOrGetNeighborConnectionNeighborCityName(win, rowId + 0x104b, set, info->x, info->z, info->connectionType);
        return false;
    case 0x104c:
        SetOrGetNeighborConnectionNeighborCityMayorName(win, rowId + 0x104c, set, info->x, info->z,
                                                        info->connectionType);
        return false;
    case 0x104d:
        SetOrGetNeighborConnectionCongestion(win, rowId + 0x104d, set, info->x, info->z);
        return false;
    case 0x1012: SetOrGetAirportNoisePollution(win, 0x1012, set, info->x, info->z); return false;
    case 0x104e:
        SetOrGetNeighborConnectionDealExists(win, rowId + 0x104e, set, info->x, info->z, info->connectionType);
        return false;
    case 0x1066:
    case 0x1067:
        SetOrGetNeighborConnectionDealCommodityAmount(win, rowId + id, set, info->x, info->z, info->connectionType, 1.0f);
        return false;
    case 0x1068:
        SetOrGetNeighborConnectionDealValue(win, rowId + 0x1068, set, info->x, info->z, info->connectionType);
        return false;
    case 0x1069:
        SetOrGetNeighborConnectionDealDirection(win, rowId + 0x1069, set, info->x, info->z, info->connectionType);
        return false;
    case 0x106a:
        SetOrGetNeighborConnectionDealGarbageAmount(win, rowId + 0x106a, set, info->x, info->z, info->connectionType);
        return false;
    default:
        return false;
    }
}

// @ 0x1002d5a0a
bool cSC4ViewInputControlQuery::SetOrGetName(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    cRZString name;
    GetOccupantName(occupant, name);
    if (set) return SetEditControlText(win, id, name);
    cRZString edited;
    std::uint32_t length = 0;
    if (!GetEditControlText(win, id, edited, length)) return true;
    if (edited.IsEqualToChars(name.ToChar(), name.Strlen(), true)) return true;
    if (occupant) {
        void* building = nullptr;
        if (occupant->QueryInterface(kIID_cISC4BuildingOccupant, &building)) {
            auto* named = static_cast<cISC4BuildingOccupant*>(building);
            named->SetName(edited);
            named->Release();
        }
    }
    return true;
}

// @ 0x1002d5bc0
bool cSC4ViewInputControlQuery::SetOrGetWhyOccupantAbandoned(cIGZWin* win, std::uint32_t id, bool set,
                                                             cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    if (!set || !host) return false;
    cRZString reason;
    IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotForOccupant(occupant) : nullptr;
    if (lot) {
        lot->AddRef();
        const int state = lot->GetState();
        const int abandoned = lot->GetAbandonReason();
        if (state == 4 && abandoned >= 1 && abandoned <= 6) {
            const std::uint32_t instance = (abandoned == 5) ? 0 : kStrAbandoned[abandoned];
            if (instance) host->LoadString(kStringGroup, instance, reason);
        }
        lot->Release();
    }
    SetWindowVisible(win, id, reason.Strlen() != 0);
    SetStaticControlText(win, id, reason);
    return true;
}

// @ 0x1002dacd2
bool cSC4ViewInputControlQuery::SetOrGetOccupantIsPowered(cIGZWin* win, std::uint32_t id, bool set,
                                                          cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    if (!set || !host) return true;
    cRZString text;
    IQueryPowerSim* power = host->PowerSim();
    if (power && power->IsPowered(occupant)) host->LoadString(kStringGroup, kStrYes, text);
    else host->LoadString(kStringGroup, kStrNo, text);
    SetStaticControlText(win, id, text);
    return true;
}

// @ 0x1002dadd6
bool cSC4ViewInputControlQuery::SetOrGetOccupantIsWatered(cIGZWin* win, std::uint32_t id, bool set,
                                                          cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    if (!set || !host) return true;
    cRZString text;
    IQueryPlumbingSim* plumbing = host->PlumbingSim();
    if (plumbing && plumbing->IsWatered(occupant)) host->LoadString(kStringGroup, kStrYes, text);
    else host->LoadString(kStringGroup, kStrNo, text);
    SetStaticControlText(win, id, text);
    return true;
}

// @ 0x1002daed6 (i386 0x0020a4c2): the toggle button shows the lot's historical flag (lot vslot 0xac IsHistorical); reading the
// dialog back writes the button's state to the lot (vslot 0xb0 SetHistorical). False when the occupant has no lot.
bool cSC4ViewInputControlQuery::SetOrGetOccupantIsHistorical(cIGZWin* win, std::uint32_t id, bool set, cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    if (!host || !host->LotManager()) return false;
    IQueryLot* lot = host->LotManager()->GetLotForOccupant(occupant);             // spLotManager vslot 0x38
    if (!lot) return false;
    lot->AddRef();
    if (set) nsGZWinUtils::SetButtonToggleState(win, id, lot->IsHistorical());
    else lot->SetHistorical(nsGZWinUtils::GetButtonToggleState(win, id));
    lot->Release();
    return true;
}

// @ 0x1002da692
bool cSC4ViewInputControlQuery::SetOrGetResidentialBuildingMayorApproval(cIGZWin* win, std::uint32_t id, bool set,
                                                                         cISC4Occupant* occupant) {
    if (!occupant || !set) return true;
    cRZString text;
    GetRatingIn3DegreesFromPercent(text, GetMayorRatingPercent(occupant));
    SetStaticControlText(win, id, text);
    return true;
}

// @ 0x1002d2616
void cSC4ViewInputControlQuery::GetOccupantName(cISC4Occupant* occupant, cRZString& out) {
    if (!occupant) return;
    void* building = nullptr;
    if (occupant->QueryInterface(kIID_cISC4BuildingOccupant, &building)) {
        auto* named = static_cast<cISC4BuildingOccupant*>(building);
        named->GetName(out);
        named->Release();
    }
}

// @ 0x1002da640. Quirk kept: the `percent < 33.3` arm of the outer test can never run (the outer test already
// established 33.3 <= percent); only the boundary values matter.
void cSC4ViewInputControlQuery::GetRatingIn3DegreesFromPercent(cRZString& out, float percent) {
    std::uint32_t instance;
    if (33.3f <= percent) {
        instance = (66.6f <= percent) ? kStrRatingGood : kStrRatingFair;
    } else {
        instance = kStrRatingBad;
    }
    IQueryHost* host = QueryHost();
    if (host) host->LoadString(kStringGroup, instance, out);
}

// @ 0x1002da4f0: the average aura over the cells of the occupant's lot, as a percentage (0..100).
float cSC4ViewInputControlQuery::GetMayorRatingPercent(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    if (!occupant || !host || !host->City() || !host->LotManager() || !host->AuraSim()) return 0.0f;
    float position[3] = {0.0f, 0.0f, 0.0f};
    occupant->GetPosition(position);
    int cellX = 0, cellZ = 0;
    host->City()->PositionToCell(position[0], position[2], cellX, cellZ);
    IQueryLot* lot = host->LotManager()->GetLotAtCell(cellX, cellZ, 0);
    if (!lot) return 0.0f;
    lot->AddRef();
    SC4CellRect rect;
    lot->GetCellRect(rect);
    int count = 0;
    int total = 0;
    for (int x = rect.x0; x <= rect.x1; ++x) {
        for (int z = rect.z0; z <= rect.z1; ++z) {
            ++count;
            total += 0x80 + static_cast<int>(host->AuraSim()->GetAura(x, z));
        }
    }
    lot->Release();
    if (count == 0) return 0.0f;
    return (static_cast<float>(total) / static_cast<float>(count)) * 100.0f / 255.0f;
}

// --- dialog row dispatch (the EnumFunc* callbacks) ----------------------------------------------------------

namespace {

// The interface the row enumeration recurses through (EnumChildren argument, not an iid the port needs to know).
constexpr std::uint32_t kEnumRowIid = 0x22ba0121;
// cSLString group/instance of the neighbour-city name placeholder (loaded before the city's own name).
constexpr std::uint32_t kStrNeighborCityGroup = 0x6a231eaa;
constexpr std::uint32_t kStrNeighborCityInstance = 0x0a8e15f9;
// Property holding the budget value ids summed by SetOrGetOccupantCost.
constexpr std::uint32_t kPropBudgetValues = 0xea54d285;

}  // namespace

// @ 0x100a92150, 0x7f entries, index = (id & 0xfff) - 0x1000. Entries this port has not implemented yet are null
// (the original points them at the SetOrGet* rows listed in notes/ledger_pending/cSC4ViewInputControlQuery.txt).
cSC4ViewInputControlQuery::tSetOrGetFn const cSC4ViewInputControlQuery::kRowFunctions[0x7f] = {
    &cSC4ViewInputControlQuery::SetOrGetName, &cSC4ViewInputControlQuery::SetOrGetFireStationEffectiveness, &cSC4ViewInputControlQuery::SetOrGetFireStationLocalFunding, &cSC4ViewInputControlQuery::SetOrGetFireStationEngineCount,   // 0x1000..0x1003
    &cSC4ViewInputControlQuery::SetOrGetFireStationMaintenanceCost, nullptr, &cSC4ViewInputControlQuery::SetOrGetPoliceStationEffectiveness, &cSC4ViewInputControlQuery::SetOrGetPoliceStationArrestCount,   // 0x1004..0x1007
    &cSC4ViewInputControlQuery::SetOrGetPoliceStationCrimeCount, &cSC4ViewInputControlQuery::SetOrGetPoliceStationLocalFunding, &cSC4ViewInputControlQuery::SetOrGetPoliceStationPatrolCarCount, &cSC4ViewInputControlQuery::SetOrGetPoliceStationMaintenanceCost,   // 0x1008..0x100b
    &cSC4ViewInputControlQuery::SetOrGetJailCondition, &cSC4ViewInputControlQuery::SetOrGetJailCellCount, &cSC4ViewInputControlQuery::SetOrGetJailInmateCount, &cSC4ViewInputControlQuery::SetOrGetJailMaintenanceCost,   // 0x100c..0x100f
    &cSC4ViewInputControlQuery::SetOrGetParkMaintenanceCost, &cSC4ViewInputControlQuery::SetOrGetAirportOccupantAirTrafficVolume, &cSC4ViewInputControlQuery::SetOrGetAirportOccupantNoisePollution, &cSC4ViewInputControlQuery::SetOrGetAirportOccupantMaintenanceCost,   // 0x1010..0x1013
    &cSC4ViewInputControlQuery::SetOrGetAirportOccupantLostLuggage, &cSC4ViewInputControlQuery::SetOrGetSeaportOccupantSeaTrafficVolume, &cSC4ViewInputControlQuery::SetOrGetWaterPollutionVolume, &cSC4ViewInputControlQuery::SetOrGetSchoolGrade,   // 0x1014..0x1017
    &cSC4ViewInputControlQuery::SetOrGetSchoolLocalStaffFunding, &cSC4ViewInputControlQuery::SetOrGetSchoolLocalBusFunding, &cSC4ViewInputControlQuery::SetOrGetSchoolTeacherCount, &cSC4ViewInputControlQuery::SetOrGetSchoolDeskCount,   // 0x1018..0x101b
    &cSC4ViewInputControlQuery::SetOrGetSchoolStudentCount, &cSC4ViewInputControlQuery::SetOrGetMuseumExhibitTicketsAvailable, &cSC4ViewInputControlQuery::SetOrGetLibraryBooksBorrowedCount, &cSC4ViewInputControlQuery::SetOrGetLibraryBooksInCollectionCount,   // 0x101c..0x101f
    &cSC4ViewInputControlQuery::SetOrGetHospitalGrade, &cSC4ViewInputControlQuery::SetOrGetHospitalLocalStaffFunding, &cSC4ViewInputControlQuery::SetOrGetHospitalLocalAmbulanceFunding, &cSC4ViewInputControlQuery::SetOrGetHospitalDoctorCount,   // 0x1020..0x1023
    &cSC4ViewInputControlQuery::SetOrGetHospitalBedCount, &cSC4ViewInputControlQuery::SetOrGetHospitalPatientCount, nullptr, nullptr,   // 0x1024..0x1027
    nullptr, &cSC4ViewInputControlQuery::SetOrGetIncineratorEfficiency, &cSC4ViewInputControlQuery::SetOrGetIncineratorPercentCapacity, &cSC4ViewInputControlQuery::SetOrGetIncineratorTrashIncinerated,   // 0x1028..0x102b
    &cSC4ViewInputControlQuery::SetOrGetAirPollutionVolume, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyEfficiency, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPercentCapacity, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyMaxPowerOutputCapacity,   // 0x102c..0x102f
    &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyCurrentPowerOutputCapacity, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPowerUsed, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyCostPerUnit, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyTrashIncinerated,   // 0x1030..0x1033
    &cSC4ViewInputControlQuery::SetOrGetPowerPlantEfficiency, &cSC4ViewInputControlQuery::SetOrGetPowerPlantPercentCapacity, &cSC4ViewInputControlQuery::SetOrGetPowerPlantMaxPowerOutputCapacity, &cSC4ViewInputControlQuery::SetOrGetPowerPlantCurrentPowerOutputCapacity,   // 0x1034..0x1037
    &cSC4ViewInputControlQuery::SetOrGetPowerPlantPowerUsed, &cSC4ViewInputControlQuery::SetOrGetPowerPlantCostPerUnit, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingEfficiency, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingUsagePercent,   // 0x1038..0x103b
    &cSC4ViewInputControlQuery::SetOrGetWaterBuildingMaxCapacity, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingCurrentCapacity, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingWaterUsed, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingCostPerUnit,   // 0x103c..0x103f
    &cSC4ViewInputControlQuery::SetOrGetWaterBuildingPumpCondition, &cSC4ViewInputControlQuery::SetOrGetTransitStationServiceQuality, &cSC4ViewInputControlQuery::SetOrGetTransitStationUsagePercent, &cSC4ViewInputControlQuery::SetOrGetTransitStationMaintenanceCost,   // 0x1040..0x1043
    &cSC4ViewInputControlQuery::SetOrGetTransitStationActualUsage, &cSC4ViewInputControlQuery::SetOrGetTransitStationMaxCapacity, &cSC4ViewInputControlQuery::SetOrGetTransitStationGlobalFunding, &cSC4ViewInputControlQuery::SetOrGetLandmarkFunding,   // 0x1044..0x1047
    nullptr, &cSC4ViewInputControlQuery::SetOrGetLandmarkMaintenance, &cSC4ViewInputControlQuery::SetOrGetLandmarkHomage, nullptr,   // 0x1048..0x104b
    nullptr, nullptr, nullptr, nullptr,   // 0x104c..0x104f
    nullptr, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingCurrentOccupancy, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingMaxOccupancy, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingWealth,   // 0x1050..0x1053
    &cSC4ViewInputControlQuery::SetOrGetRCIBuildingPollution, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingCrime, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingLandValue, &cSC4ViewInputControlQuery::SetOrGetResidentialBuildingCommute,   // 0x1054..0x1057
    &cSC4ViewInputControlQuery::SetOrGetResidentialBuildingMayorApproval, &cSC4ViewInputControlQuery::SetOrGetResidentialBuildingEQ, &cSC4ViewInputControlQuery::SetOrGetResidentialBuildingHQ, &cSC4ViewInputControlQuery::SetOrGetResidentialBuildingMySim,   // 0x1058..0x105b
    &cSC4ViewInputControlQuery::SetOrGetCommercialServiceBuildingCustomers, nullptr, &cSC4ViewInputControlQuery::SetOrGetRecyclingCenterEfficiency, &cSC4ViewInputControlQuery::SetOrGetRecyclingCenterPercentCapacity,   // 0x105c..0x105f
    &cSC4ViewInputControlQuery::SetOrGetRecyclingCenterTrashRecycled, &cSC4ViewInputControlQuery::SetOrGetWasteToEnergyPercentCondition, &cSC4ViewInputControlQuery::SetOrGetPowerPlantPercentCondition, &cSC4ViewInputControlQuery::SetOrGetPowerPlantLocalFunding,   // 0x1060..0x1063
    nullptr, nullptr, nullptr, nullptr,   // 0x1064..0x1067
    nullptr, nullptr, nullptr, &cSC4ViewInputControlQuery::SetOrGetOccupantGoofyStat,   // 0x1068..0x106b
    &cSC4ViewInputControlQuery::SetOrGetOccupantCost, &cSC4ViewInputControlQuery::SetOrGetWaterTreatmentPlantEfficiency, nullptr, nullptr,   // 0x106c..0x106f
    nullptr, nullptr, nullptr, &cSC4ViewInputControlQuery::SetOrGetWaterBuildingPercentCondition,   // 0x1070..0x1073
    &cSC4ViewInputControlQuery::SetOrGetRCIBuildingTraffic, &cSC4ViewInputControlQuery::SetOrGetRCIBuildingGarbage, &cSC4ViewInputControlQuery::SetOrGetOccupantIsPowered, &cSC4ViewInputControlQuery::SetOrGetOccupantIsWatered,   // 0x1074..0x1077
    &cSC4ViewInputControlQuery::SetOrGetSeaportOccupantMaintenanceCost, &cSC4ViewInputControlQuery::SetOrGetWhyOccupantAbandoned, &cSC4ViewInputControlQuery::SetOrGetOccupantIsHistorical, &cSC4ViewInputControlQuery::SetOrGetAirportOccupantUsage,   // 0x1078..0x107b
    &cSC4ViewInputControlQuery::SetOrGetAirportOccupantCapacity, &cSC4ViewInputControlQuery::SetOrGetSeaportOccupantUsage, &cSC4ViewInputControlQuery::SetOrGetSeaportOccupantCapacity,   // 0x107c..0x107e
};

// @ 0x1002db37e: apply the message filter to the child, then recurse through the same callback.
bool cSC4ViewInputControlQuery::EnumFuncSetFilter(cIGZWin*, std::uint32_t, void* child, void* context) {
    auto* win = static_cast<cIGZWin*>(child);
    if (!win) return true;
    win->AddMessageFilter(static_cast<cIGZWinMessageFilter*>(context));
    win->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncSetFilter, context);
    return true;
}

// @ 0x1002db3bc: drop the filter and the five slider/filter parameters. Deviation: the original releases each
// parameter object twice (0x1002db40f/0x1002db419); with this port's counted cRZVariant the window's SetParam(id,
// nullptr) already drops its reference, so the second release would free the object and then touch it. Only the
// caller's own reference is released here.
bool cSC4ViewInputControlQuery::EnumFuncClearFilter(cIGZWin*, std::uint32_t, void* child, void* context) {
    auto* win = static_cast<cIGZWin*>(child);
    if (!win) return true;
    win->RemoveMessageFilter(static_cast<cIGZWinMessageFilter*>(context));
    static const std::uint32_t keys[5] = {0xea563ab0, 0x8adc29d4, 0x6a8cc9d6, 0x2aa6e8ad, 0x0ab3f6db};
    for (std::uint32_t key : keys) {
        cIGZVariant* variant = nullptr;
        if (!win->GetParam(key, &variant)) continue;
        win->SetParam(key, nullptr);
        if (variant) variant->Release();
    }
    win->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncClearFilter, context);
    return true;
}

// @ 0x1002db566
bool cSC4ViewInputControlQuery::EnumFuncSetValue(cIGZWin* win, std::uint32_t id, void* child, void* context) {
    auto* window = static_cast<cIGZWin*>(child);
    const std::uint32_t index = id & 0xfff;
    bool handled = false;
    if ((id & 0x1000) != 0 && win && context && index <= 0x7e) {
        tSetOrGetFn fn = kRowFunctions[index];
        if (fn) handled = fn(win, id, true, static_cast<cISC4Occupant*>(context));
    }
    // The original recurses into the child only when the row handler declined (or there is none for the id).
    if (!handled && window) window->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncSetValue, context);
    return true;
}

// @ 0x1002db5d8: sliders and bitmaps (interfaces 0x231a1c57 / 0x8810) are only released, never updated.
bool cSC4ViewInputControlQuery::EnumFuncUpdateValue(cIGZWin* win, std::uint32_t id, void* child, void* context) {
    auto* window = static_cast<cIGZWin*>(child);
    if (window) {
        void* other = nullptr;
        if (window->QueryInterface(0x231a1c57, &other) || window->QueryInterface(0x8810, &other)) {
            static_cast<cIGZUnknown*>(other)->Release();
            return true;
        }
    }
    const std::uint32_t index = id & 0xfff;
    bool handled = false;
    if ((id & 0x1000) != 0 && win && context && index <= 0x7e) {
        tSetOrGetFn fn = kRowFunctions[index];
        if (fn) handled = fn(win, id, true, static_cast<cISC4Occupant*>(context));
    }
    if (!handled && window) window->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncUpdateValue, context);
    return true;
}

// @ 0x1002db69e
bool cSC4ViewInputControlQuery::EnumFuncGetValue(cIGZWin* win, std::uint32_t id, void* child, void* context) {
    auto* window = static_cast<cIGZWin*>(child);
    const std::uint32_t index = id & 0xfff;
    bool handled = false;
    if ((id & 0x1000) != 0 && win && context && index <= 0x7e) {
        tSetOrGetFn fn = kRowFunctions[index];
        if (fn) handled = fn(win, id, false, static_cast<cISC4Occupant*>(context));
    }
    if (!handled && window) window->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncGetValue, context);
    return true;
}

// @ 0x1002db70e / 0x1002db748 (Windows 0x004cc660 / 0x004cc6a0): the cell info is the enumeration's context; a row the
// dispatcher does not handle (it never answers true) sends the enumeration on into the child's own children.
bool cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue(cIGZWin* win, std::uint32_t id, void* child,
                                                              void* cellInfo) {
    if (!SetOrGetControlValue(win, id, true, static_cast<tCellInfo*>(cellInfo)) && child) {
        static_cast<cIGZWin*>(child)->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue,
                                                   cellInfo);
    }
    return true;
}
bool cSC4ViewInputControlQuery::EnumFuncNeighborDialogGetValue(cIGZWin* win, std::uint32_t id, void* child,
                                                              void* cellInfo) {
    if (!SetOrGetControlValue(win, id, false, static_cast<tCellInfo*>(cellInfo)) && child) {
        static_cast<cIGZWin*>(child)->EnumChildren(kEnumRowIid, &cSC4ViewInputControlQuery::EnumFuncNeighborDialogGetValue,
                                                   cellInfo);
    }
    return true;
}

// --- fire / police / jail / park rows ----------------------------------------------------------------------

// @ 0x1002d5de4
bool cSC4ViewInputControlQuery::SetOrGetFireStationEffectiveness(cIGZWin* win, std::uint32_t id, bool set,
                                                                 cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryFireSim* fire = host ? host->FireSim() : nullptr;
    if (!fire) return false;
    return SetPerformanceMeterValue(win, id, fire->StationEffectiveness(occupant));
}

// @ 0x1002d5e1e
bool cSC4ViewInputControlQuery::SetOrGetFireStationLocalFunding(cIGZWin* win, std::uint32_t id, bool set,
                                                                cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IQueryFireSim* fire = host ? host->FireSim() : nullptr;
    if (!fire) return false;
    if (set) {
        int cost = 0;
        float fraction = 0.0f;
        fire->StationFunding(occupant, &cost, &fraction);
        // The compiled code adds 1.5 * 2^23 in float and reads the mantissa back: fraction * 100 rounded to the nearest even integer.
        SetSliderControlValue(win, id, 1, 0, RoundedPercentForSlider(fraction), cost, occupant,
                              &cSC4ViewInputControlQuery::SetOrGetFireStationLocalFunding, nullptr, 0);
    } else {
        int value = 0;
        GetSliderControlValue(win, id, value);
        fire->SetStationFunding(occupant, static_cast<float>(value) * 0.01f);
    }
    return true;
}

// @ 0x1002d5f02 (and the police patrol-car twin at 0x1002d617a)
bool cSC4ViewInputControlQuery::SetOrGetFireStationEngineCount(cIGZWin* win, std::uint32_t id, bool set,
                                                               cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryFireSim* fire = host ? host->FireSim() : nullptr;
    if (!fire) return false;
    std::uint32_t availability = 0, baseCall = 0, count = 0;
    if (!fire->DispatchInfo(occupant, &availability, &baseCall, &count)) return false;
    return SetStaticControlNumeric(win, id, count);
}

// @ 0x1002d5f82
bool cSC4ViewInputControlQuery::SetOrGetFireStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set,
                                                                   cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryFireSim* fire = host ? host->FireSim() : nullptr;
    if (!fire) return false;
    int cost = 0;
    fire->StationFunding(occupant, &cost, nullptr);
    return SetStaticControlSimoleons(win, id, cost);
}

// @ 0x1002d5fd8
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationEffectiveness(cIGZWin* win, std::uint32_t id, bool set,
                                                                   cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    return SetPerformanceMeterValue(win, id, police->StationEffectiveness(occupant));
}

// @ 0x1002d6016
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationArrestCount(cIGZWin* win, std::uint32_t id, bool set,
                                                                 cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    return SetStaticControlNumeric(win, id, static_cast<std::uint32_t>(police->ArrestCount(occupant)));
}

// @ 0x1002d6056
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationCrimeCount(cIGZWin* win, std::uint32_t id, bool set,
                                                                cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    return SetStaticControlNumeric(win, id, static_cast<std::uint32_t>(police->CrimeCount(occupant)));
}

// @ 0x1002d6096
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationLocalFunding(cIGZWin* win, std::uint32_t id, bool set,
                                                                  cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    if (set) {
        int cost = 0;
        float fraction = 0.0f;
        police->StationFunding(occupant, &cost, &fraction);
        SetSliderControlValue(win, id, 1, 0, RoundedPercentForSlider(fraction), cost, occupant,
                              &cSC4ViewInputControlQuery::SetOrGetPoliceStationLocalFunding, nullptr, 0);
    } else {
        int value = 0;
        GetSliderControlValue(win, id, value);
        police->SetStationFunding(occupant, static_cast<float>(value) * 0.01f);
    }
    return true;
}

// @ 0x1002d617a
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationPatrolCarCount(cIGZWin* win, std::uint32_t id, bool set,
                                                                    cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    std::uint32_t availability = 0, baseCall = 0, count = 0;
    if (!police->DispatchInfo(occupant, &availability, &baseCall, &count)) return false;
    return SetStaticControlNumeric(win, id, count);
}

// @ 0x1002d61fa
bool cSC4ViewInputControlQuery::SetOrGetPoliceStationMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set,
                                                                     cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    int cost = 0;
    police->StationFunding(occupant, &cost, nullptr);
    return SetStaticControlSimoleons(win, id, cost);
}

// @ 0x1002d6250: the jail fills from the design capacity (0.8 * capacity) to the absolute one; the meter runs from 1
// down to 0 across that band.
bool cSC4ViewInputControlQuery::SetOrGetJailCondition(cIGZWin* win, std::uint32_t id, bool set,
                                                      cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    float meter = police->JailEfficiency();
    const int capacity = police->JailCapacity(occupant);
    if (capacity == 0) {
        meter = 0.0f;
    } else {
        const float capacityF = static_cast<float>(capacity);
        const std::uint32_t inmates = static_cast<std::uint32_t>(static_cast<std::int64_t>(meter * capacityF));
        if (static_cast<float>(inmates) <= capacityF * 0.8f) {
            meter = 1.0f;
        } else {
            const std::uint32_t freeCells = static_cast<std::uint32_t>(capacity) - inmates;
            if (static_cast<std::uint32_t>(capacity) < inmates || freeCells == 0) {
                meter = 0.0f;
            } else {
                meter = static_cast<float>(freeCells);
            }
            meter = meter / (capacityF * 0.19999999f);
        }
    }
    return SetPerformanceMeterValue(win, id, meter);
}

// @ 0x1002d631c
bool cSC4ViewInputControlQuery::SetOrGetJailCellCount(cIGZWin* win, std::uint32_t id, bool set,
                                                      cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    const int capacity = police->JailCapacity(occupant);
    return SetStaticControlNumeric(
        win, id, static_cast<std::uint32_t>(static_cast<std::int64_t>(static_cast<float>(capacity) * 0.8f)));
}

// @ 0x1002d636a
bool cSC4ViewInputControlQuery::SetOrGetJailInmateCount(cIGZWin* win, std::uint32_t id, bool set,
                                                        cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    const float efficiency = police->JailEfficiency();
    const int capacity = police->JailCapacity(occupant);
    return SetStaticControlNumeric(
        win, id, static_cast<std::uint32_t>(static_cast<std::int64_t>(static_cast<float>(capacity) * efficiency)));
}

// @ 0x1002d63e6
bool cSC4ViewInputControlQuery::SetOrGetJailMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set,
                                                            cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryPoliceSim* police = host ? host->PoliceSim() : nullptr;
    if (!police) return false;
    return SetStaticControlSimoleons(win, id, police->JailMaintenance(occupant));
}

// @ 0x1002d6426: the park row is the generic occupant-cost row.
bool cSC4ViewInputControlQuery::SetOrGetParkMaintenanceCost(cIGZWin* win, std::uint32_t id, bool set,
                                                            cISC4Occupant* occupant) {
    return SetOrGetOccupantCost(win, id, set, occupant);
}

// @ 0x1002d6434: sum the monthly cost of every budget value the occupant's property vector names.
bool cSC4ViewInputControlQuery::SetOrGetOccupantCost(cIGZWin* win, std::uint32_t id, bool set,
                                                     cISC4Occupant* occupant) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryBudgetSim* budget = host ? host->BudgetSim() : nullptr;
    if (!budget || !occupant) return false;
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    std::vector<std::uint32_t> values;
    if (!holder || !cSCPropertyHelp::GetPropertyValue(holder, kPropBudgetValues, values)) return false;
    std::int64_t total = 0;
    for (std::uint32_t value : values) {
        std::int64_t cost = 0;
        if (budget->OccupantValueCost(holder, value, cost)) total += cost;
    }
    return SetStaticControlSimoleons(win, id, total);
}

// --- neighbour-connection rows -----------------------------------------------------------------------------

namespace {
constexpr std::uint32_t kStrQueryGroup = 0xea5524eb;
// The deal types a connection type trades in (power 4 -> 0x4773ffe0/1, water 5 -> 0x4773ffe2/3, the road/rail/highway
// connections 2/3/8/10/12 -> garbage 0x4773ffe4/5), and which commodity (1 power, 2 water, 3 garbage); false for none.
bool DealTypesForConnection(int connectionType, std::uint32_t& first, std::uint32_t& second, int& commodity) {
    if (static_cast<std::uint32_t>(connectionType) > 0xc) return false;
    const std::uint32_t bit = 1u << connectionType;
    if (bit & 0x150c) { first = 0x4773ffe4; second = 0x4773ffe5; commodity = 3; return true; }
    if (bit & 0x10) { first = 0x4773ffe0; second = 0x4773ffe1; commodity = 1; return true; }
    if (bit & 0x20) { first = 0x4773ffe2; second = 0x4773ffe3; commodity = 2; return true; }
    return false;
}
// The deals of the first type with the city, else of the second (which list answered: 1, 2, or 0 for neither).
int DealsWithCity(IQueryNeighborsSim* neighbors, IQueryNeighborCity* city, std::uint32_t first, std::uint32_t second,
                  std::vector<IQueryNeighborsSim::Deal>& deals) {
    neighbors->FindDeals(first, city, deals);
    if (!deals.empty()) return 1;
    neighbors->FindDeals(second, city, deals);
    return deals.empty() ? 0 : 2;
}
// The first active deal of the connection's types with the city on its other side (deal vslot 0x98 CheckFlags(2)).
bool ActiveDealOfConnection(int connectionType, int x, int z, IQueryNeighborsSim::Deal& found, int* list = nullptr,
                            int* commodity = nullptr) {
    IQueryHost* host = QueryHost();
    IQueryNeighborsSim* neighbors = host ? host->NeighborsSim() : nullptr;
    IQueryNeighborCity* city = cSC4ViewInputControlQuery::FindCityOnOtherSideOfConnection(connectionType, x, z);
    if (!city) return false;
    std::uint32_t first = 0, second = 0;
    int kind = 0;
    bool active = false;
    if (neighbors && DealTypesForConnection(connectionType, first, second, kind)) {
        std::vector<IQueryNeighborsSim::Deal> deals;
        const int which = DealsWithCity(neighbors, city, first, second, deals);
        if (list) *list = which;
        if (commodity) *commodity = kind;
        for (const IQueryNeighborsSim::Deal& deal : deals) {
            if (deal.active) {
                found = deal;
                active = true;
                break;
            }
        }
    }
    city->Release();
    return active;
}
}  // namespace

// i386 0x0020d6b0: the first value of property 0x27812851 summed (saturating) over every occupant in the cell rect of the lot
// at the cell, at least 0.
bool cSC4ViewInputControlQuery::SetOrGetAirportNoisePollution(cIGZWin* win, std::uint32_t id, bool set, int x, int z) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryLotManager* lots = host ? host->LotManager() : nullptr;
    IQueryLot* lot = lots ? lots->GetLotAtCell(x, z, 0) : nullptr;
    if (!lot) return SetStaticControlNumeric(win, id, 0);
    SC4CellRect rect;
    lot->GetCellRect(rect);
    std::vector<cISC4Occupant*> occupants;
    lots->GetOccupantsInCellRect(rect, occupants);
    std::int32_t total = 0;
    for (cISC4Occupant* occupant : occupants) {
        cISCPropertyHolder* holder = occupant ? occupant->AsPropertyHolder() : nullptr;
        cISCProperty* property = holder ? holder->GetProperty(0x27812851) : nullptr;
        cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
        const std::int32_t* values = value ? value->RefSint32() : nullptr;
        if (values) {
            const std::int64_t sum = static_cast<std::int64_t>(total) + values[0];
            total = sum > INT32_MAX ? INT32_MAX : sum < INT32_MIN ? INT32_MIN : static_cast<std::int32_t>(sum);
        }
        if (occupant) occupant->Release();
    }
    return SetStaticControlNumeric(win, id, static_cast<std::uint32_t>(total < 0 ? 0 : total));
}

// i386 0x0020de6e: "yes" (0xca5d4f33) when the city across the connection has an active deal of its types, else "no"
// (0x6a5d4f37); with no city on the other side the row is left as it is.
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionDealExists(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                                     int connectionType) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryNeighborCity* city = FindCityOnOtherSideOfConnection(connectionType, x, z);
    if (!city || !host) {
        if (city) city->Release();
        return false;
    }
    city->Release();
    IQueryNeighborsSim::Deal deal;
    const bool active = ActiveDealOfConnection(connectionType, x, z, deal);
    cRZString text;
    host->LoadString(kStrQueryGroup, active ? 0xca5d4f33u : 0x6a5d4f37u, text);
    return SetStaticControlText(win, id, text);
}

// i386 0x0020dc26: the active deal's amount times the scale, at least 0; blank without one.
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionDealCommodityAmount(cIGZWin* win, std::uint32_t id, bool set, int x,
                                                                              int z, int connectionType, float scale) {
    if (!set) return true;
    IQueryNeighborsSim::Deal deal;
    if (!ActiveDealOfConnection(connectionType, x, z, deal)) return SetStaticControlText(win, id, cRZString(""));
    float amount = static_cast<float>(deal.amount) * scale;
    if (amount <= 0.0f) amount = 0.0f;
    const std::uint32_t value = amount >= 4294967296.0f ? 0xffffffffu : static_cast<std::uint32_t>(amount);
    return SetStaticControlNumeric(win, id, value);
}

// i386 0x0020daa6: the active deal's cost in simoleons, 0 without one.
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionDealValue(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                                    int connectionType) {
    if (!set) return true;
    IQueryNeighborsSim::Deal deal;
    return SetStaticControlSimoleons(win, id, ActiveDealOfConnection(connectionType, x, z, deal) ? deal.cost : 0);
}

// i386 0x0020d890: which way the deal runs, by which of the two deal types answered (garbage: 0x8a5d4f4b / 0xaa5d4f47,
// power and water: 0x0a5d4f4f / 0x6a5d4f54), shown only when one of the deals is active; blank otherwise.
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionDealDirection(cIGZWin* win, std::uint32_t id, bool set, int x, int z,
                                                                        int connectionType) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryNeighborsSim::Deal deal;
    int list = 0, commodity = 0;
    if (!host || !ActiveDealOfConnection(connectionType, x, z, deal, &list, &commodity))
        return SetStaticControlText(win, id, cRZString(""));
    std::uint32_t instance = 0;
    if (list == 1) instance = commodity == 3 ? 0x8a5d4f4bu : 0x0a5d4f4fu;
    else if (list == 2) instance = commodity == 3 ? 0xaa5d4f47u : 0x6a5d4f54u;
    cRZString text;
    host->LoadString(kStrQueryGroup, instance, text);
    return SetStaticControlText(win, id, text);
}

// i386 0x0020de16: the commodity amount scaled by the pollution simulator's garbage scaling factor (vslot 0xc0).
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionDealGarbageAmount(cIGZWin* win, std::uint32_t id, bool set, int x,
                                                                            int z, int connectionType) {
    IQueryHost* host = QueryHost();
    IQueryPollutionSim* pollution = host ? host->PollutionSim() : nullptr;
    const float scale = pollution ? pollution->GarbageScalingFactor() : 0.0f;
    return SetOrGetNeighborConnectionDealCommodityAmount(win, id, set, x, z, connectionType, scale);
}

// @ 0x1002d906e
IQueryNeighborCity* cSC4ViewInputControlQuery::FindCityOnOtherSideOfConnection(int connectionType, int x, int z) {
    IQueryHost* host = QueryHost();
    IQueryNeighborsSim* neighbors = host ? host->NeighborsSim() : nullptr;
    if (!neighbors || !neighbors->IsValidConnectionCell(x, z)) return nullptr;
    if (!neighbors->FindConnection(static_cast<std::uint32_t>(connectionType), x, z)) return nullptr;
    return neighbors->FindCityOnOtherSide(x, z);
}

// @ 0x1002d90d6
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionNeighborCityName(cIGZWin* win, std::uint32_t id, bool set,
                                                                          int x, int z, int connectionType) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    if (!host) return false;
    cRZString text;
    host->LoadString(kStrNeighborCityGroup, kStrNeighborCityInstance, text);
    if (IQueryNeighborCity* city = FindCityOnOtherSideOfConnection(connectionType, x, z)) {
        city->GetCityName(text);
        city->Release();
    }
    return SetStaticControlText(win, id, text);
}

// @ 0x1002d9184 (quirk: a missing city answers false, not the usual true)
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionNeighborCityMayorName(cIGZWin* win, std::uint32_t id,
                                                                               bool set, int x, int z,
                                                                               int connectionType) {
    if (!set) return true;
    IQueryNeighborCity* city = FindCityOnOtherSideOfConnection(connectionType, x, z);
    if (!city) return false;
    cRZString text;
    city->GetMayorName(text);
    city->Release();
    return SetStaticControlText(win, id, text);
}

// @ 0x1002d922e: the congestion map byte scaled to a percentage, clamped to the city's cell counts.
bool cSC4ViewInputControlQuery::SetOrGetNeighborConnectionCongestion(cIGZWin* win, std::uint32_t id, bool set,
                                                                     int x, int z) {
    if (!set) return true;
    IQueryHost* host = QueryHost();
    IQueryCity* city = host ? host->City() : nullptr;
    IQueryTrafficSim* traffic = host ? host->TrafficSim() : nullptr;
    if (!city || !traffic) return false;
    const int cellsX = city->CellCountX();
    const int cellsZ = city->CellCountZ();
    if (x < 0) x = 0;
    if (x > cellsX - 1) x = cellsX - 1;
    int cellZ = 0;
    if (z >= 0) cellZ = z;
    if (cellZ > cellsZ - 1) cellZ = cellsZ - 1;
    const std::uint8_t congestion = traffic->CongestionCell(x, cellZ);
    const double percent = (static_cast<double>(congestion) * (1.0f / 255.0f)) * 100.0;
    return SetStaticControlNumericPercent(win, id, static_cast<std::uint32_t>(static_cast<std::int64_t>(percent)));
}

// --- the traffic tips (the route query's hover text) -------------------------------------------------------

namespace {
// _nTravelTypeStrings (i386 0x00ab96a0): the travel types' names, string group 0xea5524eb.
constexpr std::uint32_t kTravelTypeStrings[9] = {0x2b8b39fe, 0x2b8b3a10, 0x8b8b3a1a, 0xab8b3a26, 0x8b8b3ab4,
                                                 0xcb8c5c08, 0xab8b3a4a, 0x2bc7e0d2, 0xcc05a60f};
constexpr std::uint32_t kStrNoTraffic = 0x2baab5c0;
// The per-type volumes as lines "name: count" (joined by "\n"); the "no traffic" string when every one is 0.
void AppendTravelVolumes(const std::int32_t (&volumes)[9], cRZString& text) {
    IQueryHost* host = QueryHost();
    if (!host) return;
    for (int type = 0; type < 9; ++type) {
        if (volumes[type] == 0) continue;
        cRZString name;
        host->LoadString(kStringGroup, kTravelTypeStrings[type], name);
        char line[512];
        std::snprintf(line, sizeof line, "%s: %d", name.ToChar(), volumes[type]);
        std::string joined = text.ToChar();
        if (!joined.empty()) joined += "\n";
        joined += line;
        text.AssignFromCString(joined.c_str());
    }
    if (StringLength(&text) == 0) host->LoadString(kStringGroup, kStrNoTraffic, text);
}
// Adds a live trip's count to each type it travels by (a trip by any of 0x1cc does not count as a car trip).
void AddTripVolume(std::uint32_t types, std::uint32_t count, std::int32_t (&volumes)[9]) {
    if (types & 0x1cc) types &= ~1u;
    for (int type = 0; type < 9; ++type)
        if (types & (1u << type)) volumes[type] += static_cast<std::int32_t>(count);
}
bool LiveTrip(const cSC4TripData& trip) { return (trip.flags & 8) != 0 && (trip.flags & 2) == 0; }
// The occupant's groups (property 0xaa1dd396, a uint32 array: variant type 0x8006); false without them.
bool OccupantGroups(cISC4Occupant* occupant, const std::uint32_t*& groups, std::uint32_t& count) {
    cISCPropertyHolder* holder = occupant ? occupant->AsPropertyHolder() : nullptr;
    cISCProperty* property = holder ? holder->GetProperty(0xaa1dd396) : nullptr;
    cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
    if (!value || value->GetType() != 0x8006) return false;
    count = value->GetCount();
    groups = value->RefUint32();
    return groups != nullptr || count == 0;
}
bool HasGroup(const std::uint32_t* groups, std::uint32_t count, std::uint32_t group) {
    for (std::uint32_t i = 0; i < count; ++i)
        if (groups[i] == group) return true;
    return false;
}
}  // namespace

// i386 0x00215438
void cSC4ViewInputControlQuery::CalculateTripVolumeFromTrafficPaths(const std::list<cSC4TripData>* trips, cRZString& text) {
    if (!trips) return;
    std::int32_t volumes[9] = {};
    for (const cSC4TripData& trip : *trips)
        if (LiveTrip(trip)) AddTripVolume(trip.extra, trip.count, volumes);
    AppendTravelVolumes(volumes, text);
}

// i386 0x0021560e: the lots' trips, then the neighbor connections', as the route query walks them.
void cSC4ViewInputControlQuery::CalculateTripVolumeFromTrafficPaths(const SC4CellRect& rect, cRZString& text, bool reverse) {
    IQueryHost* host = QueryHost();
    IQueryRoutes* routes = host ? host->Routes() : nullptr;
    if (!routes) return;
    std::int32_t volumes[9] = {};
    std::vector<QueryRouteSource> lots, neighbors;
    routes->Sources(lots, neighbors);
    for (const std::vector<QueryRouteSource>* group : {&lots, &neighbors}) {
        for (const QueryRouteSource& source : *group) {
            if (!source.trips) continue;
            const bool overlaps = source.rect[0] <= rect.x1 && rect.x0 <= source.rect[2] && source.rect[1] <= rect.z1 && rect.z0 <= source.rect[3];
            for (const cSC4TripData& trip : *source.trips) {
                if (!LiveTrip(trip)) continue;
                if (!overlaps && !DoesRouteCrossCell(trip, rect, reverse)) continue;
                AddTripVolume(GetRouteTravelTypes(trip, reverse), trip.count, volumes);
            }
        }
    }
    AppendTravelVolumes(volumes, text);
}

// i386 0x00215b18: a building's traffic tip. Its groups pick the title and icon: residential shows its lot's own trips; the
// others (and the transit stations, by the legend's reverse toggle) every trip through the lot's rect.
void cSC4ViewInputControlQuery::GetBuildingOccupantTrafficInfo(cRZString& title, cRZString& text, std::uint32_t& icon) {
    IQueryHost* host = QueryHost();
    IQueryRoutes* routes = host ? host->Routes() : nullptr;
    QueryRouteOccupant building;
    if (!routes || !routes->Describe(occupant_, building) || building.kind != 1) return;
    const std::uint32_t* groups = nullptr;
    std::uint32_t count = 0;
    if (!OccupantGroups(occupant_, groups, count)) return;
    routeMode_ = 1;
    const SC4CellRect rect{building.rect[0], building.rect[1], building.rect[2], building.rect[3]};
    auto has = [&](std::uint32_t group) { return HasGroup(groups, count, group); };
    if (has(0x1000)) {
        host->LoadString(kStringGroup, 0x0baab7ff, title);
        icon = 0x14416208;
        CalculateTripVolumeFromTrafficPaths(building.trips, text);
        return;
    }
    if (has(0x1001)) {
        host->LoadString(kStringGroup, 0x4baab823, title);
        icon = 0x14416202;
    } else if (has(0x1002)) {
        host->LoadString(kStringGroup, 0x0baab82d, title);
        icon = 0x14416206;
    } else if (has(0x1004)) {
        host->LoadString(kStringGroup, 0x4baab823, title);
        icon = 0x1441620a;
    } else if (has(0x1005)) {
        if (has(0x1500)) icon = 0x14416207;
        else if (has(0x1502)) icon = 0x14416203;
        else if (has(0x1503) || has(0x1504) || has(0x1505) || has(0x1506) || has(0x1507)) icon = 0x14416201;
        else if (has(0x150a) || has(0x150b)) icon = 0x1441620c;
        else if (has(0x1006)) icon = 0x14416204;
        else icon = 0x14416200;
        host->LoadString(kStringGroup, 0x4baab823, title);
    } else if (has(0x1003)) {
        routeMode_ = 3;
        icon = 0x14416209;
        const bool reverse = LegendToggled(0, legendOn_);
        if (has(0x1301) || has(0x1302) || has(0x1303) || has(0x1307) || has(0x1304)) {
            host->LoadString(kStringGroup, 0xabaab83b, title);
        } else if (has(0x1300)) {
            host->LoadString(kStringGroup, 0xcbaab854, title);
        } else {
            CalculateTripVolumeFromTrafficPaths(rect, text, reverse);
            if (StringLength(&text) == 0) return;
            host->LoadString(kStringGroup, 0x4baab823, title);
            icon = 0x14416209;
            return;
        }
        CalculateTripVolumeFromTrafficPaths(rect, text, reverse);
        return;
    } else if (has(0x150a) || has(0x150b)) {
        CalculateTripVolumeFromTrafficPaths(rect, text, false);
        if (StringLength(&text) == 0) return;
        host->LoadString(kStringGroup, 0x4baab823, title);
        icon = 0x1441620c;
        return;
    } else {
        return;
    }
    CalculateTripVolumeFromTrafficPaths(rect, text, false);
}

// i386 0x0021625c: a network piece's traffic tip. The piece's first network type picks the title and the travel types listed
// (road-like pieces: car, bus, passenger and freight; rail: its two; subway: its own), each with the traffic simulator's edge
// density at the piece's cell in the legend's direction.
void cSC4ViewInputControlQuery::GetNetworkOccupantTrafficInfo(cRZString& title, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryRoutes* routes = host ? host->Routes() : nullptr;
    QueryRouteOccupant piece;
    if (!routes || !routes->Describe(occupant_, piece) || piece.kind != 2) return;
    const bool reverse = LegendToggled(0, legendOn_);
    struct Row { int travelType; std::uint32_t name; };
    static constexpr Row kRoad[] = {{0, 0x2b8b39fe}, {1, 0x2b8b3a10}, {2, 0x8b8b3a1a}, {4, 0x8b8b3ab4}, {7, 0x2bc7e0d2}, {8, 0xcc05a60f}};
    // NAM.dll's dual network transit (Windows hook 004d09d1) adds monorail to the rail rows.
    static constexpr Row kRail[] = {{3, 0x4b8b4693}, {5, 0xcb8c5c08}, {8, 0xcc05a60f}};
    static constexpr Row kSubway[] = {{6, 0xab8b3a4a}};
    // (network type, title, rows) in the order the original asks IsOfType
    struct Kind { int type; std::uint32_t title; const Row* rows; int count; };
    static constexpr Kind kKinds[] = {{0, 0x6a5589d4, kRoad, 6},       {1, 0x4a5589f3, kRail, 2},  {2, 0xaa5589fb, kRoad, 6},
                                      {3, 0x8a558a04, kRoad, 6},       {7, 0x8a558a10, kSubway, 1}, {6, 0x8b8c5cd0, kRoad, 6},
                                      {8, 0x8b8c5cbd, kRoad, 6},       {9, 0x0be09ca2, kRoad, 6},  {10, 0x4bd9fdd8, kRoad, 6},
                                      {11, 0xcbe09c9b, kRoad, 6},      {12, 0x2be09c9e, kRoad, 6}};
    const native::NamSettings* nam = native::NamOn();
    const bool namDual = nam && nam->dualNetworkTransit;
    for (const Kind& kind : kKinds) {
        if ((piece.types & (1u << kind.type)) == 0) continue;
        host->LoadString(kStringGroup, kind.title, title);
        const int count = kind.rows == kRail && namDual ? 3 : kind.count;
        for (int i = 0; i < count; ++i) {
            const std::uint16_t volume = routes->EdgeDensity(piece.rect[0], piece.rect[1], kind.rows[i].travelType, reverse);
            if (volume == 0) continue;
            cRZString name;
            host->LoadString(kStringGroup, kind.rows[i].name, name);
            char line[512];
            std::snprintf(line, sizeof line, "%s: %d", name.ToChar(), static_cast<int>(volume));
            std::string joined = text.ToChar();
            if (!joined.empty()) joined += "\n";
            joined += line;
            text.AssignFromCString(joined.c_str());
        }
        break;
    }
    if (StringLength(&text) == 0) host->LoadString(kStringGroup, kStrNoTraffic, text);
    // port (mod "realistic"): the junction's kind above the numbers, on road pieces (network types 0, 2, 3, 6, 10, 11, 12)
    if ((piece.types & 0x1c4du) == 0) return;
    if (const std::string kind = routes->JunctionKind(piece.rect[0], piece.rect[1]); !kind.empty())
        text.AssignFromCString((kind + "\n" + text.ToChar()).c_str());
}
// PC 0x004C3B10 (x87, float constants 0.8 and 0.19999999; inlined on the Mac at each use): no capacity reads 0, up to 80 % used
// reads full, beyond that the meter falls linearly to empty at 100 % (and stays empty above it).
float cSC4ViewInputControlQuery::Ratio(std::uint32_t used, std::uint32_t capacity) {
    if (capacity == 0) return 0.0f;
    const float total = static_cast<float>(capacity);
    if (static_cast<float>(used) <= total * 0.8f) return 1.0f;
    float left = 0.0f;
    if (used < capacity) left = static_cast<float>(static_cast<std::int32_t>(capacity - used));
    return left / (total * 0.19999999f);
}

// i386 0x0021d186 (with 0x0021d140 inlined): the lot of the occupant, its headlines, the three most important appended.
void cSC4ViewInputControlQuery::GetBuildingOccupantHeadlines(cISC4Occupant* occupant, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryLot* lot = host && host->LotManager() && occupant ? host->LotManager()->GetLotForOccupant(occupant) : nullptr;
    if (!lot) return;
    std::multimap<int, cRZString> headlines;
    GetLotHeadlines(lot, headlines);
    int appended = 0;
    for (auto it = headlines.rbegin(); it != headlines.rend() && appended < 3; ++it, ++appended) {
        if (text.Strlen() != 0) text.AppendString(cRZString("\n"));
        text.AppendString(it->second);
    }
}

// ---- the debug read-outs ---------------------------------------------------------------------------------------------

namespace {
void AppendFormatted(cRZString& text, const char* format, ...) __attribute__((format(printf, 2, 3)));
void AppendFormatted(cRZString& text, const char* format, ...) {
    char buffer[512];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof buffer, format, args);
    va_end(args);
    text.AppendString(cRZString(buffer));
}
// a property's value as the read-outs take it (property 0x14 -> value 0x18 -> AsUint32 0x124 / AsFloat32 0x144); false without it
bool PropertyUint32(cISCPropertyHolder* holder, std::uint32_t id, std::uint32_t& out) {
    cISCProperty* property = holder ? holder->GetProperty(id) : nullptr;
    cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
    if (!value) return false;
    out = value->AsUint32();
    return true;
}
bool PropertyFloat(cISCPropertyHolder* holder, std::uint32_t id, float& out) {
    cISCProperty* property = holder ? holder->GetProperty(id) : nullptr;
    cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
    if (!value) return false;
    out = value->AsFloat32();
    return true;
}
}  // namespace

// i386 0x002119c0: the building's capacity and wealth, its power, the pollution plants' capacities, the recycling reduction,
// its water use or production and its age degradation, one line each.
void cSC4ViewInputControlQuery::DescribeBuilding(cISC4Occupant* occupant, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    if (!occupant || !debug) return;
    void* raw = nullptr;
    if (occupant->QueryInterface(kIID_cISC4BuildingOccupant, &raw) && raw) {
        auto* building = static_cast<cISC4BuildingOccupant*>(raw);
        const BuildingProfile& profile = building->GetBuildingProfile();
        if (profile.capacity != 0) AppendFormatted(text, "Capacity: %d\n", static_cast<int>(profile.capacity));
        if (profile.wealth == 2) text.AppendString(cRZString("Wealth $$\n"));
        else if (profile.wealth == 3) text.AppendString(cRZString("Wealth $$$\n"));
        else if (profile.wealth == 1) text.AppendString(cRZString("Wealth $\n"));
        building->Release();
    }
    std::uint32_t consumed = 0;
    if (debug->OccupantPowerConsumed(occupant, consumed)) AppendFormatted(text, "Power consumed: %d\n", static_cast<int>(consumed));
    std::uint32_t produced = 0, used = 0;
    if (debug->OccupantPowerProduced(occupant, produced, used)) {
        AppendFormatted(text, "Power produced: %d\n", static_cast<int>(produced));
        if (produced != 0) AppendFormatted(text, "Power capacity used: %d%%\n", static_cast<int>(used * 100u / produced));
    }
    cISCPropertyHolder* holder = occupant->AsPropertyHolder();
    // the incinerator, waste-to-energy and water treatment plants: the current capacity, then the used share of it
    auto plant = [&](std::uint32_t capacityProperty, std::uint32_t usedProperty, const char* capacityLine, const char* usedLine) {
        std::uint32_t capacity = 0;
        if (!debug->PollutionCurrentCapacity(capacityProperty, occupant, capacity)) return false;
        AppendFormatted(text, capacityLine, static_cast<int>(capacity));
        std::uint32_t usedValue = 0;
        if (capacity != 0 && PropertyUint32(holder, usedProperty, usedValue))
            AppendFormatted(text, usedLine, static_cast<int>(usedValue * 100u / capacity));
        return true;
    };
    plant(0xa8ebcf0c, 0xa8fcdba8, "Incinerator Capacity: %d\n", "Incinerator capacity used: %d%%\n");
    if (plant(0x48ebd0b1, 0x28fcdbb0, "Waste to energy capacity: %d\n", "Waste to energy capacity used: %d%%\n")) {
        std::uint32_t maximum = 0;
        // the original's format is "Max power generated: %d%\n"; its C library prints the stray "%\n" as the newline alone
        if (holder && cSCPropertyHelp::GetPropertyValue(holder, 0x08fd1613, maximum))
            AppendFormatted(text, "Max power generated: %d\n", static_cast<int>(maximum));
    }
    plant(0xc8ebd131, 0x08fcdb69, "Water treatment capacity: %d\n", "Water treatment capacity used: %d%%\n");
    float reduction = 0.0f;
    if (debug->RecyclingCurrentCapacity(occupant, reduction))   // rounded to the nearest percent (the compiled 1.5 * 2^23 trick)
        AppendFormatted(text, "Recycling center %% reduction: %d%%\n", static_cast<int>(std::nearbyint(reduction * 100.0f)));
    std::uint32_t water = 0;
    if (PropertyUint32(holder, 0xc8ed2d84, water) && water != 0) {
        AppendFormatted(text, "Water consumed: %d", static_cast<int>(water));
        text.AppendString(cRZString(debug->IsBuildingWatered(occupant) ? " (watered)\n" : " (unwatered)\n"));
    }
    std::uint32_t waterCapacity = 0;
    if (PropertyUint32(holder, 0x88ed3303, waterCapacity) && waterCapacity != 0)
        AppendFormatted(text, "Water Produced: %d//%d\n", static_cast<int>(debug->WaterProduction(occupant)), static_cast<int>(waterCapacity));
    float degradation = 0.0f;
    if (PropertyFloat(holder, 0xc910b4cf, degradation) && degradation > 0.0f)
        AppendFormatted(text, "Age Degradation: %02.2f%%\n", static_cast<double>(degradation) * 100.0);
}

// i386 0x00210cc8: the cell's zone, land value, altitude, flammability, power and pollution; a landfill's usage; on a network
// cell the capacity / volume / congestion per network and the volume per travel type; on a lot its trip length and jobs.
void cSC4ViewInputControlQuery::DescribeCell(std::uint32_t zoneType, const float* position, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    if (!debug || !host->City()) return;
    int x = 0, z = 0;
    host->City()->PositionToCell(position[0], position[2], x, z);
    static const char* const kZones[16] = {"None", "R#", "R##", "R###", "C#", "C##", "C###", "Ir", "Il", "Ih",
                                           "Military", "Airport", "Seaport", "Spaceport", "Landfill", "Plopped Bldg"};
    const int landValueType = debug->LandValueType(x, z);
    const char* landValueName = landValueType == 1 ? "Low" : landValueType == 2 ? "Medium" : landValueType == 3 ? "High" : "";
    int air = 0, water = 0, garbage = 0;
    bool radioactive = false;
    debug->PollutionValues(x, z, air, water, garbage, radioactive);
    cRZString cell;
    cell.Sprintf("Zoned: %s\nLand Value %d:%d (%s)\nAlt: %d Flam: %d\n%s\nPollution: Air:%d Water:%d Garbage:%d Rad?:%d",
                 zoneType < 16 ? kZones[zoneType] : "Unknown", debug->IntrinsicLandValue(x, z), debug->LandValue(x, z), landValueName,
                 static_cast<int>(debug->Altitude(position[0], position[2])), debug->Flammability(x, z),
                 debug->CellPowered(x, z) ? "Powered" : "Unpowered", air, water, garbage, radioactive ? 1 : 0);
    if (zoneType == 0xe) {
        std::uint32_t usage = 0, capacity = 0;
        if (IQueryLandfillDeveloper* landfill = host->LandfillDeveloper()) landfill->GetLandfillUsage(usage, capacity);
        // as compiled: the share itself (0..1), printed with a percent sign
        AppendFormatted(cell, "Used landfill capacity: %.0f%%\n", static_cast<double>(static_cast<float>(usage) / static_cast<float>(capacity)));
    }
    if (debug->NetworkOccupantAt(x, z)) {
        static const char* const kNetString[6] = {"Wk", "Rd", "Rl", "Su", "El", "Mo"};
        static const char* const kTravelString[9] = {"Wk", "Ca", "Bu", "Pt", "Tr", "Ft", "Su", "El", "Mo"};
        float capacity[6] = {0.0f};
        for (int type = 1; type < 6; ++type) capacity[type] = debug->NetworkCapacity(type, x, z);
        float volume[9] = {};
        for (int travel = 0; travel < 9; ++travel)
            volume[travel] = static_cast<float>(debug->EdgeDensity(WideCells() ? x : (x & 0xff), WideCells() ? z : (z & 0xff), travel, false) +
                                                debug->EdgeDensity(WideCells() ? x : (x & 0xff), WideCells() ? z : (z & 0xff), travel, true));
        // roads carry cars and trucks, rail passengers and freight. DIVERGENCE: the original never fills the monorail entry
        // (it reads a stale stack word); the port shows 0 there.
        const float networkVolume[6] = {0.0f, volume[1] + volume[4], volume[3] + volume[5], volume[6], volume[7], 0.0f};
        for (int n = 0; n < 6; ++n)
            if (capacity[n] != 0.0f)
                AppendFormatted(cell, " %s: cap(%.0f) vol(%.0f) cong(%.1f)", kNetString[n], static_cast<double>(capacity[n]),
                                static_cast<double>(networkVolume[n]), static_cast<double>(networkVolume[n] / capacity[n]));
        for (int t = 0; t < 9; ++t)
            if (volume[t] != 0.0f) AppendFormatted(cell, " %s: %.0f", kTravelString[t], static_cast<double>(volume[t]));
        cell.AppendString(cRZString(" "));
    }
    bool travelDesignate = false;
    std::uint32_t jobs[3] = {};
    if (debug->LotAt(x, z, travelDesignate, jobs)) {
        const std::uint8_t tripLength = debug->TripLength(x, z);
        if (tripLength == 0) cell.AppendString(cRZString("Trip length(n/a) "));
        else AppendFormatted(cell, "Trip length(%.2f) ", static_cast<double>(static_cast<float>(tripLength) * (1.0f / 255.0f) * debug->TripScale()));
        if (!travelDesignate)
            AppendFormatted(cell, "Jobs %d:%d:%d", static_cast<int>(jobs[0]), static_cast<int>(jobs[1]), static_cast<int>(jobs[2]));
    }
    text.AppendString(cell);
}

// i386 0x00212134: the growth developers' maps at the cell for the zone's family: max capacity, capacity and desirability per
// wealth (residential, industrial) or desirability only (commercial service and office).
void cSC4ViewInputControlQuery::DescribeDemand(int x, int z, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    if (!debug) return;
    struct Cell { int maxCapacity = 0, capacity = 0, desirability = 0; };
    auto read = [&](std::uint32_t type) {
        std::uint16_t maxCapacity = 0, capacity = 0;
        std::int16_t desirability = 0;
        debug->DeveloperCell(type, x, z, maxCapacity, capacity, desirability);
        return Cell{maxCapacity, capacity, desirability};
    };
    cRZString demand;
    const std::uint32_t zone = host->ZoneTypeAt(x, z);
    if (zone < 10) {
        const std::uint32_t bit = 1u << zone;
        if (bit & 0xe) {
            const Cell a = read(0x1010), b = read(0x1020), c = read(0x1030);
            demand.Sprintf("R demand mc$:%d, c$:%d, d$:%d\nR demand mc$$:%d, c$$:%d, d$$:%d\nR demand mc$$$:%d, c$$$:%d, d$$$:%d\n",
                           a.maxCapacity, a.capacity, a.desirability, b.maxCapacity, b.capacity, b.desirability, c.maxCapacity,
                           c.capacity, c.desirability);
        } else if (bit & 0x70) {
            demand.Sprintf("Cs demand: d$:%d; d$$:%d; d$$$:%d\nCo demand d$$:%d; d$$$:%d\n", read(0x3110).desirability,
                           read(0x3120).desirability, read(0x3130).desirability, read(0x3320).desirability, read(0x3330).desirability);
        } else if (bit & 0x380) {
            const Cell a = read(0x4100), b = read(0x4200), c = read(0x4300), d = read(0x4400);
            demand.Sprintf("I Demand mc$:%d, c$:%d, d$:%d\nI Demand mc$$d:%d, c$$d:%d, d$$d:%d\nI Demand mc$$m:%d, c$$m:%d, d$$m:%d; "
                           "mc$$$:%d, c$$$:%d, d$$$:%d\n",
                           a.maxCapacity, a.capacity, a.desirability, b.maxCapacity, b.capacity, b.desirability, c.maxCapacity,
                           c.capacity, c.desirability, d.maxCapacity, d.capacity, d.desirability);
        }
    }
    text.AppendString(demand);
}

// i386 0x002126ea: the lot's occupancy per developer type with the type's desirability at the cell (0 when the lot has no room
// for that type, clamped to 0..100 %).
void cSC4ViewInputControlQuery::DescribePopulation(int x, int z, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    std::vector<IQueryDebugReadouts::Occupancy> occupancy;
    if (!debug || !debug->LotOccupancy(x, z, occupancy)) return;
    static const std::pair<std::uint32_t, const char*> kNames[] = {
        {0x1010, "R$"},   {0x1020, "R$$"},  {0x1030, "R$$$"}, {0x3110, "Cs$"}, {0x3120, "Cs$$"}, {0x3130, "Cs$$$"},
        {0x3320, "Co$$"}, {0x3330, "Co$$$"}, {0x4100, "Ir"},  {0x4200, "Id"},  {0x4300, "Im"},   {0x4400, "Ih"}};
    for (const auto& entry : occupancy) {
        const char* name = "";
        for (const auto& known : kNames)
            if (known.first == entry.type) name = known.second;
        std::uint16_t maxCapacity = 0, capacity = 0;
        std::int16_t desirability = 0;
        debug->DeveloperCell(entry.type, x, z, maxCapacity, capacity, desirability);
        float share = 0.0f;
        if (entry.available != 0) {
            const float value = static_cast<float>(desirability) / 100.0f;
            if (!(value < 0.0f)) share = value <= 1.0f ? value : 1.0f;
        }
        AppendFormatted(text, "%s %.0f%% (%.0f%%), ", name, static_cast<double>(100.0f * entry.share), static_cast<double>(share * 100.0f));
    }
    text.AppendString(cRZString("\n"));
}

// i386 0x0021d276 (PC 0x004D5E30, spec city-tools-input.md 8.11.4). The debug query (shift+control+alt with the debug flag) shows
// the exemplar name over the developer's read-outs of the building, its lot's cell, demand and population instead.
void cSC4ViewInputControlQuery::GetBuildingOccupantTipInfo(cRZString& title, cRZString& text, std::uint32_t& icon,
                                                           std::uint32_t& meter, float& meterValue) {
    IQueryHost* host = QueryHost();
    if (!host || !occupant_) return;
    cISCPropertyHolder* holder = occupant_->AsPropertyHolder();
    IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotForOccupant(occupant_) : nullptr;
    if (IsDebugQueryEnabled()) {
        icon = 0;
        if (holder) cSCPropertyHelp::GetPropertyValue(holder, 0x20, title);
        DescribeBuilding(occupant_, text);
        if (lot && host->City()) {
            float center[3] = {0.0f, 0.0f, 0.0f};
            lot->GetCenter(center);
            int cellX = 0, cellZ = 0;
            host->City()->PositionToCell(center[0], center[2], cellX, cellZ);
            DescribePopulation(cellX, cellZ, text);
            DescribeDemand(cellX, cellZ, text);
            DescribeCell(host->ZoneTypeAt(cellX, cellZ), center, text);
        }
        return;
    }
    cRZString name;
    GetOccupantName(occupant_, name);
    title = name;
    // property 0xaa1dd396 (occupant groups) must be a uint32 array (variant type 0x8006); anything else goes to the headlines
    cISCProperty* property = holder ? holder->GetProperty(0xaa1dd396) : nullptr;
    cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
    if (value && value->GetType() == 0x8006) {
        const std::uint32_t count = value->GetCount();
        const std::uint32_t* groups = value->RefUint32();
        auto has = [&](std::uint32_t group) {
            for (std::uint32_t i = 0; i < count; ++i)
                if (groups[i] == group) return true;
            return false;
        };
        // the R / C / I wealth line: the developer type of the lot's building purpose at the lot's wealth
        auto wealthLine = [&](std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> lines) {
            if (!lot) return;
            const std::uint32_t type = host->DeveloperTypeOf(lot->GetBuildingType(false), GetBuildingWealth(lot));
            for (const auto& line : lines)
                if (line.first == type) { host->LoadString(kStringGroup, line.second, text); return; }
        };
        if (has(0x1000)) {
            icon = 0x14416208;
            wealthLine({{0x1010, 0xca95f27e}, {0x1020, 0x6a95f2b0}, {0x1030, 0xca95f2b8}});
        } else if (has(0x1001)) {
            icon = 0x14416202;
            wealthLine({{0x3110, 0x8a95f2bf}, {0x3120, 0xaa95f2dc}, {0x3130, 0x8a95f2e4}, {0x3320, 0x0a95f39a}, {0x3330, 0x6a95f3b3}});
        } else if (has(0x1002)) {
            icon = 0x14416206;
            wealthLine({{0x4100, 0x4a95f2eb}, {0x4200, 0x2a95f324}, {0x4300, 0x6a95f313}, {0x4400, 0xca95f31c}});
        } else if (has(0x1003)) {
            // transport: airport and seaport usage, else the station's riders of its capacity (the transit switch at its cell)
            if (has(0x1508) || has(0x1509)) {
                const bool airport = has(0x1508);
                meter = airport ? 0x14416214 : 0x14416215;
                IQueryPortDeveloper* port = airport ? host->AirportDeveloper() : host->SeaportDeveloper();
                std::uint32_t usage = 0, capacity = 0;
                if (lot && port && port->GetUsageAndCapacity(lot, usage, capacity)) meterValue = Ratio(usage, capacity);
            } else {
                float position[3] = {0.0f, 0.0f, 0.0f};
                occupant_->GetPosition(position);
                int cellX = 0, cellZ = 0;
                if (host->City()) host->City()->PositionToCell(position[0], position[2], cellX, cellZ);
                meterValue = 0.0f;
                IQueryTrafficSim::TransitData data;
                IQueryTrafficSim* traffic = host->TrafficSim();
                if (traffic && traffic->GetTransitSwitchQueryData(cellX, cellZ, data) && data.served != 0) {
                    const auto served = static_cast<std::uint32_t>(data.served), usage = static_cast<std::uint32_t>(data.usage);
                    meterValue = usage == 0 ? 1.0f : std::min(1.0f, static_cast<float>(served) / static_cast<float>(usage));
                }
                static constexpr std::pair<std::uint32_t, std::uint32_t> kKinds[] = {
                    {0x1307, 0x1441621c}, {0x1300, 0x1441621b}, {0x1301, 0x1441621a}, {0x1302, 0x1441621c},
                    {0x1303, 0x1441621c}, {0x1304, 0x14416215}, {0x130b, 0x1441620f}};
                for (const auto& kind : kKinds)
                    if (has(kind.first)) { meter = kind.second; break; }
            }
            icon = 0x14416209;
        } else if (has(0x1004)) {
            icon = 0x1441620a;
            if (has(0x1400)) {
                IQueryPowerSim* power = host->PowerSim();
                meterValue = power ? power->GetCurrentPlantEfficiencyPercent(occupant_) : 0.0f;
                meter = 0x14416218;
            } else if (has(0x1401)) {
                meter = 0x14416219;
                float efficiency = 0.0f;
                bool pumpFlag = false;
                if (IQueryPlumbingSim* plumbing = host->PlumbingSim())
                    plumbing->GetWaterProducerInfo(occupant_, nullptr, nullptr, &efficiency, &pumpFlag, nullptr);
                meterValue = efficiency;
                if (pumpFlag) host->LoadString(kStringGroup, 0x4a5fb66a, text);
            } else if (has(0x1402)) {
                meter = 0x14416217;
                float maximum = 0.0f, current = 0.0f;
                if (IQueryPollutionSim* pollution = host->PollutionSim()) {
                    pollution->RecyclingCenterMaxCapacity(occupant_, maximum);
                    pollution->RecyclingCenterCurrentCapacity(occupant_, current);
                }
                // as compiled: the guard tests the current load while the maximum divides (a zero maximum reads full)
                meterValue = 0.0f;
                if (current > 0.0f) meterValue = current / maximum;
                if (meterValue > 1.0f) meterValue = 1.0f;
            }
        } else if (has(0x1501)) {
            icon = 0x14416207;
            meter = 0x14416212;
            IQueryPoliceSim* police = host->PoliceSim();
            if (police) {
                const float jailed = police->JailEfficiency();
                const auto capacity = static_cast<std::uint32_t>(police->JailCapacity(occupant_));
                float inmates = jailed * static_cast<float>(capacity);
                if (inmates <= 0.0f) inmates = 0.0f;
                meterValue = Ratio(static_cast<std::uint32_t>(inmates), capacity);
            } else {
                meterValue = 0.0f;
            }
        } else if (has(0x1500)) {
            icon = 0x14416207;
            meter = 0x14416212;
            IQueryPoliceSim* police = host->PoliceSim();
            meterValue = police ? police->StationEffectiveness(occupant_) : 0.0f;
        } else if (has(0x1502)) {
            icon = 0x14416203;
            meter = 0x14416211;
            IQueryFireSim* fire = host->FireSim();
            meterValue = fire ? fire->StationEffectiveness(occupant_) : 0.0f;
        } else if (has(0x1503) || has(0x1504) || has(0x1505) || has(0x1506) || has(0x1507)) {
            // schools (0x1503..0x1506) and hospitals (0x1507): the building's grade
            const bool hospital = !(has(0x1503) || has(0x1504) || has(0x1505) || has(0x1506));
            icon = 0x14416201;
            meter = hospital ? 0x14416216 : 0x14416210;
            QueryEducationRecord record;
            IQueryResidentialSim* residential = host->ResidentialSim();
            if (residential && (hospital ? residential->GetHospitalQueryData(occupant_, record)
                                         : residential->GetSchoolQueryData(occupant_, record)))
                meterValue = record.grade;
        } else if (has(0x150a) || has(0x150b)) {
            icon = 0x1441620c;
        } else if (has(0x1006)) {
            icon = 0x14416204;
        } else {
            icon = 0x14416200;
        }
        title = name;
    }
    GetBuildingOccupantHeadlines(occupant_, text);
    if (!lot || !host->Routes()) return;   // port (mod "realistic"): commute, parking and shoppers' lines
    SC4CellRect cells{};
    lot->GetCellRect(cells);
    // parking: at the lot's middle cell, as the parking around one corner of a large lot can differ from the rest of it
    for (const auto& line : {host->Routes()->OutOfWork(cells.x0, cells.z0),
                             host->Routes()->Parking((cells.x0 + cells.x1) / 2, (cells.z0 + cells.z1) / 2),
                             host->Routes()->Shoppers(cells.x0, cells.z0)}) {
        if (line.empty()) continue;
        if (text.Strlen() != 0) text.AppendString(cRZString("\n"));
        text.AppendString(cRZString(line.c_str()));
    }
}
// @ 0x1002c5558 / 0x1002c55ae: the property's name, else the exemplar's localized name, else the plain property 0x20
void cSC4ViewInputControlQuery::GetPropOccupantSummaryInfo(cRZString& title) {
    IQueryHost* host = QueryHost();
    cISCPropertyHolder* holder = occupant_->AsPropertyHolder();
    if (cSCPropertyHelp::GetPropertyValue(holder, 0x899afbad, title)) return;
    if (host && host->LoadExemplarString(title, holder, 0x8a416a99)) return;
    cSCPropertyHelp::GetPropertyValue(holder, 0x20, title);
}
void cSC4ViewInputControlQuery::GetFloraOccupantSummaryInfo(cRZString& title) { GetPropOccupantSummaryInfo(title); }

// @ 0x1002c515c: the network piece's kind as a word, tried in the order road(2), rail(8), ... ; the pipe network adds the pipe counts in debug
void cSC4ViewInputControlQuery::GetNetworkOccupantSummaryInfo(cRZString& title, cRZString& text) {
    IQueryHost* host = QueryHost();
    IQueryNetworkOccupant* network = host && occupant_ ? host->NetworkOccupant(occupant_) : nullptr;
    if (!network) return;
    // {network type, string instance}; the first type the piece is of wins
    static constexpr struct { std::uint32_t type, instance; } kKinds[] = {
        {2, 0xaa5589fb}, {8, 0x8b8c5cbd}, {0xc, 0x2be09c9e}, {0, 0x6a5589d4}, {1, 0x4a5589f3}, {10, 0x4bd9fdd8},
        {0xb, 0xcbe09c9b}, {9, 0x0be09ca2}, {3, 0x8a558a04}, {4, 0x0a558a0a}, {7, 0x8a558a10}, {6, 0x8b8c5cd0}};
    for (const auto& kind : kKinds) {
        if (!network->IsOfType(kind.type)) continue;
        host->LoadString(kStringGroup, kind.instance, title);
        if (kind.type == 4 && IsDebugQueryEnabled()) {   // the pipe network
            IQueryPlumbingSim* plumbing = host->PlumbingSim();
            const int distressed = plumbing ? plumbing->GetNumDistressedPipes() : 0;
            const int pipes = plumbing ? plumbing->GetNumPipes() : 0;
            text.Sprintf("Distressed Pipes: %d / %d\n", distressed, pipes);
        }
        break;
    }
    network->Release();
}

// @ 0x1002cfae0: the wealth of the lot's building type (its profile), else of the lot's occupants
std::uint32_t cSC4ViewInputControlQuery::GetBuildingWealth(IQueryLot* lot) {
    const std::uint32_t buildingType = lot->GetBuildingType(false);
    if (buildingType != 0) {
        IQueryHost* host = QueryHost();
        return host ? host->BuildingTypeWealth(buildingType) : 0;
    }
    return static_cast<std::uint32_t>(lot->GetOccupantWealth());
}

// @ 0x1002cfb90: the sentences the terrain tip shows for a lot, each with an importance key (the multimap keeps equal keys in insertion order):
// a power-line-less lot needing power, pollution / garbage / school / hospital / crime verdicts, the traffic and trip length verdicts that
// depend on the zone (residential 1-3, commercial 4-6, industrial 7-9), a vacated or abandoned lot and a lot that stays below its building's wealth.
void cSC4ViewInputControlQuery::GetLotHeadlines(IQueryLot* lot, std::multimap<int, cRZString>& headlines) {
    IQueryHost* host = QueryHost();
    if (!host || !host->City()) return;
    bool needsPower = lot->GetNeedsPower();
    float center[3] = {0.0f, 0.0f, 0.0f};
    lot->GetCenter(center);
    int cellX = 0, cellZ = 0;
    host->City()->PositionToCell(center[0], center[2], cellX, cellZ);
    int buildingWealth = 0;
    const std::uint32_t buildingType = lot->GetBuildingType(false);
    IQueryGrowthDeveloper* developer = host->FindBestDeveloper(lot);
    const std::uint32_t zone = host->ZoneTypeAt(cellX, cellZ);
    if (!developer) return;
    if (buildingType == 0) needsPower = true;
    else buildingWealth = static_cast<int>(GetBuildingWealth(lot));

    auto add = [&](std::uint32_t instance, int key) {
        cRZString text;
        host->LoadString(kStringGroup, instance, text);
        headlines.emplace(key, text);
    };
    std::uint32_t reading = 0;
    if (cISCPropertyHolder* holder = lot->AsPropertyHolder()) {
        if (cSCPropertyHelp::GetPropertyValue(holder, 0x8999b20b, reading) && reading != 0) add(0x0a5bba2a, 0x5a);
    }
    if (needsPower && !lot->GetHasPower()) add(0x6a5bbba0, 100);
    int value = 0;
    if (GetSubjectivePollution(developer, cellX, cellZ, value) == 2) add(0x8a5bbbf1, value);
    if (GetSubjectiveGarbage(developer, cellX, cellZ, value) == 2) add(0x0a82439f, value);
    std::uint32_t verdict = GetSubjectiveSchoolGrade(developer, cellX, cellZ, value);
    if (verdict == 0) add(0xca5bbc43, value);
    else if (verdict == 2) add(0x2a5bbc39, value);
    verdict = GetSubjectiveHospitalGrade(developer, cellX, cellZ, value);
    if (verdict == 0) add(0x2a5bbc4d, value);
    else if (verdict == 2) add(0x6a5bbc57, value);
    verdict = GetSubjectiveCrimeLevel(developer, cellX, cellZ, value);
    if (verdict == 0) add(0x4a5bbc61, value);
    else if (verdict == 2) add(0x6a5bbc73, value);

    // the trip verdicts by zone group: residential (bits 0xe), commercial (0x70) and industrial (0x380) words differ; other zones skip them
    if (zone < 10) {
        const bool residential = ((0xeu >> zone) & 1) != 0;
        const bool commercial = !residential && ((0x70u >> zone) & 1) != 0;
        const bool industrial = !residential && !commercial && ((0x380u >> zone) & 1) != 0;
        if (residential || commercial || industrial) {
            verdict = GetSubjectiveTrafficLevel(developer, cellX, cellZ, value);
            if (verdict == 0) add(commercial ? 0x6aa87825 : 0x2a5bbc91, value);
            else if (verdict == 2) add(commercial ? 0x0aa87852 : 0x6a5bbc80, value);
            verdict = GetSubjectiveTripLength(developer, cellX, cellZ, value);
            if (residential) {
                if (verdict == 0) add(lot->GetAbandonReason() == 4 ? 0xaa5bbc97 : 0xaa5bbc9f, value);
                else if (verdict == 2) add(0xaa5bbc97, value);
            } else {
                if (verdict == 0) add(0xcaa8785c, value);
                else if (verdict == 2) add(0x2aa8786b, value);
            }
        }
    }
    const int state = lot->GetState();
    if (state == 4) add(0x0a5fbdf2, 0);
    else if (state == 2) add(0x4a5fbdc4, 0);
    if (buildingWealth <= lot->GetOccupantWealth()) return;
    add(0x6a5fbed8, 1);
}

// @ 0x1002c5604: over land the title is "terrain", the zone type names the ground below it (zone 0 and 0xf replace the
// title instead of filling the text, as compiled), then the three most important headlines of the lot under the cell are appended to the text.
void cSC4ViewInputControlQuery::GetTerrainSummaryInfo(cRZString& title, cRZString& text) {
    IQueryHost* host = QueryHost();
    if (!host || !host->City()) return;
    int cellX = 0, cellZ = 0;
    host->City()->PositionToCell(pickX_, pickZ_, cellX, cellZ);
    if (host->TerrainCellHasWater(cellX, cellZ)) return;
    const std::uint32_t zone = host->ZoneTypeAt(cellX, cellZ);
    host->LoadString(kStringGroup, 0x6a5bbca6, title);
    static constexpr std::uint32_t kZoneStrings[16] = {0xaa5bbde4, 0x0a5bbdef, 0xaa5bbe08, 0x8a5bbe12, 0x6a5bbe1f, 0x6a5bbe29, 0xaa5bbe33, 0x0a5bbe3c,
                                                       0xca5bbe4a, 0x0a5bbe51, 0x6a5bbe61, 0xaa5bbe69, 0x2a5bbe6f, 0xca5bbe78, 0x2a5bbe80, 0x2a5bbe85};
    if (zone < 16) host->LoadString(kStringGroup, kZoneStrings[zone], (zone == 0 || zone == 0xf) ? title : text);
    IQueryLot* lot = host->LotManager() ? host->LotManager()->GetLotAtCell(cellX, cellZ, 0) : nullptr;
    if (!lot) return;
    std::multimap<int, cRZString> headlines;
    GetLotHeadlines(lot, headlines);
    int appended = 0;
    for (auto it = headlines.rbegin(); it != headlines.rend() && appended < 3; ++it, ++appended) {
        if (text.Strlen() != 0) text.AppendString(cRZString("\n"));
        text.AppendString(it->second);
    }
}
// @ 0x1002ccd38 (i386 0x00219cde): the click of the building query. The picked occupant (or the occupant of the lot under
// the cursor) is replaced by its lot's building; its query sound plays and its dialog opens: a network piece at the city
// edge opens the neighbor connection dialog, an occupant with a query UI (property 0x2a499f85) its script dialog, and a
// landfill / airport / seaport zone the zone dialog; anything else plays the "nothing to query" sound. Then the cell (the
// building's or piece's position, else the terrain under the cursor): an unanswered click on a landfill / airport / seaport
// zone opens its dialog, and `detailed` (the debug query) writes the cell's dump (WriteDetailedDebugInfo).
//   PARTIAL: the three debug description lines (the cell / piece / building texts the debug query shows) stay at their
//   defaults.
void cSC4ViewInputControlQuery::DescribePick(int x, int y, cRZString& line1, cRZString& line2, cRZString& line3, bool detailed) {
    line1 = cRZString("Query");
    line2 = cRZString("Query extra: none");
    line3 = cRZString("Query extra2: none");
    IQueryHost* host = QueryHost();
    IQueryView* view = host ? host->QueryView() : nullptr;
    if (!view) return;
    cISC4Occupant* occupant = nullptr;
    IQueryLotManager* lots = host->LotManager();
    IOccupantFilter* filter = host->Renderer() ? host->Renderer()->CreateFilter(4) : nullptr;   // cSC4QueriableOccupantFilter
    // The lot's building stands in for the picked occupant (or for the empty cell under the cursor).
    auto takeBuilding = [&](IQueryLot* lot) {
        if (!lot) return;
        lot->AddRef();
        if (cISC4Occupant* building = lot->GetBuildingOccupant()) {
            building->AddRef();
            if (occupant) occupant->Release();
            occupant = building;
        }
        lot->Release();
    };
    if (filter && PickQueriableOccupant(x, y, &occupant, filter)) {
        if (lots) takeBuilding(lots->GetLotForOccupant(occupant));
    } else {
        float pos[3] = {0.0f, 0.0f, 0.0f};
        if (view->PickTerrain(x, y, pos, false) && host->City() && lots) {
            int cellX = 0, cellZ = 0;
            host->City()->PositionToCell(pos[0], pos[2], cellX, cellZ);
            takeBuilding(lots->GetLotAtCell(cellX, cellZ, 0));
        }
    }
    if (filter) filter->Release();

    // After the dialogs the original goes on to the cell (i386 0x0021a6c3): a building's or a network piece's own position, or
    // without either the terrain under the cursor. `dialogShown` is its -0xf5 (a dialog that answers the click already ran),
    // `zoneDialogShown` its -0xf6 (the zone dialog ran: nothing more is done).
    bool dialogShown = false, zoneDialogShown = false, haveCell = false;
    float cellPosition[3] = {0.0f, 0.0f, 0.0f};
    if (occupant) {
        const std::uint32_t occupantType = occupant->GetType();   // vslot 0x1c
        PlayOccupantQuerySound(occupant);
        bool neighborOnly = false;
        if (IQueryNetworkOccupant* network = host->NetworkOccupant(occupant)) {
            network->Release();
            DoNeighborConnectionQueryDialog(occupant);
        } else {
            void* raw = nullptr;
            if (occupant->QueryInterface(0xa8c86142, &raw) && raw) {   // a neighbor connection occupant
                static_cast<cIGZUnknown*>(raw)->Release();
                DoNeighborConnectionQueryDialog(occupant);
                neighborOnly = true;
                dialogShown = true;
            }
        }
        if (!neighborOnly) {
            std::uint32_t queryUi = 0;
            cISCPropertyHolder* holder = occupant->AsPropertyHolder();
            if (holder && cSCPropertyHelp::GetPropertyValue(holder, kPropQueryUi, queryUi)) {
                DoQueryDialog(occupant);   // the coverage rings are the dialog's (DoQueryDialog)
                dialogShown = true;
            } else {
                float position[3] = {0.0f, 0.0f, 0.0f};
                occupant->GetPosition(position);
                int cellX = 0, cellZ = 0;
                if (host->City()) host->City()->PositionToCell(position[0], position[2], cellX, cellZ);
                const std::uint32_t zone = host->ZoneTypeAt(cellX, cellZ);
                if (zone <= 0xe && ((1u << zone) & 0x5800u) != 0) {   // 11 airport, 12 seaport, 14 landfill
                    DoZoneBasedQueryDialog(zone, static_cast<std::uint32_t>(cellX), static_cast<std::uint32_t>(cellZ));
                    dialogShown = zoneDialogShown = true;
                } else if (IViewInputHost* base = ViewInputHost()) {
                    base->PlaySound(1, kSoundNothingToQuery);
                }
            }
        }
        if (occupantType == 0x278128a0) {   // a building: its position (vslot 0x20)
            if (!zoneDialogShown) occupant->GetPosition(cellPosition);
            haveCell = true;
        } else if (occupantType == 0xc772bf98) {
            // a network piece: an underground one (0x4a10afc2) by its own position (vslot 0x148, the same GetPosition), any other
            // (0xa821ef94) by its position, which the original also dumps once here before the cell's dump below.
            //   PARTIAL: the debug description line the original builds for the piece here (its type, edges and capacity)
            //   stays at its default.
            void* raw = nullptr;
            if (occupant->QueryInterface(0x4a10afc2, &raw) && raw) {
                static_cast<cIGZUnknown*>(raw)->Release();
                occupant->GetPosition(cellPosition);
            } else if (IQueryNetworkOccupant* network = host->NetworkOccupant(occupant)) {
                network->Release();
                occupant->GetPosition(cellPosition);
                int pieceX = 0, pieceZ = 0;
                if (host->City()) host->City()->PositionToCell(cellPosition[0], cellPosition[2], pieceX, pieceZ);
                if (detailed) WriteDetailedDebugInfo(pieceX, pieceZ);   // i386 0x0021a5d5
            }
            haveCell = true;
        }
        occupant->Release();
        if (zoneDialogShown) return;
    }
    if (!haveCell && !view->PickTerrain(x, y, cellPosition, false)) return;   // vslot 0x90 PickTerrain
    int cellX = 0, cellZ = 0;
    if (host->City()) host->City()->PositionToCell(cellPosition[0], cellPosition[2], cellX, cellZ);   // city vslot 0x17c
    if (!dialogShown) {   // a landfill, seaport or airport zone answers the click on its cell
        const std::uint32_t zone = host->ZoneTypeAt(cellX, cellZ);
        if (zone <= 0xe && ((1u << zone) & 0x5800u) != 0)
            DoZoneBasedQueryDialog(zone, static_cast<std::uint32_t>(cellX), static_cast<std::uint32_t>(cellZ));
    }
    if (detailed) WriteDetailedDebugInfo(cellX, cellZ);   // i386 0x0021a759
}

namespace {
// The parts the three query dialogs share (each original entry point inlines them): the dialog's window proc and the
// performance meter filter, the row fill (`set` over every row with `setContext`), the dialog tick refresh, the modal loop,
// the rows read back on OK (`get`), and the teardown.
bool RunQueryDialog(cIGZWin* dialog, cISC4Occupant* procOccupant, cIGZWin::EnumChildFn tickFn, void* tickContext1,
                    void* tickContext2, const std::vector<std::pair<cIGZWin::EnumChildFn, void*>>& fills,
                    cIGZWin::EnumChildFn get, void* getContext) {
    IQueryHost* host = QueryHost();
    dialog->PullToFront();
    cSC4QueryDialogWinProc* proc = nullptr;
    void* raw = nullptr;
    if (dialog->QueryInterface(gz::kGZIID_cIGZWinGen, &raw) && raw) {
        auto* gen = static_cast<gz::cIGZWinGen*>(raw);
        proc = new cSC4QueryDialogWinProc(dialog);
        proc->AddRef();
        if (procOccupant) proc->SetOccupant(procOccupant);
        gen->SetWinProc(proc);
        gen->Release();
    }
    static cSC4QueryMessageFilter filter;
    dialog->EnumChildren(kEnumRowIidDialog, &cSC4ViewInputControlQuery::EnumFuncSetFilter, &filter);
    if (procOccupant) procOccupant->AddRef();
    cSC4ViewInputControlQuery::SetEnumSetFunction(tickFn, tickContext1, tickContext2);
    cSC4ViewInputControlQuery::SetQueryDialogWindow(dialog);
    dialog->AddRef();
    for (const auto& fill : fills) dialog->EnumChildren(kEnumRowIidDialog, fill.first, fill.second);
    host->RestoreDialogPlace(dialog);
    const int result = host->RunModalDialog(dialog);
    host->SaveDialogPlace(dialog);
    cSC4ViewInputControlQuery::SetEnumSetFunction(nullptr, nullptr, nullptr);
    if (procOccupant) procOccupant->Release();
    cSC4ViewInputControlQuery::SetQueryDialogWindow(nullptr);
    dialog->Release();
    if (result == 0 && get) dialog->EnumChildren(kEnumRowIidDialog, get, getContext);
    dialog->EnumChildren(kEnumRowIidDialog, &cSC4ViewInputControlQuery::EnumFuncClearFilter, &filter);
    if (proc) proc->SetOccupant(nullptr);
    if (raw) {   // the window proc goes with the window
        static_cast<gz::cIGZWinGen*>(raw)->SetWinProc(nullptr);
    }
    host->CloseDialog(dialog);
    dialog->Release();
    if (proc) proc->Release();
    return result == 0;
}
}  // namespace

// i386 0x00218ed0: the building's own query dialog (script instance = its property 0x2a499f85).
bool cSC4ViewInputControlQuery::DoQueryDialog(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    std::uint32_t instance = 0;
    cISCPropertyHolder* holder = occupant ? occupant->AsPropertyHolder() : nullptr;
    if (!host || !holder || !cSCPropertyHelp::GetPropertyValue(holder, kPropQueryUi, instance)) return false;
    return platform::AskPlayer([host, instance, kept = cRZAutoRefCount<cISC4Occupant>(occupant)] {
        cISC4Occupant* occupant = kept.get();
        cIGZWin* dialog = host->CreateWindowFromScript(instance, nullptr, kQueryDialogId);
        if (!dialog) return false;
        // i386 0x00218ed0: while the dialog is open the view's rings show the building's categories (police, fire, health,
        // education), redrawn every 330 ms; afterwards the categories the view had come back.
        IQueryView* view = host->QueryView();
        const std::uint32_t previous = view ? view->CoverageCategories() : 0;
        const std::uint32_t categories = view ? view->CoverageCategoriesForOccupant(occupant) : 0;
        cRZCallbackTimer ringTimer;
        if (categories != 0) {
            view->SetCoverageCategories(categories);
            view->RecalcCoverage();
            ringTimer.SetCallbackFunction(&cSC4ViewInputControlQuery::CoverageRingCallback, nullptr);
            ringTimer.StartPeriodic(0x14a, nullptr);
        }
        const bool result = RunQueryDialog(dialog, occupant, &cSC4ViewInputControlQuery::EnumFuncUpdateValue, occupant, nullptr,
                                           {{&cSC4ViewInputControlQuery::EnumFuncSetValue, occupant}},
                                           &cSC4ViewInputControlQuery::EnumFuncGetValue, occupant);
        if (categories != 0) {
            view->SetCoverageCategories(previous);
            view->RecalcCoverage();
            ringTimer.Stop();
        }
        return result;
    });
}

// i386 0x00219306: the dialog of a landfill (11), seaport (12) or airport (14) zone cell.
bool cSC4ViewInputControlQuery::DoZoneBasedQueryDialog(std::uint32_t zoneType, std::uint32_t cellX, std::uint32_t cellZ) {
    IQueryHost* host = QueryHost();
    if (!host) return false;
    std::uint32_t instance = zoneType;
    if (zoneType == 0xc) {
        instance = 0x4a562da5;
    } else if (zoneType == 0xe) {
        if (IViewInputHost* base = ViewInputHost()) base->PlaySound(1, 0x2a62c927);
        instance = 0xaa561f93;
    } else if (zoneType == 0xb) {
        instance = 0x6a561b3a;
    }
    return platform::AskPlayer([host, instance, cellX, cellZ] {
        cIGZWin* dialog = host->CreateWindowFromScript(instance, nullptr, kQueryDialogId);
        if (!dialog) return false;
        tCellInfo info;
        info.x = static_cast<std::int32_t>(cellX);
        info.z = static_cast<std::int32_t>(cellZ);
        info.idOffset = 0x200;
        info.connectionType = 0;
        return RunQueryDialog(dialog, nullptr, &cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue, &info, nullptr,
                              {{&cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue, &info}},
                              &cSC4ViewInputControlQuery::EnumFuncNeighborDialogGetValue, &info);
    });
}

// i386 0x00219668: a network piece on the city edge that connects to a neighbor: one or two connections of the piece's
// connection type around its cell, in the dialog for that type (one or two connections).
bool cSC4ViewInputControlQuery::DoNeighborConnectionQueryDialog(cISC4Occupant* occupant) {
    IQueryHost* host = QueryHost();
    IQueryCity* city = host ? host->City() : nullptr;
    IQueryNeighborsSim* neighbors = host ? host->NeighborsSim() : nullptr;
    if (!occupant || !city || !neighbors) return false;
    float position[3] = {0.0f, 0.0f, 0.0f};
    occupant->GetPosition(position);
    int cellX = 0, cellZ = 0;
    city->PositionToCell(position[0], position[2], cellX, cellZ);
    // The original reads one cell count (city vslot 0x174) for both edges.
    const int last = city->CellCountX() - 1;
    if (cellX != 0 && cellX != last && cellZ != 0 && cellZ != last) return false;

    std::uint32_t connectionType = 0;
    if (IQueryNetworkOccupant* network = host->NetworkOccupant(occupant)) {
        std::uint32_t t = network->IsOfType(6) ? 8 : (network->IsOfType(0) ? 2 : 10);
        if (network->IsOfType(0xc)) t = 0xc;
        if (network->IsOfType(2)) t = 3;
        if (network->IsOfType(7)) t = 6;
        if (network->IsOfType(8)) t = 7;
        if (network->IsOfType(9)) t = 0xb;
        if (network->IsOfType(1)) t = 1;
        if (network->IsOfType(4)) t = 5;
        connectionType = t;
        network->Release();
    } else {
        void* raw = nullptr;
        if (occupant->QueryInterface(0xa8c86142, &raw) && raw) {
            static_cast<cIGZUnknown*>(raw)->Release();
            connectionType = 4;
        }
    }
    static constexpr int kXOffsets[4] = {-1, 0, 1, 0};   // _XOffsets.288346
    static constexpr int kZOffsets[4] = {0, -1, 0, 1};   // _ZOffsets.288347
    std::vector<tCellInfo> cells;
    for (int i = 0; i < 4; ++i) {
        const int x = cellX + kXOffsets[i], z = cellZ + kZOffsets[i];
        if (!neighbors->IsValidConnectionCell(x, z) || !neighbors->FindConnection(connectionType, x, z)) continue;
        tCellInfo info;
        info.x = x;
        info.z = z;
        info.idOffset = static_cast<std::int32_t>(cells.size()) << 9;
        info.connectionType = static_cast<std::int32_t>(connectionType);
        cells.push_back(info);
    }
    if (cells.empty() || cells.size() > 2) return false;
    const bool one = cells.size() == 1;
    std::uint32_t instance = 0;
    switch (connectionType) {
    case 1: case 6: case 7: case 0xb: instance = one ? 0xea566a49u : 0x4a5e7ed3u; break;
    case 2: case 3: case 8: case 10: case 0xc: instance = one ? 0xca566f94u : 0xaa5e14ccu; break;
    case 4: instance = one ? 0x4a566c14u : 0x8a5e7bd2u; break;
    case 5: instance = one ? 0x4a566d6eu : 0x2a5e7490u; break;
    default: break;   // the original leaves the instance unset here
    }
    return platform::AskPlayer([host, instance, cells]() mutable {
        cIGZWin* dialog = host->CreateWindowFromScript(instance, nullptr, kQueryDialogId);
        if (!dialog) return false;
        std::vector<std::pair<cIGZWin::EnumChildFn, void*>> fills;
        for (tCellInfo& info : cells) fills.push_back({&cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue, &info});
        // The original writes no get pass for this dialog.
        return RunQueryDialog(dialog, nullptr, &cSC4ViewInputControlQuery::EnumFuncNeighborDialogSetValue, &cells[0],
                              cells.size() > 1 ? &cells[1] : nullptr, fills, nullptr, nullptr);
    });
}

// ---- cSC4QueryDialogWinProc ------------------------------------------------------------------------------------------------

cSC4QueryDialogWinProc::cSC4QueryDialogWinProc(cIGZWin* dialog) : dialog_(dialog) {   // i386 0x00218e3c
    if (dialog_) dialog_->AddRef();
}

cSC4QueryDialogWinProc::~cSC4QueryDialogWinProc() {
    if (dialog_) dialog_->Release();
    if (occupant_) occupant_->Release();
}

bool cSC4QueryDialogWinProc::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == gz::kGZIID_cIGZWinProc || iid == 1) {
        *out = static_cast<gz::cIGZWinProc*>(this);
        AddRef();
        return true;
    }
    return false;
}

std::uint32_t cSC4QueryDialogWinProc::Release() {
    if (refs_ > 1) return --refs_;
    delete this;
    return 0;
}

bool cSC4QueryDialogWinProc::SetOccupant(cISC4Occupant* occupant) {
    if (occupant_) {
        occupant_->Release();
        occupant_ = nullptr;
    }
    if (occupant) {
        occupant_ = occupant;
        occupant->AddRef();
    }
    return occupant != nullptr;
}

void cSC4QueryDialogWinProc::EndDialog(std::uint32_t result) {
    IQueryHost* host = QueryHost();
    if (host && dialog_) host->EndModalDialog(dialog_, result);
    if (dialog_) {
        dialog_->Release();
        dialog_ = nullptr;
    }
    if (occupant_) {
        occupant_->Release();
        occupant_ = nullptr;
    }
}

bool cSC4QueryDialogWinProc::DoWinMsg(cIGZWin* window, std::uint32_t type, std::uint64_t p1, std::uint64_t p2, std::uint64_t) {
    if (!dialog_ || window != dialog_ || type != 3) return false;
    const std::uint32_t message = static_cast<std::uint32_t>(p1);
    const std::uint32_t id = static_cast<std::uint32_t>(p2);
    if (message == 0x287259f6) {   // a button: OK (0) / Cancel (1)
        if (id < 2) {
            EndDialog(id);
            return true;
        }
        return false;
    }
    if (message != 0x887113a4) return false;   // a slider moved
    void* raw = nullptr;
    if (!window->GetChildAsRecursive(id, gz::kGZIID_cIGZWinSlider, &raw) || !raw) return false;
    auto* slider = static_cast<gz::cIGZWinSlider*>(raw);
    const int value = slider->GetValue();
    cIGZWin* sliderWin = slider->AsIGZWin();
    slider->Release();
    cIGZVariant* variant = nullptr;
    double amount = 0.0;
    if (sliderWin->GetParam(0x2aa6e8ad, &variant) && variant) {   // GetParam answers a counted reference
        amount = static_cast<double>(variant->GetValSint64());
        variant->Release();
    }
    cSC4ViewInputControlQuery::SetStaticControlSimoleons(window, id + 0x100,
                                                         static_cast<std::int64_t>(amount * (static_cast<double>(value) / 100.0)));
    variant = nullptr;
    if (sliderWin->GetParam(0x6a8cc9d6, &variant) && variant) {
        auto callback = reinterpret_cast<cSC4ViewInputControlQuery::tSetOrGetFn>(variant->GetValVoidPtr());
        variant->Release();
        if (callback && occupant_) callback(window, sliderWin->GetID(), false, occupant_);
    }
    variant = nullptr;
    if (sliderWin->GetParam(0x0ab3f6db, &variant) && variant) {   // the rows that follow the slider
        std::uint32_t size = variant->GetCount();   // bytes
        std::vector<std::uint32_t> ids(size / sizeof(std::uint32_t));
        size = static_cast<std::uint32_t>(ids.size() * sizeof(std::uint32_t));
        if (!ids.empty()) variant->GetValVoid(ids.data(), size);
        variant->Release();
        for (std::uint32_t row : ids) {
            const std::uint32_t index = row & 0xfff;
            if ((row & 0x1000) == 0 || index > 0x7e || !occupant_) continue;
            if (cSC4ViewInputControlQuery::tSetOrGetFn fn = cSC4ViewInputControlQuery::kRowFunctions[index]) fn(window, row, true, occupant_);
        }
    }
    return false;
}
// ---------------------------------------------------------------------------------------------------
// The route query (Mac i386 0x0020c982..0x0020f5be; OpenSC4 city-tools-input.md §8.15)
// ---------------------------------------------------------------------------------------------------

namespace {
// Retrofit()::kTravelTypeInfo, i386 0x00ab95e0 (0x14 bytes per travel type): the route colour, the base of its opacity, the height
// the route floats over the ground (also the path's priority), the network types it uses, and an index.
struct RouteTravelType {
    std::uint32_t color;
    float alphaBase;
    float height;
    std::uint32_t networks;
    std::uint32_t index;
};
constexpr RouteTravelType kRouteTravelTypes[9] = {
    {0xffff00d2u, 0.25f, 0.0f, 0x1c4d, 2}, {0xff0cd21au, 0.25f, 3.0f, 0x1c4d, 1}, {0xff232bd8u, 0.25f, 6.0f, 0x1c4d, 1},
    {0xfff6821au, 0.25f, 6.0f, 0x0102, 3}, {0xff1ef5f0u, 0.25f, 0.0f, 0x1c4d, 1}, {0xff233366u, 0.25f, 3.0f, 0x0102, 3},
    {0xffd8cd23u, 0.25f, 6.0f, 0x0080, 4}, {0xffd8cd23u, 0.25f, 6.0f, 0x0300, 6}, {0xff5d82b9u, 0.25f, 6.0f, 0x0300, 7}};
constexpr int kSubwayTravelType = 6;
constexpr std::uint32_t kFerryRouteColor = 0x00a800ffu;   // MakeRoutePath's crossing segment
constexpr float kFerryAboveSea = 0.2f;                     // i386 0x00a70ef0 (double)
// the route's opacity: 1 - (1 - base)^(trips + 1), scaled to a byte in the colour's top 8 bits
std::uint32_t RouteColor(std::uint32_t rgb, float alphaBase, std::uint32_t trips) {
    const double alpha = (1.0 - std::pow(static_cast<double>(1.0f - alphaBase), static_cast<double>(static_cast<float>(trips) + 1.0f))) * 255.0;
    return (rgb & 0xffffffu) | (static_cast<std::uint32_t>(static_cast<int>(alpha)) << 24);
}
}  // namespace

// i386 0x0020f5be: the old path view leaves the renderer; a building shows the routes over its lot, a network piece over its cell.
void cSC4ViewInputControlQuery::GetOccupantPaths() {
    IQueryHost* host = QueryHost();
    if (pathView_) {
        if (host && host->Renderer()) host->Renderer()->RemoveLayer(pathView_);   // renderer vslot 0x84
        pathView_->ShutdownView();
        pathView_->Release();
        pathView_ = nullptr;
    }
    IQueryRoutes* routes = host ? host->Routes() : nullptr;
    QueryRouteOccupant what;
    const bool described = routes && occupant_ && routes->Describe(occupant_, what);
    if (std::getenv("SC4_ROUTEDEBUG"))
        std::fprintf(stderr, "route query: click, occupant %p type %08x -> kind %d\n", static_cast<void*>(occupant_), occupant_ ? occupant_->GetType() : 0u,
                     described ? what.kind : -1);
    if (!described) return;
    if (what.kind == 1) GetBuildingOccupantPaths();
    else if (what.kind == 2) GetNetworkOccupantPaths();
}

// i386 0x0020e9a4: the lot's rect (the parent lot's for a lot part); mode 1, or 3 for a building occupant of kind 0x1003.
bool cSC4ViewInputControlQuery::GetBuildingOccupantPaths() {
    IQueryRoutes* routes = QueryHost() ? QueryHost()->Routes() : nullptr;
    QueryRouteOccupant what;
    if (!routes || !routes->Describe(occupant_, what) || what.kind != 1) return false;
    cityCellRect_ = SC4CellRect{what.rect[0], what.rect[1], what.rect[2], what.rect[3]};
    routeMode_ = what.bigBuilding ? 3 : 1;
    ShowAllRoutesThatIntersectCityRect(cityCellRect_);
    return true;
}

// i386 0x0020f3e6: the piece's cell, grown by one cell toward every side any of its network types leaves by (edge value 4: the
// side another piece of a two-cell-wide network continues on); mode 2 for a subway piece, else 1.
bool cSC4ViewInputControlQuery::GetNetworkOccupantPaths() {
    IQueryRoutes* routes = QueryHost() ? QueryHost()->Routes() : nullptr;
    QueryRouteOccupant what;
    if (!routes || !routes->Describe(occupant_, what) || what.kind != 2) return false;
    const int x = what.rect[0], z = what.rect[1];
    cityCellRect_ = SC4CellRect{x, z, x, z};
    for (std::uint32_t type = 0; type < 13; ++type) {
        std::uint32_t edges = what.edges[type];
        for (int side = 0; side < 4; ++side, edges >>= 8) {
            if ((edges & 4) == 0) continue;
            switch (side) {
                case 0: cityCellRect_ = SC4CellRect{x - 1, z, x, z}; break;
                case 1: cityCellRect_ = SC4CellRect{x, z - 1, x, z}; break;
                case 2: cityCellRect_ = SC4CellRect{x, z, x + 1, z}; break;
                default: cityCellRect_ = SC4CellRect{x, z, x, z + 1}; break;
            }
        }
    }
    routeMode_ = what.subway ? 2 : 1;
    ShowAllRoutesThatIntersectCityRect(cityCellRect_);
    return true;
}

// i386 0x0020c982: the trip's source cell in the rect, or the first route cell in it (mode 1 skips the subway cells, mode 2 looks at
// the subway cells only). An unreversed trip that is not one-way (flag 1) is read backward when `reverse`.
bool cSC4ViewInputControlQuery::DoesRouteCrossCell(const cSC4TripData& trip, const SC4CellRect& rect, bool reverse) {
    const auto inside = [&](int x, int z) { return rect.x0 <= x && rect.z0 <= z && x <= rect.x1 && z <= rect.z1; };
    if (inside(trip.sourceX, trip.sourceZ)) return true;
    cSC4CompressedRouteReader reader;
    reader.SetData((trip.flags & 1) == 0 && reverse ? &trip.routeReversed : &trip.route);
    CompressedRouteCell cell;
    while (reader.GetNext(cell)) {
        if (routeMode_ == 1 && cell.type == kSubwayTravelType) continue;
        if (routeMode_ == 2 && cell.type != kSubwayTravelType) continue;
        if (inside(cell.x, cell.z)) return true;
    }
    return false;
}

// i386 0x0020cac2: a bit per travel type the route uses.
std::uint32_t cSC4ViewInputControlQuery::GetRouteTravelTypes(const cSC4TripData& trip, bool reverse) {
    cSC4CompressedRouteReader reader;
    reader.SetData((trip.flags & 1) == 0 && reverse ? &trip.routeReversed : &trip.route);
    std::uint32_t types = 0;
    CompressedRouteCell cell;
    while (reader.GetNext(cell)) types |= 1u << (cell.type & 31);
    return types;
}

// i386 0x0020cb24 (PC 0x004c5e20). One route as paths: a path per stretch of one travel type the legend shows, coloured by that type
// with the opacity of the trip count, raised by the type's height, the arrowhead at the trip's destination end; a ferry or
// off-map crossing between two cells is its own path along the ferry route just over the sea. The route starts at the source's
// centre.
//   Inside a cell the path runs between the entry and exit points of the lane path the cell's piece has for the travel type
//   (GetBestPath(type, entry, exit, the last point); a side of 0xff takes the path's midpoint), with a corner point on a turn
//   (half the midpoint, a quarter each end). A cell without such a piece gets its centre.
void cSC4ViewInputControlQuery::MakeRoutePath(const cSC4TripData& trip, const float* position, bool reverse, std::uint32_t mask) {
    IQueryRoutes* routes = QueryHost() ? QueryHost()->Routes() : nullptr;
    IQueryCity* city = QueryHost() ? QueryHost()->City() : nullptr;
    if (!routes || !city || !pathView_) return;
    const int cellsX = city->CellCountX(), cellsZ = city->CellCountZ();
    const bool backward = (trip.flags & 1) == 0 && reverse;
    const std::uint32_t flags = backward ? 1u : 2u;
    cSC4CompressedRouteReader reader;
    reader.SetData(backward ? &trip.routeReversed : &trip.route);
    float start[3] = {position[0], routes->Altitude(position[0], position[2]), position[2]};
    cS3DVector3 near{start[0], start[1], start[2]};   // GetBestPath's reference point: the last point drawn
    int previousType = 9;              // none yet
    bool drawing = false;
    int previousX = trip.sourceX, previousZ = trip.sourceZ;
    CompressedRouteCell cell;
    while (reader.GetNext(cell)) {
        // a ferry or off-map crossing into this cell: its own path along the ferry route, every other cell
        if (cell.crossing && previousX >= 0) {
            if (const std::vector<std::uint8_t>* ferry = routes->FerryRoute(previousX, previousZ, cell.x, cell.z)) {
                pathView_->NewPath(RouteColor(kFerryRouteColor, 0.25f, trip.count), 0.2f, 0);
                cSC4CompressedRouteReader ferryReader;
                ferryReader.SetData(ferry);
                CompressedRouteCell step;
                bool take = true;
                float point[3] = {0.0f, routes->SeaLevel() + kFerryAboveSea, 0.0f};
                while (ferryReader.GetNext(step)) {
                    if (take) {
                        routes->CellCenter(step.x, step.z, point[0], point[2]);
                        pathView_->AddPathVertex(point);
                    }
                    take = !take;
                }
                if (take) pathView_->AddPathVertex(point);
                drawing = false;
                previousType = 10;
            }
        }
        previousX = cell.x;
        previousZ = cell.z;
        if (cell.x < 0 || cell.z < 0 || cell.x > cellsX - 1 || cell.z > cellsZ - 1) continue;   // off the map
        const int type = cell.type < 9 ? cell.type : 0;
        const RouteTravelType& info = kRouteTravelTypes[type];
        float center[3] = {};
        routes->CellCenter(cell.x, cell.z, center[0], center[2]);
        center[1] = routes->Altitude(center[0], center[2]) + info.height;
        if ((mask & (1u << type)) == 0) {   // a travel type the legend hides: the route has a gap here
            drawing = false;
            previousType = type;
            continue;
        }
        // the cell's lane path for this travel type (entry -> exit, read backward on a reversed trip)
        const cISC4PathInfo* lanes = routes->CellLanes(cell.x, cell.z, info.networks);
        const std::uint8_t entry = backward ? cell.exitSide : cell.entrySide;
        const std::uint8_t exit = backward ? cell.entrySide : cell.exitSide;
        const tPath* lane = lanes ? lanes->GetBestPath(info.index, entry, exit, near, nullptr, nullptr) : nullptr;
        const bool starting = type != previousType || !drawing;
        if (starting) {
            pathView_->NewPath(RouteColor(info.color, info.alphaBase, trip.count), info.height, flags);
            if (previousType == 9) {   // the first stretch leaves the source's centre
                const float from[3] = {start[0], start[1] + info.height, start[2]};
                pathView_->AddPathVertex(from);
            }
            drawing = true;
        }
        if (lane && !lane->points.empty()) {
            cS3DVector3 in, out;
            if (cell.entrySide == 0xff) lanes->GetPathMidpoint(&lane->points, in);
            else in = backward ? lane->points.back() : lane->points.front();
            if (cell.exitSide == 0xff) lanes->GetPathMidpoint(&lane->points, out);
            else out = backward ? lane->points.front() : lane->points.back();
            in.y += info.height;
            out.y += info.height;
            if (starting) pathView_->AddPathVertex(&in.x);
            if (cell.entrySide != 0xff && cell.exitSide != 0xff && cell.exitSide != ((cell.entrySide + 2) & 3)) {
                cS3DVector3 mid;
                lanes->GetPathMidpoint(&lane->points, mid);
                const float corner[3] = {mid.x * 0.5f + (in.x + out.x) * 0.25f, (mid.y + info.height) * 0.5f + (in.y + out.y) * 0.25f,
                                         mid.z * 0.5f + (in.z + out.z) * 0.25f};
                pathView_->AddPathVertex(corner);
            }
            pathView_->AddPathVertex(&out.x);
            near = out;
        } else {
            pathView_->AddPathVertex(center);
            near = cS3DVector3{center[0], center[1], center[2]};
        }
        previousType = type;
    }
}

// i386 0x0020e00e (PC 0x004ca460). A fresh path view (thickness by zoom), the legend's toggles (reverse trips; a bit per travel type
// shown), then every trip of every lot and every neighbour connection that is live (flag 8, not a placeholder) and either starts in
// the rect or crosses it, drawn from its source's centre.
void cSC4ViewInputControlQuery::ShowAllRoutesThatIntersectCityRect(const SC4CellRect& rect) {
    IQueryHost* host = QueryHost();
    IQueryRoutes* routes = host ? host->Routes() : nullptr;
    if (!routes) return;
    static constexpr float kThicknessByZoom[6] = {2.0f, 2.0f, 2.0f, 2.0f, 1.4f, 1.2f};
    if (!pathView_) {
        pathView_ = host->CreatePathView();
        if (!pathView_) return;
        if (host->Renderer()) host->Renderer()->AddLayer(pathView_);             // renderer vslot 0x80 (5, 1000)
    }
    const int zoom = routes->Zoom();
    pathView_->SetThickness(kThicknessByZoom[zoom >= 0 && zoom < 6 ? zoom : 0]);
    // the legend child 0x0bb0f5e7 (i386 +0x48, the shown one) holds the toggles
    const std::uint32_t noted = legendOn_;
    const bool reverse = LegendToggled(0, noted);
    std::uint32_t mask = 0xffffffffu;
    for (std::size_t i = 1; i < std::size(kLegendToggles); ++i) {
        const bool on = LegendToggled(i, noted);
        if (!on) mask &= ~kLegendToggles[i].second;
        if (std::getenv("SC4_ROUTEDEBUG")) std::fprintf(stderr, "route query: toggle %08x %s\n", kLegendToggles[i].first, on ? "on" : "off");
    }
    std::vector<QueryRouteSource> lots, neighbors;
    routes->Sources(lots, neighbors);
    int drawn = 0;
    for (const std::vector<QueryRouteSource>* group : {&lots, &neighbors}) {
        for (const QueryRouteSource& source : *group) {
            if (!source.trips) continue;
            const bool overlaps = source.rect[0] <= rect.x1 && rect.x0 <= source.rect[2] && source.rect[1] <= rect.z1 && rect.z0 <= source.rect[3];
            float a[2], b[2];
            routes->CellCenter(source.rect[0], source.rect[1], a[0], a[1]);
            routes->CellCenter(source.rect[2], source.rect[3], b[0], b[1]);
            float center[3] = {(a[0] + b[0]) * 0.5f, 0.0f, (a[1] + b[1]) * 0.5f};
            center[1] = routes->Altitude(center[0], center[2]);
            for (const cSC4TripData& trip : *source.trips) {
                if ((trip.flags & 8) == 0 || (trip.flags & 2) != 0) continue;
                if (!overlaps && !DoesRouteCrossCell(trip, rect, reverse)) continue;
                MakeRoutePath(trip, center, reverse, mask);
                ++drawn;
            }
        }
    }
    if (std::getenv("SC4_ROUTEDEBUG"))
        std::fprintf(stderr, "route query: rect %d,%d..%d,%d mode %u reverse %d mask %08x: %d routes from %zu lots\n", rect.x0, rect.z0, rect.x1,
                     rect.z1, routeMode_, reverse ? 1 : 0, mask, drawn, lots.size());
}
// ---- the detailed debug dump (Query.txt) -----------------------------------------------------------------------------------

// The stream the dump writes to while WriteDetailedDebugInfo runs (the original's global gpQueryOutputStream); null otherwise.
cRZOFStream* gpQueryOutputStream = nullptr;

// i386 0x00206c70 QueryDebugOutput(format, ...): one formatted piece (at most 510 characters) into the open dump.
void QueryDebugOutput(const char* format, ...) {
    char buffer[0x200];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, 0x1ff, format, args);
    va_end(args);
    buffer[0x1ff] = '\0';
    if (gpQueryOutputStream) gpQueryOutputStream->SetRZCharStr(buffer);   // stream vslot 0x38
}

namespace {
// i386 0x0020a5f2 WriteConnectionInfo(type, x, z): " -> CITY " after an edge that leads off the map into a neighbor connection.
void WriteConnectionInfo(std::uint32_t connectionType, int x, int z) {
    IQueryHost* host = QueryHost();
    IQueryNeighborsSim* neighbors = host ? host->NeighborsSim() : nullptr;
    if (!neighbors || !neighbors->IsValidConnectionCell(x, z)) return;   // cSC4NeighborsSimulator::IsValidConnectionCell(x, z, null)
    if (!neighbors->FindConnection(connectionType, x, z)) return;        // vslot 0x2c
    cRZString name("SimNation");
    if (IQueryNeighborCity* city = neighbors->FindCityOnOtherSide(x, z)) {   // vslot 0x30
        city->GetCityName(name);                                           // regional city vslot 0x84
        city->Release();
    }
    QueryDebugOutput("-> %s ", name.ToChar());
}

// i386 0x002100ee OutcomeString(outcome, out): cISC4TractDeveloper::Outcome as text (the jump table at 0x00848160).
void OutcomeString(int outcome, cRZString& out) {
    static const char* const kNames[28] = {
        "unknown failure", "nothing to reoccupy", "monopoly piece", "no lot", "lot not ready", "no lot configuration",
        "wrong zone", "wrong purpose", "wrong wealth", "wrong style", "too steep", "no building big enough", "stage too small",
        "all buildings too big", "stage too big", "resident has different purpose", "resident has different wealth",
        "not bigger than existing stage", "historical", "just built recently", "not enough construction resources",
        "poor roads", "wrong land value", "no fire coverage", "no park", "no water", "no power", "success"};
    if (static_cast<unsigned>(outcome) > 0x1b) return;   // anything else leaves the string as it was
    out = cRZString(kNames[outcome]);
}

// the developer types' short names (WriteBuildInfo's switch)
const char* DeveloperTypeName(std::int32_t type) {
    switch (type) {
        case 0x1010: return "R$";
        case 0x1020: return "R$$";
        case 0x1030: return "R$$$";
        case 0x3110: return "Cs$";
        case 0x3120: return "Cs$$";
        case 0x3130: return "Cs$$$";
        case 0x3320: return "Co$$";
        case 0x3330: return "Co$$$";
        case 0x4100: return "Ir";
        case 0x4200: return "Id";
        case 0x4300: return "Im";
        case 0x4400: return "Ih";
        default: return nullptr;
    }
}

// the response curve's answer as the original takes it (GetOutputValue, then a truncating float -> int conversion)
int CurveEffect(const cSC4ResponseCurve* curve, float input) { return static_cast<int>(curve->GetOutputValue(input)); }
}  // namespace

// i386 0x0020b61e: one developer type's desirability at a cell, term by term as the growth developer sums them (base value, then
// each curve over its map's value), the growth lock, and the tract's population, capacities and desirability from the last cycle.
void cSC4ViewInputControlQuery::WriteDesirabilityEquation(int x, int z, std::uint32_t developerType) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    if (!debug) return;
    // SL::spBuildingDevelopmentSim 0x84 GetDeveloper(type): the original reads the developer unguarded
    IQueryDebugReadouts::DesirabilityTerms terms;
    if (!debug->DeveloperDesirabilityTerms(developerType, terms)) return;
    const int tractX = x >> (terms.tractShift & 0x1f), tractZ = z >> (terms.tractShift & 0x1f);
    int total = terms.baseValue;
    QueryDebugOutput("|   desirability = base value: %d\n", terms.baseValue);
    if (!terms.landValue) {
        QueryDebugOutput("|   + land value effect (disabled)\n");
    } else {
        // the intrinsic map (0x1c) when the developer uses it, else the total map (0x20)
        const std::uint8_t value = terms.useIntrinsicLandValue ? debug->IntrinsicLandValue(x, z) : debug->TotalLandValueMapValue(x, z);
        const int effect = CurveEffect(terms.landValue, static_cast<float>(value));
        QueryDebugOutput("|   + land value effect, f(value: %d): %d\n", value, effect);
        total += effect;
    }
    if (!terms.slope) {
        QueryDebugOutput("|   + slope effect (disabled)\n");
    } else {
        const float value = debug->SlopeMapValue(x, z);
        const int effect = CurveEffect(terms.slope, value);
        QueryDebugOutput("|   + slope effect, f(value: %.1f): %d\n", static_cast<double>(value), effect);
        total += effect;
    }
    static const char* const kResidentialLines[3][2] = {
        {"|   + R$ proximity effect (disabled)\n", "|   + R$ proximity effect, f(%d): %d\n"},
        {"|   + R$$ proximity effect (disabled)\n", "|   + R$$ proximity effect, f(%d): %d\n"},
        {"|   + R$$$ proximity effect (disabled)\n", "|   + R$$$ proximity effect, f(%d): %d\n"}};
    for (int wealth = 1; wealth <= 3; ++wealth) {   // SL::spResidentialSim 0x14 GetProximityMap(wealth)
        const cSC4ResponseCurve* curve = terms.residential[wealth - 1];
        if (!curve) {
            QueryDebugOutput("%s", kResidentialLines[wealth - 1][0]);
            continue;
        }
        const std::uint8_t value = debug->ResidentialProximityValue(wealth, x, z);
        const int effect = CurveEffect(curve, static_cast<float>(value));
        QueryDebugOutput(kResidentialLines[wealth - 1][1], value, effect);
        total += effect;
    }
    static const char* const kCommercialLines[2][2] = {
        {"|   + Co$$ proximity effect (disabled)\n", "|   + Co$$ proximity effect, f(%d): %d\n"},
        {"|   + Co$$$ proximity effect (disabled)\n", "|   + Co$$$ proximity effect, f(%d): %d\n"}};
    static const std::uint32_t kCommercialTypes[2] = {0x3320, 0x3330};
    for (int i = 0; i < 2; ++i) {   // SL::spCommercialSim 0x14 GetProximityMap(developer type)
        if (!terms.commercial[i]) {
            QueryDebugOutput("%s", kCommercialLines[i][0]);
            continue;
        }
        const std::uint8_t value = debug->CommercialProximityValue(kCommercialTypes[i], x, z);
        const int effect = CurveEffect(terms.commercial[i], static_cast<float>(value));
        QueryDebugOutput(kCommercialLines[i][1], value, effect);
        total += effect;
    }
    if (!terms.park) {
        QueryDebugOutput("|   + park effect (disabled)\n");
    } else {
        const int value = debug->ParkEffectValue(x, z);   // SL::spAuraSim 0x38 GetParkMap
        const int effect = CurveEffect(terms.park, static_cast<float>(value));
        QueryDebugOutput("|   + park effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    static const char* const pollutionNames[4] = {"Air", "Water", "Garbage", "Radiation"};   // the function's static table
    for (int i = 0; i < 4; ++i) {   // SL::spPollutionSim 0x14 GetPollutionGrid(i)
        if (!terms.pollution[i]) {
            QueryDebugOutput("|   + %s pollution effect (disabled)\n", pollutionNames[i]);
            continue;
        }
        const std::uint16_t value = host->PollutionMapValue(i, x, z);
        const int effect = CurveEffect(terms.pollution[i], static_cast<float>(value));
        QueryDebugOutput("|   + %s pollution effect, f(%d): %d\n", pollutionNames[i], value, effect);
        total += effect;
    }
    if (!terms.school) {
        QueryDebugOutput("|   + school effect (disabled)\n");
    } else {
        const float value = host->SchoolGradeValue(x, z);   // SL::spResidentialSim 0x9c GetSchoolAverageGradeMap
        const int effect = CurveEffect(terms.school, value);
        QueryDebugOutput("|   + school effect, f(%.1f): %d\n", static_cast<double>(value), effect);
        total += effect;
    }
    if (!terms.hospital) {
        QueryDebugOutput("|   + hospital effect (disabled)\n");
    } else {
        const float value = host->HospitalGradeValue(x, z);   // 0xa0 GetHospitalAverageGradeMap
        const int effect = CurveEffect(terms.hospital, value);
        QueryDebugOutput("|   + hospital effect, f(%.1f): %d\n", static_cast<double>(value), effect);
        total += effect;
    }
    if (!terms.crime) {
        QueryDebugOutput("|   + crime effect (disabled)\n");
    } else {
        const std::uint8_t value = host->CrimeValue(x, z);   // SL::spCrimeSim 0x14 GetCrimeGrid
        const int effect = CurveEffect(terms.crime, static_cast<float>(value));
        QueryDebugOutput("|   + crime effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    if (!terms.traffic) {
        QueryDebugOutput("|   + traffic effect (disabled)\n");
    } else {
        const std::uint8_t value = host->TrafficValue(x, z);   // SL::spTrafficSim 0x24 GetCommercialTrafficMap
        const int effect = CurveEffect(terms.traffic, static_cast<float>(value));
        QueryDebugOutput("|   + traffic effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    if (!terms.tripLength) {
        QueryDebugOutput("|   + trip length effect (disabled)\n");
    } else {
        // SL::spTrafficSim 0x34 GetTripLengthMap: 0 (no trip measured) counts as the longest, 255
        const std::uint8_t measured = host->TripLengthValue(x, z);
        const unsigned value = measured == 0 ? 0xffu : measured;
        const int effect = CurveEffect(terms.tripLength, measured == 0 ? 255.0f : static_cast<float>(measured));
        QueryDebugOutput("|   + trip length effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    if (!terms.landmark) {
        QueryDebugOutput("|   + landmark effect (disabled)\n");
    } else {
        const int value = debug->LandmarkEffectValue(x, z);   // SL::spAuraSim 0x3c GetLandmarkMap
        const int effect = CurveEffect(terms.landmark, static_cast<float>(value));
        QueryDebugOutput("|   + landmark effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    if (!terms.transient) {
        QueryDebugOutput("|   + Transient effect (disabled)\n");
    } else {
        const std::uint8_t value = debug->TransientEffectValue(x, z);   // SL::spAuraSim 0x34 GetTransientAuraGrid
        const int effect = CurveEffect(terms.transient, static_cast<float>(value));
        QueryDebugOutput("|   + transient effect, f(%d): %d\n", value, effect);
        total += effect;
    }
    if (const int points = debug->EmptyBuildingPoints(x, z)) {   // port (mod "realistic")
        QueryDebugOutput("|   + abandoned buildings nearby: %d\n", points);
        total += points;
    }
    QueryDebugOutput("|   = %d\n", total);
    std::int16_t population = 0, desirability = 0;
    std::uint16_t capacity = 0, maxCapacity = 0;
    debug->DeveloperTractValues(developerType, tractX, tractZ, population, capacity, maxCapacity, desirability);
    // the growth lock: the profile {developer, tract, stage 1..8} the table knows last, locked while fewer days than the lock
    // duration have passed since
    std::uint32_t lockDay = 0;
    for (int stage = 1; stage < 9; ++stage)
        if (const std::uint32_t day = debug->GrowthLockDay(developerType, tractX, tractZ, static_cast<std::uint8_t>(stage))) lockDay = day;
    if (lockDay != 0 && debug->SimDayNumber() - lockDay < debug->GrowthLockdownDays()) {
        const std::string date = cRZDate::FromJulianDay(lockDay).DateString(0);
        QueryDebugOutput("|   \n");
        QueryDebugOutput("|   Growth was locked down on %s for %d days\n", date.c_str(), static_cast<int>(debug->GrowthLockdownDays()));
    }
    QueryDebugOutput("|   \n");
    QueryDebugOutput("| As calculated last cycle for tract (%d, %d)\n", tractX, tractZ);
    QueryDebugOutput("|   Population:        %d\n", static_cast<int>(population));
    QueryDebugOutput("|   Existing capacity: %d\n", static_cast<int>(capacity));
    QueryDebugOutput("|   Maximum capacity:  %d\n", static_cast<int>(maxCapacity));
    QueryDebugOutput("|   Desirability:      %d\n", static_cast<int>(desirability));
}

// i386 0x002106ac: the growth pass's outcome counters, one row per outcome, one column per stage of the pass.
void cSC4ViewInputControlQuery::WriteOutcomeStats(const TractGrowthAttemptRecord* record) {
    const cRZString prefix("|   ");
    QueryDebugOutput("%s\n", prefix.ToChar());
    QueryDebugOutput("%s%33s _Grow_ _TOA__ _LPLC_ _LCLE_ _LCLA_ _LCLS_ _Bld__ _ILCS_ _ILS__ _IAL__ __PB__ _ILCC_ _IBC__\n", prefix.ToChar(), "");
    for (int outcome = 0; outcome < 0x1c; ++outcome) {
        cRZString name;
        OutcomeString(outcome, name);
        QueryDebugOutput("%s%33s ", prefix.ToChar(), name.ToChar());
        for (std::size_t bucket = 0; bucket < 0xd; ++bucket) {
            // the record's 13 x 28 counters (the original indexes them unchecked)
            const std::uint32_t count = bucket < record->histograms.size() && static_cast<std::size_t>(outcome) < record->histograms[bucket].size()
                                            ? record->histograms[bucket][static_cast<std::size_t>(outcome)] : 0;
            if (count != 0) QueryDebugOutput("%6d ", static_cast<int>(count));
            else QueryDebugOutput("     . ");
        }
        QueryDebugOutput("\n");
    }
}

// i386 0x002107cc: one recorded growth pass: its date, developer, tract and figures, the outcome counters, then every build
// attempt with its lot sizes, its first ten candidates, the building it wanted and the outcome.
void cSC4ViewInputControlQuery::WriteBuildInfo(const TractGrowthAttemptRecord* record) {
    static const cRZString kUnknownBuildingString("unknown building");
    if (!record) return;
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    const std::string date = cRZDate::FromJulianDay(static_cast<std::uint32_t>(record->day)).DateString(0);
    QueryDebugOutput("|   Sim date %s\n", date.c_str());
    QueryDebugOutput("|   Developer type ");
    // the record's developer vslot 0x18 GetDeveloperType
    if (const char* name = record->developer ? DeveloperTypeName(record->developer->GetDeveloperType()) : nullptr) QueryDebugOutput("%s", name);
    QueryDebugOutput("\n");
    QueryDebugOutput("|   Tract (%d, %d)\n", record->tractX, record->tractZ);
    QueryDebugOutput("|   Population:             %d\n", record->population);
    QueryDebugOutput("|   Existing capacity:      %d\n", record->capacity);
    QueryDebugOutput("|   Maximum capacity:       %d\n", record->maxCapacity);
    QueryDebugOutput("|   Desirability:           %d\n", record->desirability);
    QueryDebugOutput("|   Construction Resources: %d\n", static_cast<int>(record->objectId));
    WriteOutcomeStats(record);
    for (const TractBuildAttemptRecord& attempt : record->attempts) {
        QueryDebugOutput("|   \n");
        QueryDebugOutput("|   Build attempt (%s):\n", attempt.attempted == 0 ? "fussy" : "not fussy");
        QueryDebugOutput("|     Lot sizes:");
        for (cSC4LotConfiguration* configuration : attempt.configurations) {   // configuration 0x1c GetSize
            std::uint32_t sizeX = 0, sizeZ = 0;
            if (configuration) configuration->GetSize(sizeX, sizeZ);
            QueryDebugOutput(" %dx%d", static_cast<int>(sizeX), static_cast<int>(sizeZ));
        }
        QueryDebugOutput("\n");
        QueryDebugOutput("|     Candidates (in order of preference):\n");
        auto candidate = attempt.candidates.begin();
        for (int shown = 0; candidate != attempt.candidates.end();) {
            const TractCandidateLot* lot = *candidate;
            QueryDebugOutput("|       ");
            switch (lot->kind) {
                case 1: QueryDebugOutput("Refurbish"); break;
                case 2: QueryDebugOutput("Build new"); break;
                case 3: QueryDebugOutput("Aggregate"); break;
                case 4: QueryDebugOutput("Subdivide"); break;
                default: break;
            }
            // the original hands the score to "%d" as a double: the C library reads the double's low word
            const double score = lot->score;
            std::uint64_t bits = 0;
            std::memcpy(&bits, &score, sizeof bits);
            QueryDebugOutput(" (%d, %d) %dx%d, existing capacity %d (+ %d abandoned), score:%d\n", lot->x, lot->z, lot->sizeX, lot->sizeZ,
                             lot->existingCapacity, lot->abandonedCapacity, static_cast<int>(static_cast<std::uint32_t>(bits)));
            if (++shown == 10) break;   // the iterator stays on the tenth: ten candidates still print "..."
            ++candidate;
        }
        if (candidate != attempt.candidates.end()) QueryDebugOutput("|       ...\n");
        const std::uint32_t buildingType = static_cast<std::uint32_t>(attempt.configurationId);
        cRZString building = kUnknownBuildingString;
        int buildingCapacity = 0;
        if (buildingType != 0 && debug) {
            // SL::spBuildingDevelopmentSim 0x98 GetBuildingName (the original uses its answer unchecked) and 0x9c's capacity
            if (!debug->BuildingName(buildingType, building)) building = kUnknownBuildingString;
            buildingCapacity = debug->BuildingCapacity(buildingType);
        }
        QueryDebugOutput("|     Want building capacity [%d, %d]. Selected %s (capacity %d)\n", attempt.outcome1, attempt.outcome2,
                         building.ToChar(), buildingCapacity);
        cRZString outcome;
        OutcomeString(attempt.outcome, outcome);
        QueryDebugOutput("|     Outcome: %s\n", outcome.ToChar());
    }
}

// i386 0x00212c2e (called by DescribePick when the debug query is on). Query.txt is opened in the working folder (binary,
// rewritten each time) and gpQueryOutputStream points at it until the dump is flushed.
void cSC4ViewInputControlQuery::WriteDetailedDebugInfo(int x, int z) {
    IQueryHost* host = QueryHost();
    IQueryDebugReadouts* debug = host ? host->DebugReadouts() : nullptr;
    if (!debug) return;
    cRZOFStream stream("Query.txt", true, false, false, false);
    gpQueryOutputStream = &stream;
    float worldX = 0.0f, worldZ = 0.0f;   // city vslot 0x184: the cell's centre for the altitude
    if (IQueryRoutes* routes = host->Routes()) routes->CellCenter(x, z, worldX, worldZ);
    cRZString date;
    debug->SimDateString(date);
    QueryDebugOutput("\n");
    QueryDebugOutput("|-----------------------------------------------------------\n");
    QueryDebugOutput("| Query info for cell (%d, %d) on %s\n", x, z, date.ToChar());
    QueryDebugOutput("|-----------------------------------------------------------\n");
    int rectMin[2] = {x, z}, rectMax[2] = {x, z};
    IQueryDebugReadouts::LotDetail lot;
    const bool hasLot = debug->LotDetailAt(x, z, lot);
    if (hasLot) {
        rectMin[0] = lot.rect[0]; rectMin[1] = lot.rect[1];
        rectMax[0] = lot.rect[2]; rectMax[1] = lot.rect[3];
        static const char* const kStates[7] = {"created", "empty", "constructing", "occupied", "vacant", "destructing", "destroyed"};
        static const char* const kConditions[7] = {" new", " unpowered", " distressed1", " distressed2", " abandoned", " scorched1", " scorched2"};
        std::string state = static_cast<unsigned>(lot.state) < 7 ? kStates[lot.state] : "";
        if (static_cast<unsigned>(lot.state - 3) < 2 && static_cast<unsigned>(lot.condition) < 7) state += kConditions[lot.condition];
        static const char* const kFacings[4] = {"north", "east", "south", "west"};
        const char* facing = static_cast<unsigned>(lot.facing) < 4 ? kFacings[lot.facing] : "";
        cRZString configuration("none");
        if (lot.hasConfiguration) configuration.Sprintf("%s_%08x", lot.configurationName.ToChar(), lot.configurationId);
        QueryDebugOutput("| Lot: (%d, %d) %dx%d, %s-facing, state: %s, configuration: %s\n", lot.x, lot.z, lot.sizeX, lot.sizeZ, facing,
                         state.c_str(), configuration.ToChar());
        if (lot.state == 4) {   // vacant: who left and why
            const char* wealth = lot.occupantWealth == 1 ? "low" : lot.occupantWealth == 2 ? "medium" : lot.occupantWealth == 3 ? "high" : "unknown";
            static const char* const kReasons[7] = {"unknown cause", "low desirability", "lack of power", "lack of water", "terrible commute",
                                                    "kicked out", "negative demand"};
            const char* reason = static_cast<unsigned>(lot.vacateReason) < 7 ? kReasons[lot.vacateReason] : "unknown cause";
            QueryDebugOutput("| Former occupants were %s wealth and vacated due to %s\n", wealth, reason);
        } else if (lot.state == 2) {   // constructing: the construction occupant's stage
            bool isConstruction = false;
            std::uint32_t stage = 0;
            if (!debug->ConstructionOccupantAt(x, z, isConstruction, stage)) {
                QueryDebugOutput("| Construction occupant not found\n");
            } else if (isConstruction) {
                static const char* const kStages[5] = {"Build Base", "Build Scaffold", "Construct Building", "Remove Scaffold", "Shutdown"};
                QueryDebugOutput("| Construction occupant state: %s\n", stage < 5 ? kStages[stage] : "error");
            }
        }
        if (lot.hasTravelDesignate)
            QueryDebugOutput("| Jobs $%.1f $$%.1f $$$%.1f -> (%d, %d)\n", static_cast<double>(lot.jobs[1]), static_cast<double>(lot.jobs[2]),
                             static_cast<double>(lot.jobs[3]), lot.designateX, lot.designateZ);
        else
            QueryDebugOutput("| Jobs $%.1f $$%.1f $$$%.1f - Travel Jobs $%d $$%d $$$%d\n", static_cast<double>(lot.jobs[1]),
                             static_cast<double>(lot.jobs[2]), static_cast<double>(lot.jobs[3]), static_cast<int>(lot.tripCapacity[0]),
                             static_cast<int>(lot.tripCapacity[1]), static_cast<int>(lot.tripCapacity[2]));
    }
    // the first building over the lot (or the cell) and the occupancy by developer type
    std::vector<cISC4Occupant*> buildings;
    debug->OccupantsInCells(rectMin, rectMax, 0x278128a0, 1, buildings);
    if (!buildings.empty() && buildings.front()) {
        void* raw = nullptr;
        if (buildings.front()->QueryInterface(kIID_cISC4BuildingOccupant, &raw) && raw) {
            auto* building = static_cast<cISC4BuildingOccupant*>(raw);
            cRZString text(building->GetExemplarName());   // vslot 0x34
            const BuildingProfile& profile = building->GetBuildingProfile();   // vslot 0x2c
            if (profile.capacity != 0) AppendFormatted(text, ", %d", static_cast<int>(profile.capacity));
            if (profile.wealth == 2) text.AppendString(cRZString(" $$"));
            else if (profile.wealth == 3) text.AppendString(cRZString(" $$$"));
            else if (profile.wealth == 1) text.AppendString(cRZString(" $"));
            QueryDebugOutput("| Building: %s\n", text.ToChar());
            building->Release();
        }
        cRZString population;
        DescribePopulation(x, z, population);
        if (population.Strlen() != 0) QueryDebugOutput("| Occupancy--building (tract): %s", population.ToChar());
    }
    for (cISC4Occupant* occupant : buildings) if (occupant) occupant->Release();   // occupant manager 0xc0 ReleaseOccupantList
    const std::uint32_t zone = host->ZoneTypeAt(x, z);   // SL::spZoneManager 0x30 GetZoneType
    static const char* const kZones[16] = {"None", "R#", "R##", "R###", "C#", "C##", "C###", "Ir", "Il", "Ih", "Military", "Airport",
                                           "Seaport", "Spaceport", "Landfill", "Plopped Bldg"};
    QueryDebugOutput("| Zoned: %s\n", zone < 16 ? kZones[zone] : "Unknown");
    QueryDebugOutput("| Altitude: %.1f\n", static_cast<double>(debug->Altitude(worldX, worldZ)));   // SL::spTerrain 0x30
    const std::uint8_t intrinsic = debug->IntrinsicLandValue(x, z);
    const std::uint8_t landValue = debug->LandValue(x, z);
    const int landValueType = debug->LandValueType(x, z);
    const char* landValueName = landValueType == 1 ? "Low" : landValueType == 2 ? "Medium" : landValueType == 3 ? "High" : "";
    QueryDebugOutput("| Land value, intrinsic: %d, total: %d (%s)\n", intrinsic, landValue, landValueName);
    QueryDebugOutput("| Slope: %.1f\n", static_cast<double>(hasLot ? lot.slope : debug->SlopeMapValue(x, z)));
    QueryDebugOutput("| Powered: %s\n", debug->CellPowered(x, z) ? "yes" : "no");   // SL::spPowerSim 0x4c GetSupplyValue
    QueryDebugOutput("| Watered: %s\n", debug->CellWatered(x, z) ? "yes" : "no");
    if (zone == 0xe) {   // SL::spLandfillDeveloper 0x28 GetLandfillUsage(used, capacity)
        std::uint32_t used = 0, capacity = 0;
        if (IQueryLandfillDeveloper* landfill = host->LandfillDeveloper()) landfill->GetLandfillUsage(used, capacity);
        QueryDebugOutput("| Landfill use: %d / %d = %.0f%%\n", static_cast<int>(used), static_cast<int>(capacity),
                         static_cast<double>(static_cast<float>(used) / static_cast<float>(capacity)));
    }
    // the network pieces on the cell: each network the piece is of, its edges that connect, and where an edge leaves the map
    static const std::uint32_t kConnectionType[13] = {2, 1, 3, 0, 5, 0, 8, 6, 7, 0xb, 0, 0xa, 0xc};   // 0x00848220
    static const char* const kNetworkNames[13] = {"Road", "Rail", "Highway", "Street", "Pipe", "Power Line", "Avenue", "Subway",
                                                  "Light Rail", "Monorail", "One-Way Road", "Dirt Road", "Ground Highway"};
    const int cell[2] = {x, z};
    std::vector<cISC4Occupant*> pieces;
    debug->OccupantsInCells(cell, cell, 0xc772bf98, 0xffffffffu, pieces);
    for (cISC4Occupant* occupant : pieces) {
        QueryDebugOutput("| Network: ");
        IQueryNetworkOccupant* network = occupant ? host->NetworkOccupant(occupant) : nullptr;   // QueryInterface(0xa821ef94)
        if (!network) continue;
        for (std::uint32_t type = 0; type < 13; ++type) {
            const std::uint32_t connection = kConnectionType[type];
            if (connection == 0 || !network->IsOfType(type)) continue;   // vslot 0x58
            QueryDebugOutput("%s ", kNetworkNames[type]);
            if (network->ConnectsToNeighbor(0, type)) { QueryDebugOutput("W "); WriteConnectionInfo(connection, x - 1, z); }
            if (network->ConnectsToNeighbor(1, type)) { QueryDebugOutput("N "); WriteConnectionInfo(connection, x, z - 1); }
            if (network->ConnectsToNeighbor(2, type)) { QueryDebugOutput("E "); WriteConnectionInfo(connection, x + 1, z); }
            if (network->ConnectsToNeighbor(3, type)) { QueryDebugOutput("S "); WriteConnectionInfo(connection, x, z + 1); }
        }
        QueryDebugOutput("\n");
        network->Release();
    }
    for (cISC4Occupant* occupant : pieces) if (occupant) occupant->Release();
    // SL::spTrafficSim 0x28 GetCongestionMap / 0x24 GetCommercialTrafficMap
    const std::uint8_t congestion = host->TrafficSim() ? host->TrafficSim()->CongestionCell(x, z) : 0;
    const std::uint8_t volume = host->TrafficValue(x, z);
    QueryDebugOutput("| Traffic Volume: %d   Traffic Congestion: %d\n", volume, congestion);
    for (int travelType = 0; travelType < 10; ++travelType) {
        std::uint16_t forward[16], reverse[16], total = 0, reverseTotal = 0;
        debug->EdgeDensityRecord(WideCells() ? x : (x & 0xff), WideCells() ? z : (z & 0xff), travelType, false, forward, total);
        QueryDebugOutput("| Edge Density Matrix for travel type %d (total = %d):\n", travelType, total);
        if (static_cast<float>(total) > 0.0f) {
            debug->EdgeDensityRecord(WideCells() ? x : (x & 0xff), WideCells() ? z : (z & 0xff), travelType, true, reverse, reverseTotal);
            for (int row = 0; row < 4; ++row) {
                const std::uint16_t* a = forward + row * 4;
                const std::uint16_t* b = reverse + row * 4;
                QueryDebugOutput("| %3d %3d %3d %3d     %3d %3d %3d %3d\n", a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
            }
        }
    }
    QueryDebugOutput("|-----------------------------------------------------------\n");
    // per zone kind: the developers' desirability equations, the last successful build of the kind and each type's last failed one
    struct Kind {
        std::uint32_t mask;
        const char* successHeader;
        struct Type { std::uint32_t type; const char* equation; const char* failed; };
        std::vector<Type> types;
    };
    static const Kind kKinds[3] = {
        {0xe, "| Last successful R build\n",
         {{0x1010, "| Desirability equation for R$\n", "| Last failed R$ build\n"},
          {0x1020, "| Desirability equation for R$$\n", "| Last failed R$$ build\n"},
          {0x1030, "| Desirability equation for R$$$\n", "| Last failed R$$$ build\n"}}},
        {0x70, "| Last successful C build\n",
         {{0x3110, "| Desirability equation for Cs$\n", "| Last failed Cs$ build\n"},
          {0x3120, "| Desirability equation for Cs$$\n", "| Last failed Cs$$ build\n"},
          {0x3130, "| Desirability equation for Cs$$$\n", "| Last failed Cs$$$ build\n"},
          {0x3320, "| Desirability equation for Co$$\n", "| Last failed Co$$ build\n"},
          {0x3330, "| Desirability equation for Co$$$\n", "| Last failed Co$$$ build\n"}}},
        {0x380, "| Last successful I build\n",
         {{0x4100, "| Desirability equation for I resource\n", "| Last failed Ir build\n"},
          {0x4200, "| Desirability equation for I dirty\n", "| Last failed Id build\n"},
          {0x4300, "| Desirability equation for I manufacturing\n", "| Last failed Im build\n"},
          {0x4400, "| Desirability equation for I high tech\n", "| Last failed Iht build\n"}}}};
    if (zone < 10) {
        for (const Kind& kind : kKinds) {
            if (((1u << zone) & kind.mask) == 0) continue;
            std::list<std::uint32_t> types;
            std::size_t index = 0;
            for (const Kind::Type& type : kind.types) {
                QueryDebugOutput("| \n");
                QueryDebugOutput("%s", type.equation);
                WriteDesirabilityEquation(x, z, type.type);
                QueryDebugOutput("| \n");
                QueryDebugOutput(++index == kind.types.size() ? "|-----------------------------------------------------------\n"
                                                               : "|----------------------------------------\n");
                types.push_back(type.type);
            }
            QueryDebugOutput("| \n");
            QueryDebugOutput("%s", kind.successHeader);
            const TractGrowthRecord* success = debug->LastSuccessfulBuild(x, z, types);
            WriteBuildInfo(success ? &success->grown : nullptr);   // the record's grown pass sits at its start
            QueryDebugOutput("| \n");
            QueryDebugOutput("|-----------------------------------------------------------\n");
            index = 0;
            for (const Kind::Type& type : kind.types) {
                QueryDebugOutput("| \n");
                QueryDebugOutput("%s", type.failed);
                WriteBuildInfo(debug->LastFailedBuild(x, z, type.type));
                QueryDebugOutput("| \n");
                QueryDebugOutput(++index == kind.types.size() ? "|-----------------------------------------------------------\n"
                                                               : "|----------------------------------------\n");
            }
            break;
        }
    }
    stream.Flush();
    gpQueryOutputStream = nullptr;
    if (std::getenv("SC4_QUERYDEBUG")) std::fprintf(stderr, "query: detailed debug info for cell (%d, %d) written to Query.txt\n", x, z);
}

}  // namespace sc4
