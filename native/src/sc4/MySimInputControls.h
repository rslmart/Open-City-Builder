// The MySim view tools that choose a building: cSC4MySimInputControlMoveIn (a new MySim's home), ...ChangeHouse (a new
// home) and ...ChangeJob (a new workplace). Mac i386 0x00483696..0x00487b70.
//
// Each picks the occupant under the pointer (spView3D vslot 0x94); a finished building that passes the tool's test is
// highlighted (its old highlight kept to put back) and becomes the target; a click while the tool is the view's current
// control acts on the target and ends the tool, Escape ends it. Layout (i386): +0x28 the MySim (the cISC4MySim interface for
// MoveIn, the cSC4MySim for the others), +0x2c the target building, +0x30 its saved highlight, +0x34 the MySim agent
// simulator, +0x38 the callout over the target, +0x3c / +0x40 the portrait windows that follow the pointer, +0x44 / +0x48
// the portrait offset. The callout and portraits are drawn through the host (ShowTarget / ShowNoTarget / HideTarget).
#pragma once

#include <cstdint>
#include <memory>
#include <utility>

#include "gz/cIGZMessage2.h"
#include "gz/StreamOps.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/cRZTimer.h"
#include "sc4/ViewInputControl.h"
#include "platform/MainSide.h"
#include "platform/ToolEvents.h"

