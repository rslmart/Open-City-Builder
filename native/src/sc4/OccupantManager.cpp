#include "platform/CityLock.h"
#include "sc4/OccupantManager.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <iterator>
#include <unordered_map>

#include "sc4/BuildingOccupant.h"   // kOccupantTypeBuilding
#include "sc4/CellKey.h"
#include "sc4/FloraOccupant.h"   // kOccupantTypeFlora
#include "sc4/SCPropertyHelp.h"

// The coordinate conversions reproduce the original's float arithmetic step by step.
#pragma clang fp contract(off)

namespace sc4 {

namespace {
// round-to-nearest-even through the 1.5 * 2^23 trick the original uses
int RoundMagic(float v) {
    float biased = v + 12582912.0f;
    std::int32_t bits;
    std::memcpy(&bits, &biased, sizeof bits);
    return bits - 0x4b400000;
}
}  // namespace

// ---- filters ---------------------------------------------------------------------------------------
bool cSC4OccupantFilter::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZSerializable) *out = static_cast<cIGZSerializable*>(this);
    else if (iid == 1 || iid == kGZIID_cISC4OccupantFilter) *out = static_cast<cISC4OccupantFilter*>(this);
    else return false;
    AddRef();
    return true;
}
std::uint32_t cSC4OccupantFilter::Release() {
    if (refCount_ > 1) return --refCount_;
    delete this;
    return 0;
}
bool cSC4OccupantFilter::Write(cIGZOStream& s) const { s.SetUint16(3); return !s.GetError(); }
bool cSC4OccupantFilter::Read(cIGZIStream& s) {
    std::uint16_t v = 0;
    s.GetUint16(v);
    return v == 3 && !s.GetError();
}
bool cSC4OccupantTypeFilter::Write(cIGZOStream& s) const {
    s.SetUint16(3);
    s.SetUint16(3);
    if (!s.GetError()) s.SetUint32(type_);
    return !s.GetError();
}
bool cSC4OccupantTypeFilter::Read(cIGZIStream& s) {
    std::uint16_t v = 0;
    s.GetUint16(v);
    if (v != 3) return false;
    s.GetUint16(v);
    if (v == 3 && !s.GetError()) s.GetUint32(type_);
    return !s.GetError();
}
bool cSC4DefaultOccupantFilter::Write(cIGZOStream& s) const {
    s.SetUint16(3);
    s.SetUint16(3);
    return !s.GetError();
}
bool cSC4DefaultOccupantFilter::Read(cIGZIStream& s) {
    std::uint16_t v = 0;
    s.GetUint16(v);
    if (v != 3) return false;
    s.GetUint16(v);
    return v == 3 && !s.GetError();
}
bool cSC4DefaultOccupantFilter::IsOccupantIncluded(cISC4Occupant* occupant) {
    bool included = true;
    void* raw = nullptr;
    if (occupant->QueryInterface(0x4a10afc2, &raw)) { static_cast<cIGZUnknown*>(raw)->Release(); included = false; }
    if (occupant->QueryInterface(0x8a139184, &raw)) { static_cast<cIGZUnknown*>(raw)->Release(); included = false; }
    if (occupant->IsOccupantGroup(0x4217) || occupant->IsOccupantGroup(0x4208) || occupant->IsOccupantGroup(0x421d))
        return false;
    if (!included) return false;
    return IsPropertyHolderIncluded(occupant->AsPropertyHolder());
}
bool cSC4DefaultOccupantFilter::IsPropertyHolderIncluded(cISCPropertyHolder* holder) {
    if (holder->HasProperty(0x49512a09) || holder->HasProperty(0x8a15f1bd)) return false;
    bool flagged = false;
    cSCPropertyHelp::GetPropertyValue(holder, 0xcaa45670, flagged);
    return !flagged;
}

// ---- lifetime ----------------------------------------------------------------------------------------
cSC4OccupantManager::~cSC4OccupantManager() {
    for (auto& column : grid_)
        for (Cell* cell : column) delete cell;
}

std::uint32_t cSC4OccupantManager::AddRef() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    return ++refCount_;
}

std::uint32_t cSC4OccupantManager::Release() {
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    if (refCount_ < 2) {
        lock.unlock();
        Shutdown();
        delete this;
        return 0;
    }
    return --refCount_;
}

bool cSC4OccupantManager::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == kGZIID_cIGZSerializable) *out = static_cast<cIGZSerializable*>(this);
    else if (iid == kGZIID_cIGZMessageTarget2) *out = static_cast<cIGZMessageTarget2*>(this);
    else if (iid == 1 || iid == kGZIID_cISC4OccupantManager) *out = static_cast<cISC4OccupantManager*>(this);
    else return false;
    AddRef();
    return true;
}

bool cSC4OccupantManager::Init() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) {
        initialized_ = true;
        if (!filter_) {
            filter_ = new cSC4OccupantTypeFilter();
            filter_->AddRef();
        }
        if (grid_.empty()) {
            const int side = SideFor(cellsX_, cellsZ_);   // Windows 0x004a18e0: 0xc0 x 0xc0
            grid_.assign(std::size_t(side), std::vector<Cell*>(std::size_t(side), nullptr));
        } else {   // grid came from a save: let every occupant (re)initialise
            if (SideFor(cellsX_, cellsZ_) > kWorldCells && !ListsMatchBoxes()) RefileGrid();
            IterateOccupants(&InitOccupantCallback, this, nullptr, nullptr, std::uint32_t{0});
        }
    }
    return true;
}

bool cSC4OccupantManager::Shutdown() {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (initialized_) {
        RemoveOccupants(static_cast<cISC4OccupantFilter*>(nullptr), true, 0);
        if (filter_) {
            filter_->Release();
            filter_ = nullptr;
        }
        initialized_ = false;
    }
    return true;
}

bool cSC4OccupantManager::SetCitySize(float x, float z) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (initialized_) return false;
    sizeX_ = x;
    sizeZ_ = z;
    cellsX_ = static_cast<int>(x * 0.015625f);
    cellsZ_ = static_cast<int>(z * 0.015625f);
    standardX_ = static_cast<int>(x * 0.0625f);
    standardZ_ = static_cast<int>(z * 0.0625f);
    return true;
}

bool cSC4OccupantManager::DoMessage(cIGZMessage2* message) {
    message->GetType();
    return true;
}

