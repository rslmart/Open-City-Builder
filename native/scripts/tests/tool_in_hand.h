// A real tool in hand for a test without a city view: the bulldozer over a building, whose saved record has the highlight that a hover gives it.
#pragma once
#include <cstdint>
#include <vector>

#include "fake_winmgr.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZOStream.h"
#include "sc4/Occupant.h"
#include "sc4/ViewInputControlDemolish.h"

struct ToolInHand final : sc4::IViewInputHost, sc4::IDemolishToolHost {
    ToolInHand() {
        sc4::SetViewInputHost(this);
        sc4::SetDemolishToolHost(this);
        building.AddRef();
        tool->Init();
    }
    ~ToolInHand() override {
        tool->Shutdown();
        sc4::SetViewInputHost(nullptr);
        sc4::SetDemolishToolHost(nullptr);
    }
    void Hover() { tool->OnMouseMove(1, 1, 0); }
    std::vector<std::uint8_t> Record() const {
        struct Bytes final : cRZOStream {
            Bytes() : cRZOStream(true) {}
            std::vector<std::uint8_t> bytes;
            void Flush() override {}
            bool GetError() const override { return false; }
            bool SetVoid(const void* data, std::uint32_t size) override {
                const auto* from = static_cast<const std::uint8_t*>(data);
                bytes.insert(bytes.end(), from, from + size);
                return true;
            }
        } stream;
        building.Write(stream);
        return stream.bytes;
    }
    // What the city view does with it around an auto save (cSC4View3DWin::PutToolsAside, TakeToolsBack).
    std::vector<sc4::cSC4ViewInputControl*> PutAside() {
        tool->OnMouseExit();
        tool->Deactivate();
        tool->Shutdown();
        return {tool.get()};
    }
    static void TakeBack(const std::vector<sc4::cSC4ViewInputControl*>& aside) {
        for (sc4::cSC4ViewInputControl* control : aside) control->Init(), control->Activate();
    }

    FakeMgr manager;
    sc4::cSC4Occupant building;
    cRZAutoRefCount<sc4::cSC4ViewInputControlDemolish> tool{new sc4::cSC4ViewInputControlDemolish()};

    sc4::IViewInputView* View3D() override { return nullptr; }
    cIGZWinMgr* WindowManager() override { return &manager; }
    void PlaySound(int, std::uint32_t) override {}
    sc4::cISC4Occupant* Found() { return building.AddRef(), &building; }
    bool begun = false;   // Init was here and no Shutdown since: only then it finds a cell
    bool PickCell(int, int, int& x, int& z, float[3]) override { return x = z = 0, begun; }
    void CreateMarkedCells() override { begun = true; }
    void DestroyMarkedCells() override { begun = false; }
    sc4::cISC4Occupant* PickOccupant(int, int, bool&) override { return Found(); }
    bool OccupantCells(sc4::cISC4Occupant*, sc4::DemolitionCellRect&) override { return false; }
    void OccupantPosition(sc4::cISC4Occupant*, float[3]) override {}
    sc4::cSC4Lot* LotAt(int, int) override { return nullptr; }
    sc4::cISC4Occupant* LotBuilding(sc4::cSC4Lot*) override { return nullptr; }
    sc4::cISC4Occupant* NetworkOccupantAt(int, int) override { return Found(); }
    std::uint32_t Highlight(sc4::cISC4Occupant*) override { return static_cast<std::uint32_t>(building.GetHighlight()); }
    void SetHighlight(sc4::cISC4Occupant*, std::uint32_t highlight) override { building.SetHighlight(static_cast<int>(highlight), false); }
    bool DemolishRegion(bool, const sc4::DemolitionRegion&, std::int64_t*, sc4::cISC4Occupant*, int, int) override { return true; }
    bool DemolishOccupant(bool, sc4::cISC4Occupant*, std::int64_t*) override { return true; }
    void PayFromFunds(std::int64_t) override {}
    void SetCostIndicator(std::int64_t) override {}
    void ClearCostIndicator(bool) override {}
    void MarkCells(const sc4::DemolitionRegion&, bool) override {}
    void ClearMarkedCells() override {}
};