namespace sc4 {

class cISC4View3DWin;

class cISC4BuildingOccupant;
class cISC4MySim;
class cISC4Occupant;
class cISC4PylonOccupant;
class cSC4Lot;
class cSC4MySim;
class cSC4MySimAgentSimulator;

constexpr std::uint32_t kMySimToolCursor = 0x43401c71;   // Init's SetCursor (vslot 0x24), all three tools

// One building tool's windows (the original's +0x38 callout, +0x3c and +0x40 portraits).
// sGetCallOutBoxBackgroundBitmapID (i386 0x004850dc): the callout skin (instance of {0x856ddbac, 0x46a006b0, id}) for a
// building's groups (property 0xaa1dd396).
std::uint32_t MySimCalloutSkin(cISC4Occupant* occupant);

class IMySimToolUi {
public:
    virtual ~IMySimToolUi() = default;
    // A target: the second portrait hidden, the first at the pointer (half its width left, its height up); the callout with
    // its skin, the meter (none when below 0), title and text, pointing at (x + 1, y), shown.
    virtual void ShowTarget(const cIGZString& title, const cIGZString& text, std::uint32_t skin, float meter, int x, int y) = 0;
    // No target: the first portrait hidden, the second at the pointer, the callout hidden.
    virtual void ShowNoTarget(int x, int y) = 0;
    virtual void HidePortraits() = 0;   // OnMouseExit: both portraits (vslot 0x118)
    // The change-house tool (Windows 0x00438390): the first portrait's wealth marks above the My Sim's wealth hidden (vslot
    // 0x118): child 0xcbf33d81 for wealth 1, child 0xcbf33d8c for wealth 1 and 2.
    virtual void HideWealthMarks(int wealth) = 0;
    virtual void Destroy() = 0;         // Shutdown: the callout hidden, the callout and the portraits taken off the view
};

class IMySimToolHost {
public:
    virtual ~IMySimToolHost() = default;
    virtual cISC4View3DWin* View() = 0;                          // SL::spView3D
    virtual cSC4MySimAgentSimulator* Agents() = 0;               // spCity vslot 0x11c
    virtual cSC4Lot* OccupantLot(cISC4Occupant* occupant) = 0;   // spLotManager vslot 0x38 GetOccupantLot
    virtual cSC4Lot* LotAt(const cS3DVector3& position) = 0;     // spLotManager vslot 0x18 GetLot
    // The tool's windows (Init(cSC4MySim*)): the two portraits of the MySim from script {0, 0x96a006b0, 0x6a9455c9} under the
    // view (0x27df05be and its sibling 0x27df05bf, both with the sim's picture), the callout made on first use. Null when the
    // script does not load: the tool then works without them.
    // Port: the picture as its bitmap id, else its file in the MySim folder; the main thread calls it, which may not have the city.
    virtual IMySimToolUi* CreateToolUi(std::uint32_t bitmap, const cIGZString& file) { (void)bitmap; (void)file; return nullptr; }
    // The callout's facts: the localized string, and the education and health quality of the building's cell for the wealth
    // (spCity 0x17c PositionToCell, spResidentialSim 0x94 GetCellEQByWealth / 0x98 GetCellHQByWealth).
    virtual void LoadString(std::uint32_t group, std::uint32_t instance, cIGZString& out) { (void)group; (void)instance; out.AssignFromCString(""); }
    virtual bool CellQuality(cISC4BuildingOccupant* building, int wealth, float& education, float& health) { (void)building; (void)wealth; education = health = 0.0f; return false; }
    // ---- the dispatch tool ----
    virtual void Listen(cIGZMessageTarget2* target, std::uint32_t type, bool on) = 0;            // SL::spMS2 0x14 / 0x18
    // The pylon under the point: spRenderer vslot 0x100 with cMySimPylonFilter, QI 0xc9b6d7d6 (one reference), or null.
    virtual cISC4PylonOccupant* PickPylon(int x, int y) = 0;
    virtual bool PickTerrain(int x, int y, float out[3]) = 0;                                   // spView3D vslot 0x90(x, y, out, 0)
    virtual float GroundAltitude(float x, float z) = 0;                                         // spCity 0x150 GetTerrain -> 0x30 GetAltitude
    virtual void ProjectToScreen(const float xyz[3], float& x, float& y) = 0;                   // SC4ViewUtilities::ProjectPointToViewportCoordinates2D
    virtual void ClearCursorText(std::uint32_t id) = 0;                                         // spView3D vslot 0xa4
    virtual void RemoveAllTools() = 0;                                                          // spView3D vslot 0x6c(0)
    virtual void PostMessage(std::uint32_t type, std::uint32_t data1, cIGZUnknown* object) = 0;  // SC4PostMessage2(type, data1, 0, 0, 0, object)
};
IMySimToolHost* MySimToolHost();
void SetMySimToolHost(IMySimToolHost* host);

// The shared half of the three tools (the original repeats it in each).
class cSC4MySimBuildingTool : public cSC4ViewInputControl {
public:
    bool Init() override;                                                   // SetCursor(kMySimToolCursor), base Init
    bool Shutdown() override;
    bool ShouldStack() override { return false; }
    bool OnKeyDown(std::uint32_t key, std::uint32_t modifiers) override;   // Escape ends the tool
    bool OnMouseExit() override;                                           // hides the portraits
    bool OnMouseMove(int x, int y, std::uint32_t modifiers) override;
    cISC4BuildingOccupant* Target() const { return target_.get(); }
    // Port (built-in mod "simthread"): the tool works on the city; its windows are the main thread's, told by replies in their order (OnUi).
    bool HoverOnSimThread() override { return true; }
    bool PressOnSimThread() override { return true; }
    bool KeysOnSimThread() override { return true; }
    bool StacksOnSimThread() override { return true; }
    bool TakesKeyOnSimThread(std::uint32_t key, std::uint32_t) override { return key == 0x1b; }

protected:
    bool IsCurrentControl();                                               // spView3D vslot 0x60 == this
    // The tool's own test of a finished building (completion 100%) under the pointer; `wealth` is the lot wealth the
    // callout shows.
    virtual bool Accepts(cISC4BuildingOccupant* building, int& wealth) = 0;
    virtual bool ForHome() const { return true; }
    void ClearTarget();                                                    // the saved highlight back, no target
    // The callout over a target: its skin, the meter (below 0 for none) and the text (the title is the building's name).
    virtual void CalloutContent(cISC4BuildingOccupant* building, int wealth, std::uint32_t& skin, float& meter, cRZString& text);
    void MakeUi(cSC4MySim* sim);                                           // Init(cSC4MySim*)'s windows