// ---- coordinate conversions ---------------------------------------------------------------------------
void cSC4OccupantManager::GetOccupantManagerCellBounds(int& x0, int& z0, int& x1, int& z1) const {
    x0 = z0 = 0x40;
    x1 = cellsX_ + 0x3f;
    z1 = cellsZ_ + 0x3f;
}
void cSC4OccupantManager::WorldCellToStandardCityCell(int x, int z, int& ox, int& oz) const {
    // (sic) the original ignores the first argument for ox and multiplies the output's old value for oz
    ox = z * 4 - 0x100;
    oz = oz << 2;
    (void)x;
}
void cSC4OccupantManager::StandardCityCellToWorldCell(int x, int z, int& ox, int& oz) const {
    ox = ((x + static_cast<int>(static_cast<std::uint32_t>(x >> 31) >> 30)) >> 2) + 0x40;
    oz = ((z + static_cast<int>(static_cast<std::uint32_t>(z >> 31) >> 30)) >> 2) + 0x40;
}
void cSC4OccupantManager::WorldCellToPosition(int x, int z, float& px, float& pz) const {
    px = static_cast<float>(x * 0x40 - 0x1000);
    pz = static_cast<float>(z * 0x40 - 0x1000);
}
void cSC4OccupantManager::PositionToWorldCell(float px, float pz, int& x, int& z) const {
    float vx = (px + 4096.0f) * 0.015625f;
    vx = vx + -0.499f;
    float vz = (pz + 4096.0f) * 0.015625f;
    vz = vz + -0.499f;
    x = RoundMagic(vx);
    z = RoundMagic(vz);
}
void cSC4OccupantManager::OccupantManagerCellToPosition(int x, int z, float& px, float& pz) const {
    px = static_cast<float>(x << 6);
    pz = static_cast<float>(z << 6);
}
void cSC4OccupantManager::PositionToOccupantManagerCell(float px, float pz, int& x, int& z) const {
    float vx = px * 0.015625f;
    vx = vx + -0.499f;
    float vz = pz * 0.015625f;
    vz = vz + -0.499f;
    x = RoundMagic(vx);
    z = RoundMagic(vz);
}
void cSC4OccupantManager::StandardCityCellToPosition(int x, int z, float& px, float& pz) const {
    px = static_cast<float>(x << 4);
    pz = static_cast<float>(z << 4);
}
void cSC4OccupantManager::PositionToStandardCityCell(float px, float pz, int& x, int& z) const {
    auto floorCell = [](float p) {
        const float scaled = p * 0.0625f;
        const float biased = scaled + -0.5f;
        const int rounded = RoundMagic(biased);
        const int next = rounded + 1;
        if (std::isnan(scaled)) return rounded;
        return scaled == static_cast<float>(next) ? next : rounded;
    };
    x = floorCell(px);
    z = floorCell(pz);
}

// ---- grid access ----------------------------------------------------------------------------------------
cSC4OccupantManager::Cell* cSC4OccupantManager::CellAt(int x, int z) const {
    platform::AssertNotPreparing("cSC4OccupantManager::CellAt");
    if (x < 0 || z < 0 || x >= static_cast<int>(grid_.size()) || z >= static_cast<int>(grid_[x].size())) return nullptr;
    return grid_[x][z];
}

cSC4OccupantManager::Cell* cSC4OccupantManager::CellAtClamped(int x, int z, bool create) {
    platform::AssertNotPreparing("cSC4OccupantManager::CellAtClamped");
    if (grid_.empty()) return nullptr;
    x = ClampCell(x);
    z = ClampCell(z);
    Cell*& cell = grid_[x][z];
    if (!cell && create) cell = new Cell();
    return cell;
}

bool cSC4OccupantManager::IsCellEmpty(int x, int z) const {
    if (static_cast<unsigned>(x) >= unsigned(Side()) || static_cast<unsigned>(z) >= unsigned(Side())) return true;
    const Cell* cell = CellAt(x, z);
    return !cell || cell->empty();
}

// An occupant's type is set by its class's constructor and by its own record, read before Init lets any query through: it is
// the same for as long as a cell lists the occupant.
static bool IsBuildingNode(std::uintptr_t node) {
    return reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1})->GetType() == kOccupantTypeBuilding;
}

void cSC4OccupantManager::AddToCell(Cell& cell, std::uintptr_t tagged) {
    cell.push_back(tagged);
    if (cell.buildingsListed && IsBuildingNode(tagged)) cell.buildings.push_back(tagged);
}

const cSC4OccupantManager::Nodes& cSC4OccupantManager::NodesFor(Cell& cell, const cISC4OccupantFilter* f) const {
    if (!f || f != filter_ || filter_->GetTypeFilter() != kOccupantTypeBuilding) return cell;
    if (!cell.buildingsListed) {
        std::copy_if(cell.begin(), cell.end(), std::back_inserter(cell.buildings), IsBuildingNode);
        cell.buildingsListed = true;
    }
    return cell.buildings;
}

bool cSC4OccupantManager::EraseFromCell(int x, int z, cISC4Occupant* occupant) {
    Cell* cell = CellAt(x, z);
    if (!cell) return false;
    for (auto it = cell->begin(); it != cell->end(); ++it) {
        if ((*it & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant)) {
            cell->erase(it);
            const auto building = std::find_if(cell->buildings.begin(), cell->buildings.end(), [occupant](std::uintptr_t node) {
                return (node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant);
            });
            if (building != cell->buildings.end()) cell->buildings.erase(building);
            if (cell->empty()) {
                delete cell;
                grid_[x][z] = nullptr;
            }
            return true;
        }
    }
    return false;
}

// Occupant bounding cells: the box is inset by 0.1 when wider than one metre so edge-touching boxes
// do not spill into the neighbouring cell.
void cSC4OccupantManager::ComputeCells(cISC4Occupant* occupant, std::uint16_t cells[4]) const {
    float lo[3], hi[3];
    occupant->GetBoundingBox(lo, hi);
    if (1.0f < hi[0] - lo[0]) { lo[0] = lo[0] + 0.1f; hi[0] = hi[0] + -0.1f; }
    if (1.0f < hi[2] - lo[2]) { lo[2] = lo[2] + 0.1f; hi[2] = hi[2] + -0.1f; }
    int x, z;
    PositionToWorldCell(lo[0], lo[2], x, z);
    // Port: the original keeps each cell in a byte. A grid up to 256 cells keeps exactly those values (a cell outside 0..255
    // wraps, as there); a wider grid (a 1024-cell city) keeps 16 bits, clamped to the grid as the cell lists are.
    const bool bytes = Side() <= 0x100;
    const auto cell = [&](int v) { return bytes ? std::uint16_t(std::uint8_t(v)) : std::uint16_t(ClampCell(v)); };
    cells[0] = cell(x);
    cells[1] = cell(z);
    PositionToWorldCell(hi[0], hi[2], x, z);
    cells[2] = cell(x);
    cells[3] = cell(z);
}

