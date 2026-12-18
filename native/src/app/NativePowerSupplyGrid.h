// The power simulator's supply grid (cSC4SimGrid<uint8>, type 0x49b9e602) as the native host keeps it: 0 not wired, 1 wired,
// 2 powered per cell. cSC4PowerSimulator::Init (Mac 0x10020ebb1) creates it for a city that was not read from a file; Read
// (0x10020fc48) takes the file's reference as it is. A city the port saved before its first power pass used to carry a null
// reference here, which the original's UpdatePoweredLots (0x10021425b) calls through without a check.
#pragma once
#include <cstdint>

#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "sc4/DBSegment.h"
#include "sc4/cSC4SimGrid.h"

namespace native {

class PowerSupplyGrid {
public:
    sc4::cSC4SimGrid<std::uint8_t>* Get() const { return grid_; }

    // Init's grid: the city's cells (tract size 1), instance 0x49d5bc86 (Windows 0x006f03b0 / Mac 0x00184be4: grid slot 0x18),
    // zeroed. Kept when there is one already (the file brought it). A file that carries a null reference gets one too: an OCB
    // tolerance, since the original would keep the null and crash at its first powered-state change.
    void Ensure(int cityCellsX) {
        if (grid_ || cityCellsX <= 0) return;
        grid_ = new sc4::cSC4SimGrid<std::uint8_t>();
        grid_->AddRef();
        grid_->Init();
        grid_->SetTractSize(1);
        grid_->SetInstanceID(0x49d5bc86);
        grid_->SetTractValues(0);
    }
    void Release() {
        if (grid_) grid_->Release();
        grid_ = nullptr;
    }
    // Never a null reference: a city saved before its first power pass still gets its (zeroed) grid.
    void Write(cIGZOStream& stream, int cityCellsX) {
        Ensure(cityCellsX);
        sc4::SC4WriteGZSerializable(stream, grid_ ? static_cast<const cIGZUnknown*>(static_cast<cIGZSerializable*>(grid_)) : nullptr);
    }
    // The file's grid as it is (a null one stays null until the city's Init, or the first supply value, creates it).
    bool Read(cIGZIStream& stream) {
        Release();
        void* raw = nullptr;
        const bool ok = sc4::SC4ReadGZSerializable(stream, sc4::kGZIID_cIGZSerializableSimGrid, &raw, false);   // the serializable view
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        grid_ = serializable ? dynamic_cast<sc4::cSC4SimGrid<std::uint8_t>*>(serializable) : nullptr;
        if (serializable && !grid_) serializable->Release();
        return ok;
    }

private:
    sc4::cSC4SimGrid<std::uint8_t>* grid_ = nullptr;
};

}  // namespace native
