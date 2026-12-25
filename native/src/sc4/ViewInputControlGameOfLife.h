// cSC4ViewInputControlGameOfLife (Mac i386 0x002381bc..0x00238b88, 0x006d4972..0x006d4a3e): the GOL cheat's tool. It lays a
// game of life (cSC4GameOfLifeSimulator) over the city, one life cell per city cell, shows the live cells as marked cells
// (SC4MarkedCellView: green, over water, through the depth buffer) and steps the game on every animation tick. The left
// button draws cells (or erases them when the press landed on a live one) and keeps drawing while dragged; C, Delete and
// Backspace clear the board, R randomizes it.
// Layout (i386, 0x80 bytes): cSC4ViewInputControl, +0x28 cIGZMessageTarget2, +0x2c terrain (referenced), +0x30 cell size,
// +0x34 its inverse, +0x38 / +0x3c the last cell drawn, +0x40 the simulator, +0x64 the marked-cell view, +0x68 the marked
// cells (std::vector<SC4Point<int>>), +0x74 a string (group 0x6a231eaa instance 0x4a56b5fb) loaded by Init and never used.
//
// Quirks kept:
//  * The step runs on every animation tick (the tick manager's flags 0xff), so its speed follows the frame rate.
//  * The cell size comes from the terrain (CellWidth) but the cell inverse is 1 / CellWidth: a pick at x metres lands in cell
//    x / CellWidth, so with 16 m cells the board matches the city cells.
//  * Update clears the marked cells before the step and the cell-on callback adds them back one by one; the full refresh
//    (RefreshMarkedCellView) only runs after a mouse edit, a clear or a randomize.
#pragma once
#include <cstdint>
#include <vector>

#include "gz/cIGZMessage2.h"
#include "rz/cRZString.h"
#include "sc4/GameOfLifeSimulator.h"
#include "sc4/ViewInputControl.h"
#include "sc4/WinMapView.h"

namespace sc4 {

constexpr std::uint32_t kGameOfLifeToolId = 0x69701127;
constexpr std::uint32_t kGameOfLifeMessageTargetId = 0x452294aa;

// Everything outside the object, one method per original call.
class IGameOfLifeHost {
public:
    virtual ~IGameOfLifeHost() = default;
    // SL::spTerrain (+0x2c): vslot 0x18 CellWidth, 0x1c CellCountX, 0x20 CellCountZ; 0x108 GetView()->0x28
    // SetAutomaticCellCursorUpdateStatus.
    virtual float TerrainCellWidth() = 0;
    virtual std::uint32_t TerrainCellCountX() = 0;
    virtual std::uint32_t TerrainCellCountZ() = 0;
    virtual void SetAutomaticCellCursorUpdate(bool on) = 0;
    // new SC4MarkedCellView (0x50 bytes) + AddRef; SL::spRenderer vslot 0x80 (view, list 5, priority 1000) / 0x84; the
    // view's Release.
    virtual IWinMapViewMarkedCells* CreateMarkedCells() = 0;
    virtual void AddMarkedCellsView(IWinMapViewMarkedCells* cells) = 0;
    virtual void RemoveMarkedCellsView(IWinMapViewMarkedCells* cells) = 0;
    virtual void ReleaseMarkedCells(IWinMapViewMarkedCells* cells) = 0;
    // SL::ATM() vslots 0x14 / 0x18: the animation ticks (flags 0xff) for the control's message target.
    virtual void AddTickTarget(cIGZMessageTarget2* target, std::uint32_t flags) = 0;
    virtual void RemoveTickTarget(cIGZMessageTarget2* target, std::uint32_t flags) = 0;
    // The view (+0x1c) vslot 0x90 PickTerrain(x, y, out, useWater) and vslot 0xa4 ClearCursorText(id).
    virtual bool PickTerrain(int x, int y, float out[3], bool useWater) = 0;
    virtual void ClearCursorText(std::uint32_t id) = 0;
    // SC4LoadString(out, group, instance, null).
    virtual void LoadString(std::uint32_t group, std::uint32_t instance, cRZString& out) = 0;
};
IGameOfLifeHost* GameOfLifeHost();
void SetGameOfLifeHost(IGameOfLifeHost* host);

class cSC4ViewInputControlGameOfLife final : public cSC4ViewInputControl, public cIGZMessageTarget2 {
public:
    cSC4ViewInputControlGameOfLife();                                    // @ 0x00238b88
    ~cSC4ViewInputControlGameOfLife() override;                         // @ 0x006d49cc / 0x006d4a3e

    bool QueryInterface(std::uint32_t iid, void** out) override;         // @ 0x002381bc (+ thunk 0x006d49b8)
    std::uint32_t AddRef() override;                                     // @ 0x006d497c (+ thunk 0x006d4972)
    std::uint32_t Release() override;                                    // @ 0x006d4990 (+ thunk 0x006d4986)
    bool DoMessage(cIGZMessage2* message) override;                      // @ 0x00238566 (+ thunk 0x006d49c2)

    bool Init() override;                                                // @ 0x0023882a
    bool Shutdown() override;                                            // @ 0x00238660
    bool OnKeyDown(std::uint32_t key, std::uint32_t modifiers) override;   // @ 0x002387b6
    bool OnKeyUp(std::uint32_t key, std::uint32_t modifiers) override;     // @ 0x00238286
    bool OnMouseDownL(int x, int y, std::uint32_t modifiers) override;     // @ 0x00238a0c
    bool OnMouseUpL(int x, int y, std::uint32_t modifiers) override;       // @ 0x002382ae
    bool OnMouseMove(int x, int y, std::uint32_t modifiers) override;      // @ 0x00238aca

    bool HoverOnSimThread() override { return true; }
    bool PressOnSimThread() override { return true; }
    bool KeysOnSimThread() override { return true; }
    bool TakesKeyOnSimThread(std::uint32_t key, std::uint32_t) override { return key == 0x43 || key == 0x2e || key == 8 || key == 0x52; }
    bool StacksOnSimThread() override { return true; }
    bool CapturesOnPress() override { return true; }

    void Update();                                                       // @ 0x00238540
    void RefreshMarkedCellView();                                        // @ 0x0023872a
    static void StaticCellOnFunction(int x, int z, void* context);       // @ 0x006d499a

    const cSC4GameOfLifeSimulator& Simulator() const { return simulator_; }
    std::size_t MarkedCellCount() const { return markedCells_.size(); }

private:
    void Paint(int cellX, int cellZ);   // the shared body of OnMouseDownL / OnMouseMove

    bool terrainHeld_ = false;                    // +0x2c (the port asks the host instead of holding the terrain)
    float cellSize_ = 1.0f;                       // +0x30
    float inverseCellSize_ = 1.0f;                // +0x34
    int lastX_ = -1, lastZ_ = -1;                 // +0x38, +0x3c
    cSC4GameOfLifeSimulator simulator_;           // +0x40
    IWinMapViewMarkedCells* markedCellView_ = nullptr;   // +0x64
    std::vector<WinMapCell> markedCells_;         // +0x68
    cRZString tipText_;                           // +0x74
};

}  // namespace sc4