// The occupant's copy of its cells. The original's byte 0xff in the first means "not set" (GetOccupantManagerBBox answers
// false); the occupant keeps 16 bits and 0xffff for that, so a byte grid's 0xff is stored as it.
void cSC4OccupantManager::StoreCells(cISC4Occupant* occupant, const std::uint16_t cells[4]) const {
    std::uint16_t stored[4] = {cells[0], cells[1], cells[2], cells[3]};
    if (Side() <= 0x100 && stored[0] == 0xff) stored[0] = 0xffff;
    occupant->SetOccupantManagerBBox(stored);
}

static std::uintptr_t Tagged(cISC4Occupant* o, const std::uint16_t c[4]) {
    const bool single = c[0] >= c[2] && c[3] <= c[1];
    return reinterpret_cast<std::uintptr_t>(o) + (single ? 1 : 0);
}

// ---- insert / remove / move --------------------------------------------------------------------------------
bool cSC4OccupantManager::InsertOccupant(cISC4Occupant* occupant, std::uint32_t data) {
    platform::AssertCityOwner("cSC4OccupantManager::InsertOccupant");
    if (!occupant || occupant->IsFlagSet(1)) return false;
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    occupant->AddRef();
    occupant->Init();
    if (!occupant->AsPropertyHolder() || grid_.empty()) {
        lock.unlock();
        occupant->Release();
        return false;
    }
    std::uint16_t cells[4];
    ComputeCells(occupant, cells);
    StoreCells(occupant, cells);
    const std::uintptr_t tagged = Tagged(occupant, cells);
    bool checkDuplicate = true;
    for (int x = cells[0]; x <= cells[2]; ++x) {
        for (int z = cells[1]; z <= cells[3]; ++z) {
            Cell* cell = GetOccupantListNoClip(x, z, true);   // Windows 0x0049ef60 indexes the grid unclamped (null only off the grid)
            if (!cell) continue;
            if (checkDuplicate) {
                for (std::uintptr_t node : *cell) {
                    if ((node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant)) {
                        lock.unlock();
                        occupant->Release();
                        return false;     // already inserted
                    }
                }
                checkDuplicate = false;
            }
            AddToCell(*cell, tagged);
        }
    }
    // Port: an occupant no cell took (a box off the grid) is not inserted. Flag 1 must mean "listed in the grid": RemoveOccupant
    // gives back the grid's reference only for an occupant it finds there.
    if (checkDuplicate) {
        lock.unlock();
        occupant->Release();
        return false;
    }
    lock.unlock();
    occupant->SetFlag(1);
    occupant->PostOccupantMessage(kMessageOccupantInserted, data);
    return true;
}

bool cSC4OccupantManager::RemoveOccupant(cISC4Occupant* occupant, bool shutdown, std::uint32_t data) {
    platform::AssertCityOwner("cSC4OccupantManager::RemoveOccupant");
    if (!occupant) return false;
    occupant->AddRef();
    bool removed = false;
    if (occupant->IsFlagSet(1)) {
        std::unique_lock<std::recursive_mutex> lock(mutex_);
        std::uint16_t cells[4];
        bool boxed = false;
        if (occupant->AsPropertyHolder() && occupant->GetOccupantManagerBBox(cells)) {
            boxed = true;
            for (int x = cells[0]; x <= cells[2]; ++x)
                for (int z = cells[1]; z <= cells[3]; ++z)
                    if (EraseFromCell(x, z, occupant)) removed = true;
        }
        lock.unlock();
        if (removed) {
            occupant->PostOccupantMessage(kMessageOccupantRemovedFromManager, data);
            occupant->ClearFlag(1);
            occupant->Release();     // the grid's reference
        } else if (boxed) {
            // Port (deviation): the original (0x100247be0) releases the grid's reference whether or not a cell listed the
            // occupant. A save can flag an occupant as in the manager that its grid does not list (Open City Builder saved
            // vehicles so); the grid took no reference for it on load, and releasing one freed the object while the
            // serializer still held it (exit 139 in cSC4COMSerializer::Close). Such an occupant only loses its flag.
            occupant->ClearFlag(1);
        }
    }
    if (shutdown) occupant->Shutdown();
    occupant->Release();
    return removed;
}

bool cSC4OccupantManager::RemoveOccupants(int type, bool shutdown, std::uint32_t data) {
    TypeFilter(static_cast<std::uint32_t>(type));
    return RemoveOccupants(static_cast<cISC4OccupantFilter*>(filter_), shutdown, data);
}

cSC4OccupantTypeFilter* cSC4OccupantManager::TypeFilter(std::uint32_t type) {
    if (filter_) filter_->SetType(type);
    return filter_;
}

bool cSC4OccupantManager::RemoveOccupants(cISC4OccupantFilter* filter, bool shutdown, std::uint32_t data) {
    std::vector<cISC4Occupant*> removed;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        for (int x = 0; x < static_cast<int>(grid_.size()); ++x) {
            for (int z = 0; z < Side(); ++z) {
                Cell* cell = grid_[x][z];
                if (!cell) continue;
                std::vector<cISC4Occupant*> matches;
                for (std::uintptr_t node : *cell) {
                    auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                    if (PassesFilter(filter, o)) matches.push_back(o);
                }
                for (cISC4Occupant* o : matches) {
                    std::uint16_t cells[4];
                    if (o->AsPropertyHolder() && o->GetOccupantManagerBBox(cells)) {
                        for (int cx = cells[0]; cx <= cells[2]; ++cx)
                            for (int cz = cells[1]; cz <= cells[3]; ++cz) EraseFromCell(cx, cz, o);
                        removed.push_back(o);
                        o->ClearFlag(1);
                    }
                }
            }
        }
    }
    for (cISC4Occupant* o : removed) {
        o->PostOccupantMessage(kMessageOccupantRemovedFromManager, data);
        if (shutdown) o->Shutdown();
        o->Release();     // the grid's reference
    }
    return true;
}

