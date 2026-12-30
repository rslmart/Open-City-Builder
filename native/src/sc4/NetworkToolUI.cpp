#include "sc4/NetworkToolUI.h"
#include "sc4/NamSettings.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

#include "gz/WinBtn.h"
#include "gz/WinGen.h"
#include "gz/WinSlider.h"
#include "gz/WinText.h"
#include "platform/ToolEvents.h"
#include "rz/RZTime.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZKeyboard.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/SC4Utilities.h"

namespace sc4 {

const std::uint32_t kNetworkPlopSound[13] = {0x6a5ec1d8, 0x6a5ec1ae, 0x6a5ec1d8, 0x6a5ec1d8, 0x8a5ec185, 0x0a5ec4f2, 0x6a5ec1d8,
                                             0x0a5ec22a, 0x6a5ec1ae, 0x6a5ec1ae, 0x6a5ec1d8, 0x6a5ec1d8, 0x6a5ec1d8};
const std::uint32_t kNetworkDragErrorSound[13] = {0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86,
                                                  0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86, 0x495a6d86};
const std::uint32_t kNetworkDragSound[13] = {0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e,
                                             0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e, 0x495a6c6e};

namespace {
INetworkToolUIHost* g_host = nullptr;
// SC4_NETDEBUG=1 traces the drag's decisions on stderr (a port aid; the original has no such output).
bool Trace() { static const bool on = std::getenv("SC4_NETDEBUG") != nullptr; return on; }
constexpr std::uint32_t kKeyShift = 0x10;
constexpr std::uint32_t kModifierCtrl = 2, kCircleTools = 1u << 0 | 1u << 3 | 1u << 10;   // port: road, street, one-way road
constexpr std::uint32_t kErrorSound = 0xaa62c9d5;        // OnMouseUpL on a failed drag
constexpr float kPickAltitudeWindow = 50.0f;             // cSC4Helicopter::...::kDeltaAltitude 0x00a7079c
constexpr float kBridgeIndicatorClearance = 30.0f;       // cSC4Tank::sfBarrelMinVelocity 0x00a70894
// Bridge chooser control ids.
constexpr std::uint32_t kButtonPlace = 0x2000, kButtonCancel = 0x2001, kBridgeButtonBase = 0xa1000;
constexpr std::uint32_t kIndicatorAbove = 0x4000, kIndicatorBelow = 0x4001, kCostText = 0x3003, kBridgeName = 0x3002;
constexpr std::uint32_t kAltitudeSlider = 0x3000, kListScrollBar = 0x3001, kAltitudeSliderLabel = 0x3004, kListFrame = 0x1000, kList = 0x1001;
// The chooser (UI script 0xebd0d36c, window id 0x0c525b9e) and one row of its list (0xebd0d36d, id 0xa0000: the picture button
// 0xa0002 and the cost 0xa0003).
constexpr std::uint32_t kChooserScript = 0xebd0d36c, kChooserId = 0x0c525b9e;
constexpr std::uint32_t kBridgeRowScript = 0xebd0d36d, kBridgeRowId = 0xa0000, kBridgeRowButton = 0xa0002, kBridgeRowCost = 0xa0003;
// The sender classes of the command messages: a button, a slider or scroll bar.
constexpr std::uint64_t kSenderButton = 0x287259f6, kSenderSlider = 0x887113a3;

// Whether the city's money covers `cost`.
bool Affords(INetworkToolUIHost* host, std::uint32_t cost) {
    const std::int64_t funds = host ? host->Funds() : 0;
    return !(funds < 0x100000000LL && (funds < 0 || static_cast<std::uint32_t>(funds) < cost));
}
void Play(const std::uint32_t* table, std::uint32_t type) {
    if (g_host && type < 13 && table[type] != 0) g_host->PlaySound(table[type]);
}
}  // namespace

INetworkToolUIHost* NetworkToolUIHost() { return g_host; }
void SetNetworkToolUIHost(INetworkToolUIHost* host) { g_host = host; }

cSC4NetworkToolUI::~cSC4NetworkToolUI() {
    Shutdown();
    if (bridgeChooser_) bridgeChooser_->Release();
    if (tool_) platform::LetGoWithCity(tool_);   // port: the last to go may be the chooser, on the main thread
}

std::uint32_t cSC4NetworkToolUI::Release() {
    if (refCount_ != 0)
        if (const std::uint32_t left = --refCount_) return left;
    delete this;
    return 0;
}

bool cSC4NetworkToolUI::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == 0x452294aa) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else if (iid == 1 || iid == kGZIID_cISC4NetworkToolUI) {
        *out = static_cast<cISC4NetworkToolUI*>(this);
    } else if (iid == gz::kGZIID_cIGZWinProc) {
        *out = static_cast<gz::cIGZWinProc*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

bool cSC4NetworkToolUI::Init(cISC4NetworkTool* tool, std::uint32_t networkType) {
    inited_ = true;
    if (tool) tool->AddRef();
    if (tool_) tool_->Release();
    tool_ = tool;
    networkType_ = networkType;
    tool->GetPlacementParams(params_);                                   // vslot 0xc0
    multiAnchor_ = params_.unknown24 != 0;                                // +0xa0 = params +0x24
    if (g_host) g_host->StartTick(this);
    return true;
}

bool cSC4NetworkToolUI::Shutdown() {
    if (inited_) {
        if (g_host) g_host->StopTick(this);
        AbortPlacement();
        inited_ = false;
    }
    return true;
}

void cSC4NetworkToolUI::EnterUI() {
    if (const std::uint32_t view = tool_->GetToolViewId(); view != 0 && g_host) g_host->EnterToolView(view);
}

void cSC4NetworkToolUI::LeaveUI() {
    if (const std::uint32_t view = tool_->GetToolViewId(); view != 0 && g_host) g_host->LeaveToolView(view);
}

void cSC4NetworkToolUI::AttachToView(cISC4View3DWin* view) {
    AbortPlacement();
    view_ = view;
}

// Port: `change` on the chooser that this tool asks with: at once, else in the main thread's next frame, after what came before.
template <class Change>
void cSC4NetworkToolUI::OnChooser(Change change) {
    if (!choosing_) return;
    if (!platform::ToolReplies::Wait()) return bridgeChooser_ ? change(*bridgeChooser_) : void();
    platform::ToolReplyQueue().Make([self = cRZAutoRefCount<cSC4NetworkToolUI>(this), number = choosing_, change = std::move(change)] {
        if (self->bridgeChooser_ && self->shownChooser_ == number) change(*self->bridgeChooser_);
    });
}

// The view window's ChildDelete (vslot 0x40) on the chooser, then its reference goes.
void cSC4NetworkToolUI::CloseBridgeChooser() {
    OnChooser([this, view = view_](cIGZWin& chooser) {
        cIGZWin* old = std::exchange(bridgeChooser_, nullptr);
        if (cIGZWin* window = view ? view->AsIGZWin() : nullptr) window->ChildDelete(&chooser);
        old->Release();
    });
    choosing_ = 0;
}

void cSC4NetworkToolUI::AbortPlacement() {
    if (Trace()) std::fprintf(stderr, "network ui: abort (placing %d)\n", placing_ ? 1 : 0);
    if (!placing_) return;
    placing_ = false;
    mouseDown_ = false;
    previewDirty_ = false;
    CloseBridgeChooser();
    tool_->Reset();
    tool_->ClearCellPreviews();
    tool_->ClearOccupantHighlights();
    if (g_host) {
        g_host->SetCellCursorAutoUpdate(cellCursorWasAuto_);
        g_host->ClearTerrainHighlight();
    }
    if (view_) {
        view_->ClearCostIndicator(false);
        view_->ClearCursorText(kNetworkToolCursorText);
    }
    if (g_host) g_host->EndNetworkDrag();
}

void cSC4NetworkToolUI::DoPlacement() {
    if (!placing_) return;
    CloseBridgeChooser();
    if (tool_->TunnelDrag()) return PlaceTunnel();   // port (mod "roadtunnels")
    const bool paid = g_host && g_host->SpendFunds(static_cast<std::uint32_t>(tool_->GetCostOfSolution()));
    view_->ClearCostIndicator(paid);
    placing_ = false;
    if (Trace()) std::fprintf(stderr, "network ui: place, cost %d, paid %d\n", tool_->GetCostOfSolution(), paid ? 1 : 0);
    if (paid) {
        // A dry run with neighbour connections on tells whether the drag reaches the city edge.
        tool_->Reset();
        tool_->SetPreferredBridge(preferredBridge_);
        tool_->SetBridgeAltitudeOverride(bridgeAltitudeOverride_);
        tool_->SetAnchorPoints(anchors_);
        tool_->PlaceAllSegments(false, allowDiagonals_, true, networkType_);
        NeighborConnectionInfo info;
        if (tool_->GetPossibleNeighborConnection(info) && !tool_->GetFailureState())
            return platform::AskPlayer([info] { return g_host->ConfirmNeighborConnection(info); }, [this](bool connect) {
                FinishPlacement(true, connect);
                if (platform::OnSimThread()) tool_->DezonePlaced();   // the release did it before there were any
            });
    }
    FinishPlacement(paid, false);
}

// port (mod "roadtunnels"): a tunnel drag is solved again and compared with what was shown, built, and charged only when the
// pair stands, all in one step; it makes no neighbour connection, so nothing is asked in between.
void cSC4NetworkToolUI::PlaceTunnel() {
    const auto solve = [this](bool place) {
        tool_->Reset();
        tool_->SetPreferredBridge(preferredBridge_);
        tool_->SetBridgeAltitudeOverride(bridgeAltitudeOverride_);
        tool_->SetAnchorPoints(anchors_);
        tool_->PlaceAllSegments(place, allowDiagonals_, false, networkType_);
    };
    solve(false);
    tTunnelQuote now;
    bool built = false;
    if (tool_->TunnelQuote(now) && now == shownTunnel_ && Affords(g_host, static_cast<std::uint32_t>(now.cost))) {
        solve(true);
        built = tool_->TunnelStands(now);
    }
    const bool paid = built && g_host->SpendFunds(static_cast<std::uint32_t>(now.cost));
    view_->ClearCostIndicator(paid);
    placing_ = false;
    if (Trace()) std::fprintf(stderr, "network ui: place tunnel, cost %d, built %d, paid %d\n", now.cost, built ? 1 : 0, paid ? 1 : 0);
    if (paid) Play(kNetworkPlopSound, networkType_);
    FinishPlacement(false, false);
}

void cSC4NetworkToolUI::FinishPlacement(bool paid, bool connect) {
    if (paid) {
        tool_->Reset();
        tool_->SetPreferredBridge(preferredBridge_);
        tool_->SetBridgeAltitudeOverride(bridgeAltitudeOverride_);
        tool_->SetAnchorPoints(anchors_);
        tool_->PlaceAllSegments(true, allowDiagonals_, connect, networkType_);
        Play(kNetworkPlopSound, networkType_);
    }
    tool_->ClearOccupantHighlights();
    tool_->ClearCellPreviews();
    if (g_host) g_host->SetCellCursorAutoUpdate(cellCursorWasAuto_);
    view_->ClearCursorText(kNetworkToolCursorText);
    const auto end = [this](bool = false) {
        tool_->Reset();
        if (g_host) g_host->EndNetworkDrag();
    };
    if (!paid) return end();
    const auto ask = [this] {   // each question comes with a preview, its price and its effect: all of that is made where the dialog is
        tool_->QueryUserForPotentialIntersections();
        return true;
    };
    if (tool_->HasPotentialIntersections()) return platform::AskPlayer(ask, end);
    ask();   // asks nothing
    end();
}

bool cSC4NetworkToolUI::TestPlacement(bool updatePreview) {
    int penX = 0, penZ = 0;
    tool_->PenWidth(penX, penZ);
    if (penX > 1) {
        // Wide networks (highways) start one cell back so the pen is centred on the drag.
        SC4PointU& first = anchors_.front();
        const std::uint32_t dx = cell_.x - first.x;
        const int dz = static_cast<int>(cell_.z - first.z);
        first = startCell_;
        if (anchors_.size() == 2) {
            if (first.x != 0 && std::abs(dz) <= static_cast<int>(dx * 2)) --first.x;
            const std::uint32_t adx = dx > 0x7fffffffu ? 0u - dx : dx;
            if (first.z != 0 && static_cast<int>(adx) <= dz * 2) --first.z;
        }
    }
    SC4PointU from = anchors_[anchors_.size() - 2];
    SC4PointU to = cell_;
    tool_->Reset();
    tool_->SetPreferredBridge(preferredBridge_);
    tool_->SetBridgeAltitudeOverride(bridgeAltitudeOverride_);
    tool_->EnablePreviewUpdate(updatePreview);
    tool_->ClearFailureReason();
    if (tool_->DrawNetworkLine(from, to, allowDiagonals_, networkType_)) {
        anchors_.back() = to;
        tool_->SetAnchorPoints(anchors_);
        tool_->PlaceAllSegments(false, allowDiagonals_, false, networkType_);
    }
    tool_->EnablePreviewUpdate(true);
    return !tool_->GetFailureState();
}

bool cSC4NetworkToolUI::UpdatePreview() {
    const bool ok = TestPlacement(true);
    cRZString why;
    tool_->GetFailureReasonString(why);
    const bool failure = why.Strlen() != 0;
    if (!failure) why = cRZString(tool_->RoadVariantName());   // port (mod "roadstyles"): empty for the ordinary road
    if (why.Strlen() != failureText_.Strlen() || std::string(why.Data(), why.Strlen()) != std::string(failureText_.Data(), failureText_.Strlen())) {
        failureText_.Copy(why);
        view_->SetCursorText(kNetworkToolCursorText, 0, nullptr, &failureText_, failure ? 1 : 0);
    }
    shownTunnel_ = {};
    if (ok && tool_->TunnelDrag()) tool_->TunnelQuote(shownTunnel_);
    cRZString costText;
    bool affordable = false;
    if (!ok) {
        view_->ClearCostIndicator(false);
        tool_->SetValidStepCount(0);
    } else {
        const std::uint32_t cost = static_cast<std::uint32_t>(tool_->GetCostOfSolution());
        view_->SetCostIndicator(cost);
        if (Trace()) std::fprintf(stderr, "network ui: shown, cost %u, \"%s\"\n", cost, failureText_.ToChar());
        affordable = Affords(g_host, cost);
        SC4MakeMoneyString(static_cast<std::int64_t>(cost), costText);
    }
    OnChooser([costText](cIGZWin& chooser) {
        if (cIGZWin* text = chooser.GetChildWindowFromID(kCostText)) text->SetCaption(costText);
    });
    return affordable;
}

// The pointer says which road comes next, and in a drag again while it is not the ordinary one (UpdatePreview).
bool cSC4NetworkToolUI::NextRoadVariant() {
    const char* name = placing_ || !view_ ? nullptr : tool_->NextRoadVariant();
    if (!name) return false;
    const cRZString text(name);
    view_->SetCursorText(kNetworkToolCursorText, 0, nullptr, &text, 0);
    return true;
}

void cSC4NetworkToolUI::UpdateIndicators(bool affordable) {
    if (!choosing_) return;
    float altitude = 0.0f;
    // NAM.dll's ferry bridge height: the clearance operand (Windows 006459ba reads 30 m at 00aa90b0) points at 20 m.
    const native::NamSettings* nam = native::NamOn();
    const float clearance = nam && nam->reduceFerryBridgeHeight ? 20.0f : kBridgeIndicatorClearance;
    const bool high = tool_->GetMajorBridgeAltitude(altitude) && g_host && !(altitude < g_host->SeaLevel() + clearance);
    OnChooser([above = !majorLandBridge_ && high, below = !majorLandBridge_ && !high, affordable](cIGZWin& chooser) {
        if (cIGZWin* w = chooser.GetChildWindowFromID(kIndicatorAbove)) w->SetFlag(1, above);
        if (cIGZWin* w = chooser.GetChildWindowFromID(kIndicatorBelow)) w->SetFlag(1, below);
        if (cIGZWin* w = chooser.GetChildWindowFromID(kButtonPlace)) w->SetFlag(2, affordable);
    });
}

void cSC4NetworkToolUI::OnButtonActivated(std::uint32_t id) {
    if (id == kButtonPlace) {
        // Port: with the simulation thread the slider's move and this click may come in one step, before the tick that solves the new height.
        if (previewDirty_ && platform::OnSimThread()) {
            previewDirty_ = false;
            const bool affordable = UpdatePreview();
            UpdateIndicators(affordable);
            if (!affordable) return;   // the button would have been off
        }
        CloseBridgeChooser();
        DoPlacement();
    } else if (id == kButtonCancel) {
        AbortPlacement();
    } else if (choosing_ && id - kBridgeButtonBase < bridges_.size()) {
        const std::uint32_t row = id - kBridgeButtonBase;
        // Only the chosen row's button stays checked.
        OnChooser([row](cIGZWin& chooser) {
            for (std::uint32_t i = 0;; ++i) {
                gz::cIGZWinBtn* button = nullptr;
                if (!chooser.GetChildAsRecursive(kBridgeButtonBase + i, gz::kGZIID_cIGZWinBtn, reinterpret_cast<void**>(&button)) || !button) break;
                button->SetChecked(i == row);
                button->Release();
            }
        });
        const BridgeEntry& entry = bridges_[row];
        if (entry.bridge != preferredBridge_) {
            preferredBridge_ = entry.bridge;
            bridgeAltitude_ = entry.altitude;
            bridgeAltitudeOverride_ = entry.altitude + bridgeAltitudeOffset_;
            cRZString text;
            tool_->GetBridgeName(text, entry.bridge);
            OnChooser([text](cIGZWin& chooser) {
                if (cIGZWin* name = chooser.GetChildWindowFromID(kBridgeName)) name->SetCaption(text);
            });
            UpdateIndicators(UpdatePreview());
        }
    }
}

// i386 0x004d1300
bool cSC4NetworkToolUI::DoWinProcMessage(cIGZWin*, cGZMessage& message) {
    if (message.type != kGZMsgCommand) return false;
    // Port: a click is of the chooser that the player saw, which may be closed by now.
    const auto call = [this](auto work) {
        platform::CityCall([self = cRZAutoRefCount<cSC4NetworkToolUI>(this), number = shownChooser_, work] { if (self->choosing_ == number) work(*self); });
    };
    if (message.param1 == kSenderButton) {
        if (bridgeChooser_) call([id = static_cast<std::uint32_t>(message.param2)](cSC4NetworkToolUI& ui) { ui.OnButtonActivated(id); });
        return true;
    }
    if (message.param1 != kSenderSlider) return false;   // Windows 0x00647000: other senders' commands are not handled
    if (bridgeChooser_) {
        gz::cIGZWinSlider* slider = nullptr;
        if (message.param2 == kAltitudeSlider) {
            // The altitude slider moves the deck by a tenth of its value from the chosen bridge's reference altitude.
            if (bridgeChooser_->GetChildAs(kAltitudeSlider, gz::kGZIID_cIGZWinSlider, reinterpret_cast<void**>(&slider)) && slider) {
                call([offset = static_cast<float>(slider->GetValue()) * (1.0f / 10.0f)](cSC4NetworkToolUI& ui) {
                    ui.bridgeAltitudeOffset_ = offset;
                    ui.bridgeAltitudeOverride_ = ui.bridgeAltitudeOffset_ + ui.bridgeAltitude_;
                    ui.previewDirty_ = true;
                });
            }
        } else if (message.param2 == kListScrollBar) {
            // The scroll bar slides the rows inside the list frame.
            if (bridgeChooser_->GetChildAs(kListScrollBar, gz::kGZIID_cIGZWinSlider, reinterpret_cast<void**>(&slider)) && slider) {
                cIGZWin* frame = bridgeChooser_->GetChildWindowFromID(kListFrame);
                cIGZWin* list = frame ? frame->GetChildWindowFromID(kList) : nullptr;
                if (list) {
                    list->GZWinMoveTo(0, -slider->GetValue());
                    frame->InvalidateSelfAndParents();
                }
            }
        }
        if (slider) slider->Release();
    }
    return true;
}

// i386 0x004d0874. The rows fill the list frame's width left to right, then top to bottom; the list grows to hold them and the
// scroll bar covers what the frame cannot show.
void cSC4NetworkToolUI::AddBridgeEntry(const cRZString& name, std::int64_t cost, int bridge, float altitude) {
    if (!choosing_ || !g_host) return;
    const std::uint32_t index = static_cast<std::uint32_t>(bridges_.size());
    const bool tooDear = g_host->Funds() < cost;
    std::uint32_t group = 0, instance = 0;
    const bool pictured = tool_->GetBridgeBitmapKey(bridge, group, instance);
    cRZString price;
    SC4MakeMoneyString(cost, price);
    bridges_.push_back({bridge, altitude});
    OnChooser([=](cIGZWin& chooser) {
        cIGZWin* frame = chooser.GetChildWindowFromID(kListFrame);
        cIGZWin* list = frame ? frame->GetChildWindowFromID(kList) : nullptr;
        if (!list) return;
        const cRZRect frameArea = frame->GetArea();
        const cRZRect listArea = list->GetArea();
        cIGZWin* row = g_host->CreateWindowFromScript(kBridgeRowScript, list, kBridgeRowId);
        if (!row) return;
        const cRZRect rowArea = row->GetArea();
        const int rowW = rowArea.right - rowArea.left, rowH = rowArea.bottom - rowArea.top;
        const std::uint32_t perLine = rowW > 0 ? static_cast<std::uint32_t>((listArea.right - listArea.left) / rowW) : 1u;
        row->GZWinMoveTo(static_cast<int>(index % (perLine ? perLine : 1)) * rowW, static_cast<int>(index / (perLine ? perLine : 1)) * rowH);
        cRZRect grown = listArea;
        grown.bottom = row->GetB();
        list->SetArea(grown);
        if (cIGZWin* buttonWin = row->GetChildWindowFromID(kBridgeRowButton)) {
            buttonWin->SetID(kBridgeButtonBase + index);
            buttonWin->SetNotificationTarget(&chooser);
            gz::cIGZWinBtn* button = nullptr;
            if (buttonWin->QueryInterface(gz::kGZIID_cIGZWinBtn, reinterpret_cast<void**>(&button)) && button) {
                if (tooDear) button->SetFontColor(0, gz::cRZColor{0xffff0000u});
                if (pictured) g_host->SetButtonBitmap(buttonWin, group, instance);
                button->SetTipText(name);
                button->Release();
            }
        }
        if (cIGZWin* costWin = row->GetChildWindowFromID(kBridgeRowCost)) {
            costWin->SetCaption(price);
            if (tooDear) {
                gz::cIGZWinText* label = nullptr;
                if (costWin->QueryInterface(gz::kGZIID_cIGZWinText, reinterpret_cast<void**>(&label)) && label) {
                    label->SetTextColor(gz::cIGZWinText::kColorText, g_host->NativeColor(costWin, 0xff, 0, 0));
                    label->Release();
                }
            }
        }
        gz::cIGZWinSlider* scroll = nullptr;
        if (chooser.GetChildAs(kListScrollBar, gz::kGZIID_cIGZWinSlider, reinterpret_cast<void**>(&scroll)) && scroll) {
            const int hidden = row->GetB() - (frameArea.bottom - frameArea.top);
            if (hidden < 1) {
                scroll->AsIGZWin()->SetFlag(1, false);
            } else {
                scroll->AsIGZWin()->SetFlag(1, true);
                scroll->SetMaximumValue(hidden);
            }
            scroll->Release();
        }
        row->Release();
    });
}

bool cSC4NetworkToolUI::DoMessage(cIGZMessage2* message) {
    if (message->GetType() != kNetworkToolTickMessage) return false;
    if (previewDirty_) {
        previewDirty_ = false;
        UpdateIndicators(UpdatePreview());
    }
    return true;
}

bool cSC4NetworkToolUI::ScreenToCell(int x, int y, SC4PointU& cell, float* altitude, bool usePlane, float planeAltitude,
                                     float minAltitude, float maxAltitude) {
    if (!view_ || !g_host) return false;
    float position[3] = {0, 0, 0};
    const bool picked = view_->PickTerrain(x, y, position, tool_->StopPickAtWater());
    if (!picked && !usePlane) return false;
    if (!picked || (usePlane && !(minAltitude <= position[1] && position[1] <= maxAltitude))) {
        // Off the terrain, or on terrain far above / below the drag's start: stay on the start's plane.
        if (!g_host->IntersectViewportWithPlane(x, y, planeAltitude, position)) return false;
    }
    const float cellSize = g_host->CellSize();
    const int cellsX = g_host->CellCountX();
    const int cellsZ = g_host->CellCountZ();
    int cx = static_cast<int>(position[0] / cellSize);
    int cz = static_cast<int>(position[2] / cellSize);
    if (cx < 0) cx = 0;
    if (cx >= cellsX) cx = cellsX - 1;
    if (cz < 0) cz = 0;
    if (cz >= cellsZ) cz = cellsZ - 1;
    cell.x = static_cast<std::uint32_t>(cx);
    cell.z = static_cast<std::uint32_t>(cz);
    if (altitude) *altitude = position[1];
    return true;
}

int cSC4NetworkToolUI::LastDragDirection() {
    std::vector<SC4PointU> cells;
    tool_->GetDraggedCells(cells);
    if (cells.size() > 2) {
        // Windows 0x00645c32: the last cell against the one two before it
        const SC4PointU& last = cells[cells.size() - 1];
        const SC4PointU& before = cells[cells.size() - 3];
        const int dx = static_cast<int>(last.x - before.x);
        const int dz = static_cast<int>(last.z - before.z);
        if (dx != 0 || dz != 0) {
            // (float)(atan2 * 4/pi) + 12582912.0f: the mantissa holds the rounded octant.
            const float rounded = static_cast<float>(std::atan2(static_cast<double>(dx), static_cast<double>(-dz)) * 1.2732395447351628) +
                                  12582912.0f;
            std::uint32_t bits;
            static_assert(sizeof bits == sizeof rounded);
            std::memcpy(&bits, &rounded, sizeof bits);
            return static_cast<int>(bits & 7u);
        }
    }
    return -1;
}

bool cSC4NetworkToolUI::LiesOnSegment(const SC4PointU& cell, const SC4PointU& from, const SC4PointU& to) {
    const std::uint32_t x0 = std::min(from.x, to.x), x1 = std::max(from.x, to.x);
    const std::uint32_t z0 = std::min(from.z, to.z), z1 = std::max(from.z, to.z);
    if (cell.x < x0 || cell.z < z0 || cell.x > x1 || cell.z > z1) return false;
    SC4PointU a = from, b = to;
    tool_->DrawNetworkLine(a, b, allowDiagonals_, networkType_);
    std::vector<SC4PointU> cells;
    tool_->GetDraggedCells(cells);
    return std::find(cells.begin(), cells.end(), cell) != cells.end();
}

bool cSC4NetworkToolUI::OnMouseDownL(int x, int y, std::uint32_t modifiers) {
    if (!view_) return false;
    if (placing_) AbortPlacement();
    allowDiagonals_ = !cRZKeyboard::IsKeyDownNowStatic(kKeyShift);
    multiAnchor_ = false;   // see the header: the shipped game never drags with anchors
    SC4PointU cell;
    const bool picked = ScreenToCell(x, y, cell, &startAltitude_, false, 0.0f, 0.0f, 0.0f);
    if (Trace()) std::fprintf(stderr, "network ui: mouse down at %d,%d picked %d cell %u,%u this %p\n", x, y, picked ? 1 : 0, cell.x, cell.z, static_cast<void*>(this));
    // port (mod "realistic"): Ctrl+click with the road, street or one-way road tool is the traffic circle's click. No drag begins,
    // so letting go lays no road.
    if (picked && (modifiers & kModifierCtrl) && ((1u << networkType_) & kCircleTools) && cSC4NetworkOccupant::TrafficCirclesOn()) {
        if (g_host) g_host->PlaySound(tool_->ToggleTrafficCircle(cell) ? kNetworkPlopSound[networkType_] : kErrorSound);
        return true;
    }
    if (picked) {
        BeginDrag(cell);
        OnMouseMove(x, y, modifiers);
    }
    return true;
}

bool cSC4NetworkToolUI::OnMouseUpL(int, int, std::uint32_t) {
    if (Trace()) std::fprintf(stderr, "network ui: up entry view %p down %d placing %d this %p\n", static_cast<void*>(view_), mouseDown_ ? 1 : 0, placing_ ? 1 : 0, static_cast<void*>(this));
    if (!view_ || !mouseDown_) return false;
    mouseDown_ = false;
    if (Trace()) std::fprintf(stderr, "network ui: mouse up, failure %d, %zu anchors\n", tool_->GetFailureState() ? 1 : 0, anchors_.size());
    if (tool_->GetFailureState()) {
        if (g_host) g_host->PlaySound(kErrorSound);
        AbortPlacement();
        return true;
    }
    std::vector<int> possible;
    bridges_.clear();
    if (!tool_->GetPossibleBridges(possible)) {
        DoPlacement();
        return true;
    }
    ShowBridgeChooser(std::move(possible));
    return true;
}

// The drag crosses water: the bridge chooser lists every bridge type the drag can take, the tool's own choice first.
void cSC4NetworkToolUI::ShowBridgeChooser(std::vector<int> possible) {
    choosing_ = ++choosers_;
    platform::ToolReplyQueue().Make([self = cRZAutoRefCount<cSC4NetworkToolUI>(this), number = choosing_, view = view_] {
        if (self->bridgeChooser_) self->bridgeChooser_->Release();
        self->bridgeChooser_ = g_host ? g_host->CreateWindowFromScript(kChooserScript, view->AsIGZWin(), kChooserId) : nullptr;
        self->shownChooser_ = number;
        if (!self->bridgeChooser_) return;
        gz::cIGZWinGen* frame = nullptr;
        if (self->bridgeChooser_->QueryInterface(gz::kGZIID_cIGZWinGen, reinterpret_cast<void**>(&frame)) && frame) {
            frame->SetWinProc(self.get());
            frame->Release();
        }
        g_host->AlignWindow(self->bridgeChooser_->GetID());
    });
    if (!platform::ToolReplies::Wait() && !bridgeChooser_) {
        choosing_ = 0;
        return;
    }
    majorLandBridge_ = tool_->IsMajorBridgeLandBridge();
    if (majorLandBridge_) {
        // A land bridge has no altitude slider.
        OnChooser([](cIGZWin& chooser) {
            if (cIGZWin* w = chooser.GetChildWindowFromID(kAltitudeSlider)) w->HideWindow();
            if (cIGZWin* w = chooser.GetChildWindowFromID(kAltitudeSliderLabel)) w->HideWindow();
        });
    }
    const int major = tool_->GetMajorBridge();
    if (major >= 0) {
        auto it = std::find(possible.begin(), possible.end(), major);
        if (it != possible.end()) possible.erase(it);
        possible.insert(possible.begin(), major);
    }
    for (int bridge : possible) {
        preferredBridge_ = bridge;
        bridgeAltitudeOverride_ = -1.0f;
        if (TestPlacement(false)) {
            cRZString name;
            tool_->GetBridgeName(name, bridge);
            float altitude = 0.0f;
            tool_->GetMajorBridgeReferenceAltitude(altitude);
            AddBridgeEntry(name, tool_->GetCostOfSolution(), bridge, altitude);
        }
    }
    // The list is at least as tall as its frame.
    OnChooser([](cIGZWin& chooser) {
        cIGZWin* listFrame = chooser.GetChildWindowFromID(kListFrame);
        cIGZWin* list = listFrame ? listFrame->GetChildWindowFromID(kList) : nullptr;
        if (!list) return;
        const cRZRect frameArea = listFrame->GetArea();
        const int frameH = frameArea.bottom - frameArea.top;
        cRZRect area = list->GetArea();
        if (area.bottom < frameH) {
            area.bottom = frameH;
            list->SetArea(area);
            listFrame->InvalidateSelfAndParents();
        }
    });
    preferredBridge_ = -1;
    OnButtonActivated(kBridgeButtonBase);
}

// OnMouseDownL (i386 0x004d0580) once the cell under the mouse is picked: the drag starts there.
void cSC4NetworkToolUI::BeginDrag(const SC4PointU& cell) {
    placing_ = true;
    mouseDown_ = true;
    preferredBridge_ = -1;
    bridgeAltitudeOverride_ = -1.0f;
    bridgeAltitudeOffset_ = 0.0f;
    if (g_host) g_host->BeginNetworkDrag();
    tool_->ForceReload();
    Play(kNetworkDragSound, networkType_);
    cell_ = cell;
    startCell_ = cell;
    cellCursorWasAuto_ = g_host && g_host->SetCellCursorAutoUpdate(false);
    anchors_.clear();
    anchors_.push_back(cell);
    anchors_.push_back(cell);
    tool_->SetAnchorPoints(anchors_);
    anchorTime_ = cRZTime::GetMillisecondSystemTime();
    failureText_.AssignFromChars("", 0);
    cell_ = SC4PointU{0xffffffffu, 0xffffffffu};
}


void cSC4NetworkToolUI::UpdateAnchorPoint(const SC4PointU& cell) {
    const std::size_t n = anchors_.size();
    const SC4PointU& last = anchors_[n - 1];
    const SC4PointU& before = anchors_[n - 2];
    if (last == before) return;
    const std::uint32_t valid = static_cast<std::uint32_t>(tool_->GetValidStepCount());
    const int zoom = g_host ? g_host->ZoomLevel() : 0;
    const std::uint32_t minSteps = static_cast<std::size_t>(zoom) < params_.list28.size() ? params_.list28[static_cast<std::size_t>(zoom)] : 0;
    if (valid < minSteps) return;
    const int straight = tool_->GetStraightStepCount();
    if (!(2u < static_cast<std::uint32_t>(straight - 1) && 2u < valid - static_cast<std::uint32_t>(straight) - 1u)) return;
    if (!tool_->IsRegularStep(static_cast<int>(valid) - 1)) return;
    SC4PointU point = cell;
    if (static_cast<int>(valid) < tool_->GetTotalStepCount()) tool_->GetLastValidPoint(point);
    anchors_.pop_back();
    if (n - 1 > 1) {
        // Three anchors on one straight line collapse into one segment (AreOnOneSegment).
        const SC4PointU a = anchors_[n - 3], b = anchors_[n - 2];
        const auto sgn = [](std::int64_t v) { return (v > 0) - (v < 0); };
        const std::int64_t abx = static_cast<std::int64_t>(b.x) - a.x, abz = static_cast<std::int64_t>(b.z) - a.z;
        const std::int64_t bpx = static_cast<std::int64_t>(point.x) - b.x, bpz = static_cast<std::int64_t>(point.z) - b.z;
        if (abx * bpz == abz * bpx && sgn(abx) == sgn(bpx) && sgn(abz) == sgn(bpz)) anchors_.pop_back();
    }
    anchors_.push_back(point);
    anchors_.push_back(point);
    anchorTime_ = cRZTime::GetMillisecondSystemTime();
    tool_->SetAnchorPoints(anchors_);
}

bool cSC4NetworkToolUI::OnMouseMove(int x, int y, std::uint32_t) {
    if (!view_ || !mouseDown_) return false;
    SC4PointU cell;
    if (!ScreenToCell(x, y, cell, &altitude_, true, altitude_, startAltitude_ - kPickAltitudeWindow, startAltitude_ + kPickAltitudeWindow))
        return true;
    DragTo(cell);
    return true;
}

// OnMouseMove (i386 0x004d1a42) once the cell under the mouse is picked: the drag reaches `cell`.
void cSC4NetworkToolUI::DragTo(const SC4PointU& cell) {
    if (cell == cell_) return;
    cell_ = cell;
    const SC4PointU lastAnchor = anchors_.back();
    const bool ok = UpdatePreview();
    if (multiAnchor_) {
        if (!ok) {
            anchors_.front() = startCell_;
            anchors_.back() = lastAnchor;
            tool_->SetAnchorPoints(anchors_);
            tool_->PlaceAllSegments(false, allowDiagonals_, false, networkType_);
            SC4PointU from = lastAnchor, to = cell;
            tool_->DrawNetworkLine(from, to, allowDiagonals_, networkType_);
            tool_->SetValidStepCount(0);
        }
        const int n = static_cast<int>(anchors_.size());
        if (n > 2 && !(cell == anchors_[static_cast<std::size_t>(n - 2)])) {
            // Dragging back over an earlier segment drops the anchors after it.
            for (int i = 0; i <= n - 3; ++i) {
                if (!LiesOnSegment(cell, anchors_[static_cast<std::size_t>(i)], anchors_[static_cast<std::size_t>(i + 1)])) continue;
                anchors_.resize(static_cast<std::size_t>(i + 1));
                anchors_.push_back(cell);
                tool_->SetAnchorPoints(anchors_);
                break;
            }
        }
        const std::uint32_t now = cRZTime::GetMillisecondSystemTime();
        const std::uint32_t delay = params_.unknown40[7];   // +0xcc = params +0x50: the anchor delay in ms
        if (now >= anchorTime_ + delay) UpdateAnchorPoint(anchors_.back());
        else if (now < anchorTime_) anchorTime_ = 0;
    }
    Play(ok ? kNetworkDragSound : kNetworkDragErrorSound, networkType_);
    if (g_host) g_host->FlushInputMessageQueue();
}

}  // namespace sc4