    cRZAutoRefCount<cISC4BuildingOccupant> target_;   // +0x2c
    std::uint32_t savedHighlight_ = 0;                // +0x30
    cSC4MySimAgentSimulator* agents_ = nullptr;       // +0x34 (the city keeps it)
    std::shared_ptr<IMySimToolUi*> ui_;               // +0x38 / +0x3c / +0x40 (port: what is in it is the main thread's)
    template <class Call>
    void OnUi(Call call) {
        if (ui_) platform::ToolReplyQueue().Make([ui = ui_, call = std::move(call)] { if (*ui) call(**ui); });
    }
};

class cSC4MySimInputControlMoveIn final : public cSC4MySimBuildingTool {
public:
    using cSC4MySimBuildingTool::Init;
    bool Init(cSC4MySim* sim);                                             // i386 0x0048764e
    bool Shutdown() override;                                              // i386 0x00486ccc
    bool OnMouseDownL(int x, int y, std::uint32_t modifiers) override;     // i386 0x00486c7e

private:
    bool Accepts(cISC4BuildingOccupant* building, int& wealth) override;
    cISC4MySim* sim_ = nullptr;                                            // +0x28 (counted)
};

class cSC4MySimInputControlChangeHouse final : public cSC4MySimBuildingTool {
public:
    using cSC4MySimBuildingTool::Init;
    bool Init(cSC4MySim* sim);                                             // i386 0x00484198
    bool Shutdown() override;                                              // i386 0x00483814
    bool OnMouseDownL(int x, int y, std::uint32_t modifiers) override;     // i386 0x00483796

private:
    bool Accepts(cISC4BuildingOccupant* building, int& wealth) override;
    cRZAutoRefCount<cSC4MySim> sim_;                                       // +0x28
};

class cSC4MySimInputControlChangeJob final : public cSC4MySimBuildingTool {
public:
    using cSC4MySimBuildingTool::Init;
    bool Init(cSC4MySim* sim);                                             // i386 0x00484adc
    bool Shutdown() override;                                              // i386 0x00484982
    bool OnMouseDownL(int x, int y, std::uint32_t modifiers) override;     // i386 0x00484932

private:
    bool Accepts(cISC4BuildingOccupant* building, int& wealth) override;
    bool ForHome() const override { return false; }
    void CalloutContent(cISC4BuildingOccupant* building, int wealth, std::uint32_t& skin, float& meter, cRZString& text) override;
    cRZAutoRefCount<cSC4MySim> sim_;                                       // +0x28
};

// cSC4MySimInputControlDispatch (i386 0x00485ace..0x00486be0): the MySim's call box. Pointing at a call box of a MySim shows
// it as hovered (UI state); a click on one makes its MySim the tool's (the old one's tool session ends), locks it while
// dragged and, as a double click (within 500 ms), sends message 0x8bbbd22a(1) for the MySim. Dragging places the box on the
// ground where the MySim may go (DispatchToolCanDispatch); a click on the ground puts the MySim's box there. Escape and the
// other keys pass to the view.
class cSC4MySimInputControlDispatch final : public cSC4ViewInputControl, public cIGZMessageTarget2, public platform::HeardInTurn {
public:
    explicit cSC4MySimInputControlDispatch(cSC4MySim* sim);                // i386 0x00486278
    ~cSC4MySimInputControlDispatch() override;
    bool QueryInterface(std::uint32_t iid, void** out) override;           // i386 0x00485b60
    std::uint32_t AddRef() override { return ++refCount_; }
    std::uint32_t Release() override;
    bool DoMessage(cIGZMessage2* message) override;                        // i386 0x00485e66

    bool Init() override;                                                  // i386 0x00485fec
    bool Shutdown() override;                                              // i386 0x00486102
    bool OnKeyDown(std::uint32_t key, std::uint32_t modifiers) override;   // i386 0x00485ace
    bool OnMouseDownL(int x, int y, std::uint32_t modifiers) override;     // i386 0x00486510
    bool OnMouseMove(int x, int y, std::uint32_t modifiers) override;      // i386 0x00486986
    bool HoverOnSimThread() override { return true; }
    bool PressOnSimThread() override { return true; }
    bool KeysOnSimThread() override { return true; }
    bool StacksOnSimThread() override { return true; }

private:
    bool PickPylonOccupant(int x, int y, cISC4PylonOccupant*& out);        // i386 0x00485c34 (out counted)
    void SetHoverPylon(cISC4PylonOccupant* pylon);                         // i386 0x00485da4
    bool SetNewMySim(cSC4MySim* sim);                                      // i386 0x00485bf8
    bool LocationIsOKForDispatch(const float* xyz);                        // i386 0x00485e32
    void CalculateDragPylonOffset(cISC4PylonOccupant* pylon, int x, int y);   // i386 0x00485af4
    cISC4PylonOccupant* MySimPylon();                                      // the MySim's vslot 0x180 DispatchToolGetPylon

    bool dragOK_ = false;                          // +0x30
    int dragOffsetX_ = 0, dragOffsetY_ = 0;        // +0x34 / +0x38
    cRZTimer clickTimer_{cRZTimer::kMilliseconds};   // +0x3c
    std::uint32_t defaultCursor_ = 0;              // +0x50
    cISC4PylonOccupant* hover_ = nullptr;          // +0x54 (counted)
    bool active_ = false;                          // +0x64
    cSC4MySim* sim_ = nullptr;                     // +0x6c (counted)
    cS3DVector3 dragStart_{0.0f, 0.0f, 0.0f};      // +0x70
    std::int32_t dragStartState_ = 0;              // +0x7c
};

}  // namespace sc4