bool cSC4OccupantManager::MoveOccupant(cISC4Occupant* occupant, bool post) {
    platform::AssertCityOwner("cSC4OccupantManager::MoveOccupant");
    if (!occupant || !occupant->IsFlagSet(1)) return false;
    std::unique_lock<std::recursive_mutex> lock(mutex_);
    std::uint16_t old[4];
    bool ok = false;
    if (occupant->AsPropertyHolder() && occupant->GetOccupantManagerBBox(old)) {
        std::uint16_t now[4];
        ComputeCells(occupant, now);
        StoreCells(occupant, now);
        ok = true;
        if (std::memcmp(old, now, sizeof old) != 0) {
            const std::uintptr_t tagged = Tagged(occupant, now);
            auto inside = [](int x, int z, const std::uint16_t b[4]) { return x >= b[0] && x <= b[2] && z >= b[1] && z <= b[3]; };
            // Port: a save of a city larger than the original's largest can flag an occupant that no cell lists (see RemoveOccupant).
            // It is filed in every cell of its new box, and the grid takes its reference. Other cities move as in the original.
            bool listed = SideFor(cellsX_, cellsZ_) <= kWorldCells;
            for (int x = old[0]; x <= old[2]; ++x)
                for (int z = old[1]; z <= old[3]; ++z)
                    if (!inside(x, z, now) && EraseFromCell(x, z, occupant)) listed = true;
            // cells kept by both boxes get the (possibly changed) single-cell tag
            for (int x = std::max(old[0], now[0]); x <= std::min(old[2], now[2]); ++x)
                for (int z = std::max(old[1], now[1]); z <= std::min(old[3], now[3]); ++z)
                    if (Cell* cell = CellAt(x, z))
                        for (Nodes* nodes : {static_cast<Nodes*>(cell), &cell->buildings})
                            for (std::uintptr_t& node : *nodes)
                                if ((node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant)) { node = tagged; listed = true; break; }
            for (int x = now[0]; x <= now[2]; ++x)
                for (int z = now[1]; z <= now[3]; ++z)
                    if (!listed || !inside(x, z, old))
                        if (Cell* cell = CellAtClamped(x, z, true)) AddToCell(*cell, tagged);
            if (!listed) occupant->AddRef();
        }
    }
    lock.unlock();
    if (ok && post) occupant->PostOccupantMessage(kMessageOccupantRemoved, 0);
    return ok;
}

int cSC4OccupantManager::GetBoundingCells(int x, int z, int (*cells)[2], int& count) {
    count = 0;
    if (static_cast<unsigned>(x - 1) < unsigned(Side() - 2) && static_cast<unsigned>(z - 1) < unsigned(Side() - 2)) {
        static const int kOffsets[8][2] = {{-1, -1}, {-1, 0}, {-1, 1}, {0, -1}, {0, 1}, {1, -1}, {1, 0}, {1, 1}};
        for (const auto& o : kOffsets) {
            cells[count][0] = x + o[0];
            cells[count][1] = z + o[1];
            ++count;
        }
        return count;
    }
    for (int cx = x - 1; cx <= x + 1; ++cx) {
        for (int cz = z - 1; cz <= z + 1; ++cz) {
            if (static_cast<unsigned>(cz) < unsigned(Side()) && static_cast<unsigned>(cx) < unsigned(Side()) && !(cx == x && cz == z)) {
                cells[count][0] = cx;
                cells[count][1] = cz;
                ++count;
            }
        }
    }
    return count;
}

bool cSC4OccupantManager::FindOccupant(cISC4Occupant* occupant, bool searchAll, int* outX, int* outZ) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    int x = 0, z = 0;
    if (occupant->AsPropertyHolder()) {
        std::uint16_t cells[4];
        if (occupant->GetOccupantManagerBBox(cells)) {
            x = cells[0];
            z = cells[1];
        } else {
            float lo[3], hi[3];
            occupant->GetBoundingBox(lo, hi);
            if (1.0f < hi[0] - lo[0]) { lo[0] = lo[0] + 0.1f; hi[0] = hi[0] + -0.1f; }
            PositionToWorldCell(lo[0], lo[2], x, z);
        }
    }
    if (Cell* cell = CellAtClamped(x, z, false)) {
        for (std::uintptr_t node : *cell)
            if ((node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant)) return true;
    }
    if (!searchAll) return false;
    for (int cx = 0; cx < static_cast<int>(grid_.size()); ++cx) {
        for (int cz = 0; cz < Side(); ++cz) {
            const Cell* cell = grid_[cx][cz];
            if (!cell) continue;
            for (std::uintptr_t node : *cell) {
                if ((node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(occupant)) {
                    if (outX) *outX = cx;
                    if (outZ) *outZ = cz;
                    return true;
                }
            }
        }
    }
    return false;
}

// ---- single-result queries -----------------------------------------------------------------------------------
bool cSC4OccupantManager::GetFirstOccupantByPosition(cISC4Occupant*& out, float x, float z, std::uint32_t type) {
    if (!initialized_) return false;
    return GetFirstOccupantByPosition(out, x, z, static_cast<cISC4OccupantFilter*>(TypeFilter(type)));
}

bool cSC4OccupantManager::GetFirstOccupantByPosition(cISC4Occupant*& out, float x, float z, cISC4OccupantFilter* f) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) return false;
    int cx, cz;
    PositionToWorldCell(x, z, cx, cz);
    const Cell* cell = CellAt(cx, cz);
    if (!cell) return false;
    for (std::uintptr_t node : *cell) {
        auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
        if (!PassesFilter(f, o)) continue;
        float lo[3], hi[3];
        o->GetBoundingBox(lo, hi);
        if (z < hi[2] && x < hi[0] && lo[0] <= x && lo[2] <= z) {
            out = o;
            o->AddRef();
            return true;
        }
    }
    return false;
}

bool cSC4OccupantManager::GetFirstOccupant(cISC4Occupant*& out, int x, int z, std::uint32_t type) {
    if (!initialized_) return false;
    return GetFirstOccupant(out, x, z, static_cast<cISC4OccupantFilter*>(TypeFilter(type)));
}

bool cSC4OccupantManager::GetFirstOccupant(cISC4Occupant*& out, int x, int z, cISC4OccupantFilter* f) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_ || static_cast<unsigned>(x) >= unsigned(Side()) || static_cast<unsigned>(z) >= unsigned(Side())) return false;
    const Cell* cell = CellAt(x, z);
    if (!cell) return false;
    for (std::uintptr_t node : *cell) {
        auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
        if (PassesFilter(f, o)) {
            out = o;
            o->AddRef();
            return true;
        }
    }
    return false;
}

bool cSC4OccupantManager::GetFirstOccupantByStandardCityCell(cISC4Occupant*& out, int x, int z, std::uint32_t type) {
    if (!initialized_) return false;
    return GetFirstOccupantByStandardCityCell(out, x, z, static_cast<cISC4OccupantFilter*>(TypeFilter(type)));
}

bool cSC4OccupantManager::GetFirstOccupantByStandardCityCell(cISC4Occupant*& out, int x, int z, cISC4OccupantFilter* f) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) return false;
    const float px = static_cast<float>(x << 4), pz = static_cast<float>(z << 4);
    const float minX = px + 0.1f, minZ = pz + 0.1f;
    int cx, cz;
    PositionToWorldCell(minX, minZ, cx, cz);
    Cell* cell = CellAt(cx, cz);
    if (!cell) return false;
    const float maxX = px + 16.0f + -0.1f, maxZ = pz + 16.0f + -0.1f;
    for (std::uintptr_t node : NodesFor(*cell, f)) {
        auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
        if (!PassesFilter(f, o)) continue;
        float lo[3], hi[3];
        o->GetBoundingBox(lo, hi);
        if (lo[0] < maxX && minX < hi[0] && lo[2] < maxZ && minZ < hi[2]) {
            out = o;
            o->AddRef();
            return true;
        }
    }
    return false;
}

bool cSC4OccupantManager::GetFirstOccupantByStandardCityCells(cISC4Occupant*& out, const int* a, const int* b, std::uint32_t type) {
    if (!initialized_) return false;
    return GetFirstOccupantByStandardCityCells(out, a, b, static_cast<cISC4OccupantFilter*>(TypeFilter(type)));
}

bool cSC4OccupantManager::GetFirstOccupantByStandardCityCells(cISC4Occupant*& out, const int* a, const int* b, cISC4OccupantFilter* f) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_) return false;
    auto clampTo = [&](int v, int count) { return std::min(std::max(v, 0), count - 1); };
    int ax = 0, az = 0, bx, bz;
    if (a) { ax = clampTo(a[0], standardX_); az = clampTo(a[1], standardZ_); }
    if (b) { bx = clampTo(b[0], standardX_); bz = clampTo(b[1], standardZ_); }
    else { bx = standardX_; bz = standardZ_; }
    const int minPosX = ax << 4, minPosZ = az << 4;
    int cx0, cz0, cx1, cz1;
    PositionToWorldCell(static_cast<float>(ax << 4), static_cast<float>(az << 4), cx0, cz0);
    PositionToWorldCell(static_cast<float>(bx << 4), static_cast<float>(bz << 4), cx1, cz1);
    for (int cx = cx0; cx <= cx1; ++cx) {
        for (int cz = cz0; cz <= cz1; ++cz) {
            const Cell* cell = CellAt(cx, cz);
            if (!cell) continue;
            for (std::uintptr_t node : *cell) {
                auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                if (!PassesFilter(f, o)) continue;
                float lo[3], hi[3];
                o->GetBoundingBox(lo, hi);
                if (lo[0] < static_cast<float>(bx * 0x10 + 0x10) + -0.1f && static_cast<float>(minPosX) + 0.1f < hi[0] &&
                    lo[2] < static_cast<float>(bz * 0x10 + 0x10) + -0.1f && static_cast<float>(minPosZ) + 0.1f < hi[2]) {
                    out = o;
                    o->AddRef();
                    return true;
                }
            }
        }
    }
    return false;
}

// ---- list queries ------------------------------------------------------------------------------------------------
bool cSC4OccupantManager::GetOccupantsByBBox(OccupantList& out, const float* min, const float* max, std::uint32_t type, std::uint32_t maxCount) {
    platform::AssertNotPreparing("cSC4OccupantManager::GetOccupantsByBBox");
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return GetOccupantsByBBox(out, min, max, f, maxCount);
}

bool cSC4OccupantManager::CollectByBBox(OccupantList& out, const float* min, const float* max, cISC4OccupantFilter* f, std::uint32_t maxCount) {
    float minX = 0.0f, minY = -FLT_MAX, minZ = 0.0f;
    if (min) { minX = min[0]; minY = min[1]; minZ = min[2]; }
    float maxX = sizeX_, maxY = FLT_MAX, maxZ = sizeZ_;
    if (max) { maxX = max[0]; maxY = max[1]; maxZ = max[2]; }
    int x0, z0, x1, z1;
    PositionToWorldCell(minX, minZ, x0, z0);
    PositionToWorldCell(maxX, maxZ, x1, z1);
    x0 = ClampCell(x0); z0 = ClampCell(z0); x1 = ClampCell(x1); z1 = ClampCell(z1);
    InternalOccupantHashSet seen;   // the walk's own: a filter or callback may query again
    std::uint32_t count = 0;
    auto overlaps = [&](cISC4Occupant* o) {
        float lo[3], hi[3];
        o->GetBoundingBox(lo, hi);
        return lo[0] < maxX && minX < hi[0] && lo[1] < maxY && minY < hi[1] && lo[2] < maxZ && minZ < hi[2];
    };
    // port: the box first for a filter that allows it; the list is the same. The model maker asks for one city cell at a time
    // through the view's filter, and most of a 64 m cell's occupants stand elsewhere. Flora is asked in the original's order: its
    // first GetBoundingBox gives it the exemplar the filter looks at.
    const bool boxFirst = f && f->AskAfterBox();
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            Cell* cell = CellAt(x, z);
            if (!cell) continue;
            for (std::uintptr_t node : NodesFor(*cell, f)) {
                auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                const bool first = (x0 == x1 && z0 == z1) || (node & 1) != 0 || seen.insert(o);
                if (!first) continue;
                if (boxFirst && o->GetType() != kOccupantTypeFlora ? overlaps(o) && PassesFilter(f, o) : PassesFilter(f, o) && overlaps(o)) {
                    o->AddRef();
                    out.push_back(o);
                    if (++count >= maxCount) return true;
                }
            }
        }
    }
    return true;
}

bool cSC4OccupantManager::GetOccupantsByBBox(OccupantList& out, const float* min, const float* max, cISC4OccupantFilter* f, std::uint32_t maxCount) {
    platform::AssertNotPreparing("cSC4OccupantManager::GetOccupantsByBBox");
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_ || maxCount == 0) return false;
    return CollectByBBox(out, min, max, f, maxCount);
}

bool cSC4OccupantManager::GetOccupantsByOccupantManagerCells(OccupantList& out, const int* a, const int* b, std::uint32_t type, std::uint32_t maxCount) {
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return GetOccupantsByOccupantManagerCells(out, a, b, f, maxCount);
}

bool cSC4OccupantManager::GetOccupantsByOccupantManagerCells(OccupantList& out, const int* a, const int* b, cISC4OccupantFilter* f, std::uint32_t maxCount) {
    std::lock_guard<std::recursive_mutex> lock(mutex_);
    if (!initialized_ || maxCount == 0) return false;
    int x0 = 0x40, z0 = 0x40, x1 = cellsX_ + 0x3f, z1 = cellsZ_ + 0x3f;
    if (a) { x0 = ClampCell(a[0]); z0 = ClampCell(a[1]); }
    if (b) { x1 = ClampCell(b[0]); z1 = ClampCell(b[1]); }
    InternalOccupantHashSet seen;   // the walk's own: a filter or callback may query again
    const bool single = x0 == x1 && z0 == z1;
    std::uint32_t count = 0;
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            const Cell* cell = CellAt(x, z);
            if (!cell) continue;
            for (std::uintptr_t node : *cell) {
                auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                if (!(single || (node & 1) != 0 || seen.insert(o))) continue;
                if (!PassesFilter(f, o)) continue;
                o->AddRef();
                out.push_back(o);
                if (++count >= maxCount) return true;
            }
        }
    }
    return true;
}

bool cSC4OccupantManager::GetOccupantsByStandardCityCells(OccupantList& out, const int* a, const int* b, std::uint32_t type, std::uint32_t maxCount) {
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return GetOccupantsByStandardCityCells(out, a, b, f, maxCount);
}

namespace {
void StandardCellBox(const int* a, const int* b, int countX, int countZ, float lo[3], float hi[3]) {
    int ax = 0, az = 0, bx = 0, bz = 0;
    if (a) {
        ax = std::min(std::max(a[0], 0), countX - 1);
        az = std::min(std::max(a[1], 0), countZ - 1);
    }
    if (b) {
        bx = std::min(std::max(b[0], 0), countX - 1);
        bz = std::min(std::max(b[1], 0), countZ - 1);
    } else {
        bx = countX;
        bz = countZ;
    }
    lo[0] = static_cast<float>(ax << 4) + 0.1f;
    lo[2] = static_cast<float>(az << 4) + 0.1f;
    hi[0] = static_cast<float>((bx + 1) << 4) + -0.1f;
    hi[2] = static_cast<float>((bz + 1) << 4) + -0.1f;
    lo[1] = -FLT_MAX;
    hi[1] = FLT_MAX;
}
}  // namespace

bool cSC4OccupantManager::GetOccupantsByStandardCityCells(OccupantList& out, const int* a, const int* b, cISC4OccupantFilter* f, std::uint32_t maxCount) {
    if (!initialized_) return false;
    float lo[3], hi[3];
    StandardCellBox(a, b, standardX_, standardZ_, lo, hi);
    return GetOccupantsByBBox(out, lo, hi, f, maxCount);
}

// ---- iteration ------------------------------------------------------------------------------------------------------
bool cSC4OccupantManager::IterateOccupantsByBBox(OccupantCallback cb, void* ctx, const float* min, const float* max, std::uint32_t type) {
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return IterateOccupantsByBBox(cb, ctx, min, max, f);
}

bool cSC4OccupantManager::IterateOccupantsByBBox(OccupantCallback cb, void* ctx, const float* min, const float* max, cISC4OccupantFilter* f) {
    if (!initialized_) return true;
    // Snapshot under the lock, call back without it (callbacks may modify the city).
    OccupantList snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(mutex_);
        CollectByBBox(snapshot, min, max, f, 0xffffffffu);
    }
    bool go = true;
    for (cISC4Occupant* o : snapshot) {
        if (go && !cb(o, ctx)) go = false;
        o->Release();
    }
    snapshot.clear();
    return true;
}

bool cSC4OccupantManager::IterateCells(int x0, int z0, int x1, int z1, OccupantCallback cb, void* ctx, cISC4OccupantFilter* f) {
    InternalOccupantHashSet seen;   // the walk's own: a filter or callback may query again
    const bool single = x0 == x1 && z0 == z1;
    bool go = true;
    for (int x = x0; x <= x1 && go; ++x) {
        for (int z = z0; z <= z1 && go; ++z) {
            OccupantList batch;
            {
                std::lock_guard<std::recursive_mutex> lock(mutex_);
                if (const Cell* cell = CellAt(x, z)) {
                    for (std::uintptr_t node : *cell) {
                        auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                        if (!(single || (node & 1) != 0 || seen.insert(o))) continue;
                        if (!PassesFilter(f, o)) continue;
                        o->AddRef();
                        batch.push_back(o);
                    }
                }
            }
            for (cISC4Occupant* o : batch) {
                if (go && !cb(o, ctx)) go = false;
                o->Release();
            }
        }
    }
    return true;
}

bool cSC4OccupantManager::IterateOccupants(OccupantCallback cb, void* ctx, const int* a, const int* b, std::uint32_t type) {
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return IterateOccupants(cb, ctx, a, b, f);
}

bool cSC4OccupantManager::IterateOccupants(OccupantCallback cb, void* ctx, const int* a, const int* b, cISC4OccupantFilter* f) {
    if (!initialized_) return true;
    int x0 = 0x40, z0 = 0x40, x1 = cellsX_ + 0x3f, z1 = cellsZ_ + 0x3f;
    // (sic) the corner arrays are read as x = [0], z = [2], like xyz vectors
    if (a) { x0 = ClampCell(a[0]); z0 = ClampCell(a[2]); }
    if (b) { x1 = ClampCell(b[0]); z1 = ClampCell(b[2]); }
    return IterateCells(x0, z0, x1, z1, cb, ctx, f);
}

bool cSC4OccupantManager::IterateOccupantsByStandardCityCell(OccupantCallback cb, void* ctx, const int* a, const int* b, std::uint32_t type) {
    if (!initialized_) return false;
    cISC4OccupantFilter* f = nullptr;
    if (type != 0) f = TypeFilter(type);
    return IterateOccupantsByStandardCityCell(cb, ctx, a, b, f);
}

bool cSC4OccupantManager::IterateOccupantsByStandardCityCell(OccupantCallback cb, void* ctx, const int* a, const int* b, cISC4OccupantFilter* f) {
    if (!initialized_) return true;
    float lo[3], hi[3];
    StandardCellBox(a, b, standardX_, standardZ_, lo, hi);
    return IterateOccupantsByBBox(cb, ctx, lo, hi, f);
}

void cSC4OccupantManager::ReleaseOccupantList(OccupantList& list) {
    for (cISC4Occupant* o : list) o->Release();
    list.clear();
}

// ---- persistence ------------------------------------------------------------------------------------------------------
bool cSC4OccupantManager::Write(cIGZOStream& stream) const {
    stream.SetUint16(1);
    stream.SetFloat32(sizeX_);
    stream.SetFloat32(sizeZ_);
    stream.SetSint32(cellsX_);
    stream.SetSint32(cellsZ_);
    stream.SetSint32(standardX_);
    stream.SetSint32(standardZ_);
    stream.SetUint32(static_cast<std::uint32_t>(grid_.size()));
    for (const auto& column : grid_) {
        stream.SetUint32(static_cast<std::uint32_t>(column.size()));
        for (const Cell* cell : column) {
            if (!cell || cell->empty()) {
                stream.SetUint32(0);
                continue;
            }
            stream.SetUint32(static_cast<std::uint32_t>(cell->size()));
            for (std::uintptr_t node : *cell)
                SC4WriteGZSerializable(stream, reinterpret_cast<cIGZUnknown*>(node & ~std::uintptr_t{1}));
        }
    }
    return !stream.GetError();
}

// Whether the grid has the city's side and lists every occupant once in each cell of its saved box and nowhere else. An occupant
// without a box may be anywhere. Most occupants have a single cell, so only the others are counted.
bool cSC4OccupantManager::ListsMatchBoxes() const {
    if (static_cast<int>(grid_.size()) < SideFor(cellsX_, cellsZ_)) return false;
    std::unordered_map<cISC4Occupant*, int> missing;   // cells of a wider box not seen yet
    std::vector<std::uintptr_t> sorted;
    for (int x = 0; x < static_cast<int>(grid_.size()); ++x)
        for (int z = 0; z < static_cast<int>(grid_[x].size()); ++z) {
            if (!grid_[x][z]) continue;
            sorted.clear();
            for (std::uintptr_t node : *grid_[x][z]) {
                auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                std::uint16_t c[4];
                if (!o->GetOccupantManagerBBox(c)) continue;
                if (x < c[0] || x > c[2] || z < c[1] || z > c[3]) return false;
                sorted.push_back(reinterpret_cast<std::uintptr_t>(o));
                const int cells = (c[2] - c[0] + 1) * (c[3] - c[1] + 1);
                if (cells > 1) --missing.try_emplace(o, cells).first->second;
            }
            std::sort(sorted.begin(), sorted.end());
            if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end()) return false;   // twice in one cell
        }
    return std::all_of(missing.begin(), missing.end(), [](const auto& entry) { return entry.second == 0; });
}

// A city larger than the original's largest saved by Open City Builder 0.1.0 - 0.1.4 has a 192-cell grid (a 1024-cell city's,
// 320): occupants past it were filed in the last row or column once per cell past the edge, and released that many times at
// shutdown (issue #24). 0.1.5 - 0.1.8 filed them again too early, and a city they saved has a grid of the right side whose lists
// do not match the boxes.
// Each one is filed again by its own saved box in a grid of the city's side. This runs in Init, not Read: the occupant
// manager is one of the file's serialized objects, and the occupants of classes loaded after it are still unread when its Read
// runs (no box yet); by Init every object of the file has been read.
// Known limit: 4 km or more outside the city (aircraft stop at 1 km) a box can cover no cell or read as "no box", and its
// occupant can keep a reference that nothing gives back.
void cSC4OccupantManager::RefileGrid() {
    const int side = SideFor(cellsX_, cellsZ_);
    struct Found { cISC4Occupant* o; int x, z; };   // in the order of the save, with the first cell that listed it
    std::vector<Found> order;
    std::unordered_set<cISC4Occupant*> listed;
    for (int x = 0; x < static_cast<int>(grid_.size()); ++x)
        for (int z = 0; z < static_cast<int>(grid_[x].size()); ++z) {
            Cell*& cell = grid_[x][z];
            if (!cell) continue;
            for (std::uintptr_t node : *cell) {
                auto* o = reinterpret_cast<cISC4Occupant*>(node & ~std::uintptr_t{1});
                if (listed.insert(o).second) order.push_back({o, x, z});
            }
            delete cell;
            cell = nullptr;
        }
    grid_.assign(std::size_t(side), std::vector<Cell*>(std::size_t(side), nullptr));
    for (const Found& f : order) {
        cISC4Occupant* o = f.o;
        std::uint16_t c[4];
        if (!o->GetOccupantManagerBBox(c)) {   // no saved box: back where the save had it
            if (Cell* cell = GetOccupantListNoClip(f.x, f.z, true)) cell->push_back(reinterpret_cast<std::uintptr_t>(o) + 1);
            continue;
        }
        for (int x = c[0]; x <= c[2]; ++x)
            for (int z = c[1]; z <= c[3]; ++z)
                if (Cell* cell = GetOccupantListNoClip(x, z, true)) cell->push_back(Tagged(o, c));
    }
}

bool cSC4OccupantManager::Read(cIGZIStream& stream) {
    loaded_ = true;
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version != 1) return false;
    stream.GetFloat32(sizeX_);
    stream.GetFloat32(sizeZ_);
    stream.GetSint32(cellsX_);
    stream.GetSint32(cellsZ_);
    stream.GetSint32(standardX_);
    stream.GetSint32(standardZ_);
    std::uint32_t columns = 0;
    stream.GetUint32(columns);
    for (auto& column : grid_)
        for (Cell* cell : column) delete cell;
    grid_.clear();
    // Port: the grid must be the one Init makes for the cell counts this same record holds (SideFor), or the narrower one Open
    // City Builder 0.1.0 - 0.1.4 made (the city's cells plus 64, at least 192), filed again below; the check is the record against
    // itself, not against the city's record. A save whose grid is any other is refused (the reader cannot fail the load itself:
    // CellKey.h CityLoadRefused); the grid stays empty.
    const auto refuse = [&](const char* why, std::uint32_t rows) {
        std::fprintf(stderr, "city: occupant grid: %s (%u x %u cells for a city of %d x %d): refused\n", why, columns, rows, cellsX_, cellsZ_);
        for (auto& column : grid_)
            for (Cell* cell : column) delete cell;
        grid_.clear();
        SetCityLoadRefused(true);
        return false;
    };
    if (stream.GetError()) return refuse("the record ends early", columns);
    if (cellsX_ < 1 || cellsZ_ < 1 || cellsX_ > 256 || cellsZ_ > 256) return refuse("not this city's grid", columns);
    const std::uint32_t legacySide = std::uint32_t(std::max(kWorldCells, std::max(cellsX_, cellsZ_) + 0x40));
    if (columns != std::uint32_t(SideFor(cellsX_, cellsZ_)) && columns != legacySide) return refuse("not this city's grid", columns);
    grid_.resize(columns);
    // The grid of a city larger than the original's largest holds one reference per occupant, however many cells list it: Init
    // may file it again by box (see RefileGrid), and a box the read cannot see yet tells nothing about how many cells it spans.
    const bool holdOnce = SideFor(cellsX_, cellsZ_) > kWorldCells;
    InternalOccupantHashSet seen;
    for (std::uint32_t x = 0; x < columns; ++x) {
        std::uint32_t rows = 0;
        stream.GetUint32(rows);
        if (stream.GetError()) return refuse("the record ends early", rows);
        if (rows != columns) return refuse("not this city's grid", rows);
        grid_[x].assign(rows, nullptr);
        for (std::uint32_t z = 0; z < rows; ++z) {
            std::uint32_t count = 0;
            stream.GetUint32(count);
            if (count == 0) continue;
            auto* cell = new Cell();
            grid_[x][z] = cell;
            for (std::uint32_t i = 0; i < count; ++i) {
                void* raw = nullptr;
                if (!SC4ReadGZSerializable(stream, kGZIID_cISC4Occupant, &raw, false)) {
                    if (stream.GetError()) return refuse("the record ends early", rows);
                    continue;
                }
                auto* o = static_cast<cISC4Occupant*>(raw);
                std::uint16_t c[4];
                const bool single = o->GetOccupantManagerBBox(c) && c[0] >= c[2] && c[3] <= c[1];
                cell->push_back(reinterpret_cast<std::uintptr_t>(o) + (single ? 1 : 0));
                if ((holdOnce || !single) && !seen.insert(o)) o->Release();   // already loaded from another cell
            }
        }
    }
    return !stream.GetError();
}

// ------------------------------------------------------------------------------------- cell lists

cSC4OccupantManager::Cell* cSC4OccupantManager::GetOccupantListNoClip(int x, int z, bool create) {
    platform::AssertNotPreparing("cSC4OccupantManager::GetOccupantListNoClip");
    if (x < 0 || z < 0 || x >= static_cast<int>(grid_.size()) || z >= static_cast<int>(grid_[x].size())) return nullptr;   // (the original does not check)
    Cell*& cell = grid_[x][z];
    if (!cell && create) cell = new Cell();
    return cell;
}

cSC4OccupantManager::Cell* cSC4OccupantManager::GetOccupantList(int x, int z, bool create) {
    return CellAtClamped(x, z, create);
}

cSC4OccupantManager::Cell* cSC4OccupantManager::GetOccupantList(cISC4Occupant* occupant, int& x, int& z) {
    if (occupant->AsPropertyHolder()) {
        std::uint16_t cells[4];
        if (!occupant->GetOccupantManagerBBox(cells)) {
            float lo[3], hi[3];
            occupant->GetBoundingBox(lo, hi);
            if (1.0f < hi[0] - lo[0]) {                 // only the x extent is shrunk here (ComputeCells shrinks z too)
                lo[0] = lo[0] + 0.1f;
                hi[0] = hi[0] + -0.1f;
            }
            PositionToWorldCell(lo[0], lo[2], x, z);
        } else {
            x = cells[0];
            z = cells[1];
        }
    }
    return GetOccupantList(x, z, false);
}

// ------------------------------------------------------------------------------- InternalOccupantHashSet

cSC4OccupantManager::InternalOccupantHashSet::InternalOccupantHashSet() = default;

bool cSC4OccupantManager::InternalOccupantHashSet::insert(cISC4Occupant* occupant) {
    if (bucketCount <= 0x10) {
        if (std::find(table.begin(), table.end(), occupant) != table.end()) return false;
        table.push_back(occupant);
        if (++bucketCount >= 0x11) RehashVectorToHashTable();
        return true;
    }
    const std::uint64_t key = reinterpret_cast<std::uint64_t>(occupant);
    void*& head = table[key % bucketCount];
    for (const HashNode* node = static_cast<HashNode*>(head); node; node = node->next)
        if (node->key == key) return false;
    nodes.push_front(HashNode{static_cast<HashNode*>(head), key});
    head = &nodes.front();
    if (++entryCount > bucketCount) RehashHashTable();
    return true;
}

bool cSC4OccupantManager::InternalOccupantHashSet::RehashVectorToHashTable() {
    std::swap(table, previous);
    std::swap(tableSize, previousSize);
    table.resize(0x11);
    std::fill(table.begin(), table.end(), nullptr);
    for (void* entry : previous) {
        const std::uint64_t key = reinterpret_cast<std::uint64_t>(entry);
        const std::uint64_t bucket = key % bucketCount;
        nodes.push_front(HashNode{static_cast<HashNode*>(table[bucket]), key});
        table[bucket] = &nodes.front();
    }
    return true;
}

bool cSC4OccupantManager::InternalOccupantHashSet::RehashHashTable() {
    bucketCount = bucketCount * 2 + 1;
    std::swap(table, previous);
    std::swap(tableSize, previousSize);
    table.resize(bucketCount);
    std::fill(table.begin(), table.end(), nullptr);
    for (void* head : previous) {
        HashNode* node = static_cast<HashNode*>(head);
        while (node) {
            HashNode* next = node->next;
            const std::uint64_t bucket = node->key % bucketCount;
            node->next = static_cast<HashNode*>(table[bucket]);
            table[bucket] = node;
            node = next;
        }
    }
    entryCount = 0;
    return true;
}

}  // namespace sc4
