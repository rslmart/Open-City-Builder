#include "sc4/ProtectionSimulator.h"
#include "gz/StreamOps.h"
#include "sc4/DBSegment.h"

#include <algorithm>
#include <cmath>

#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"

namespace sc4 {

namespace {
inline int RoundEven(float v) { return static_cast<int>(std::nearbyint(v)); }
inline int ClampByte(int v) { return v < 0 ? 0 : (v > 0xff ? 0xff : v); }
}  // namespace

void AddRadiusEffect(std::vector<std::vector<std::int16_t>>& grid, int width, int height, int cx, int cz,
                     float radius, float peak, float edge) {
    const int r = RoundEven(radius);
    const int x0 = std::max(cx - r, 0);
    const int x1 = std::min(cx + r, width - 1);
    const int z0 = std::max(cz - r, 0);
    const int z1 = std::min(cz + r, height - 1);
    const float slope = (peak - edge) / radius;
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            const float dx = static_cast<float>(x - cx), dz = static_cast<float>(z - cz);
            const float distance = std::sqrt(dz * dz + dx * dx);
            if (!(distance < radius)) continue;
            int value = RoundEven(peak - distance * slope) + grid[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)];
            value = std::clamp(value, -0x8000, 0x7fff);
            grid[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)] = static_cast<std::int16_t>(value);
        }
    }
}

cSC4ProtectionSimulator::cSC4ProtectionSimulator(IProtectionHost* host, int tractSize, int cellDivisor)
    : host_(host), tractSize_(tractSize), cellDivisor_(cellDivisor) {}

void cSC4ProtectionSimulator::CreateGrids(int citySizeXInCells, int citySizeZInCells) {
    (void)citySizeXInCells;
    (void)citySizeZInCells;   // the grids size themselves from the registered city (SimGridCity)
    if (!adjusted_) {
        adjusted_ = SimGridPtr<std::uint8_t>(new cSC4SimGrid<std::uint8_t>());
        adjusted_->AddRef();   // the owner's reference (a save's serializer takes and drops its own)
        adjusted_->SetInstanceID(kProtectionAdjustedGridInstance);
        adjusted_->SetTractSize(tractSize_);
        adjusted_->SetTractValues(0);
    }
    if (!unadjusted_) {
        unadjusted_ = SimGridPtr<std::int16_t>(new cSC4SimGrid<std::int16_t>());
        unadjusted_->AddRef();
        unadjusted_->SetInstanceID(0x49b9e605);
        unadjusted_->SetTractSize(tractSize_);
        unadjusted_->SetTractValues(0);
    }
    const int countX = adjusted_->GetTractCountX(), countZ = adjusted_->GetTractCountZ();
    walk_.SetRect(0, 0, countX < 1 ? 0 : countX - 1, countZ < 1 ? 0 : countZ - 1);
    walk_.SetModular(true);
    cellsPerDay = cellDivisor_ != 0 ? (countX * countZ) / cellDivisor_ : 0;
}

bool cSC4ProtectionSimulator::IsProtectionGridCellZoned(int tx, int tz) const {
    const int size = tractSize_;
    for (int x = size * tx; x < size * (tx + 1); ++x)
        for (int z = size * tz; z < size * (tz + 1); ++z)
            if (zoneColumns.empty() ? host_->IsZonedAt(x, z) : zoneColumns[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)] != 0) return true;
    return false;
}

// Each tick walks `cellsPerDay` tracts in scrambled order: adjusted = clamp(round(unadjusted * scale)), then
// zoned tracts feed the pass statistics. A finished walk publishes them (average over zoned tracts and the
// share that has any protection) and starts over.
void cSC4ProtectionSimulator::DoDailySimulation() {
    auto& adjusted = adjusted_->GetGridData();
    const auto& unadjusted = unadjusted_->GetGridData();
    for (int n = cellsPerDay; n != 0; --n) {
        int x = 0, z = 0;
        while (!walk_.Next(x, z)) {
            if (zonedCount_ < 1) {
                averageProtection_ = 0.0f;
                coverageShare_ = 0.0f;
            } else {
                const float zoned = static_cast<float>(zonedCount_);
                averageProtection_ = static_cast<float>(protectionSum_) / zoned;
                coverageShare_ = static_cast<float>(protectedCount_) / zoned;
            }
            zonedCount_ = 0;
            protectionSum_ = 0;
            protectedCount_ = 0;
            host_->OnPassFinished();
            walk_.Reset(true);
        }
        const int value = ClampByte(RoundEven(static_cast<float>(unadjusted[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)]) * scale));
        adjusted[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)] = static_cast<std::uint8_t>(value);
        host_->OnAdjustedCell(x, z, value);
        if (IsProtectionGridCellZoned(x, z)) {
            ++zonedCount_;
            protectionSum_ += value;
            if (value != 0) ++protectedCount_;
        }
    }
}

void cSC4ProtectionSimulator::AdjustProtectionEffect(ProtectionEffect& effect, float factor) {
    effect.radius = effect.radius * factor;
    effect.peak = static_cast<int>(static_cast<float>(effect.peak) * factor);
    effect.edge = static_cast<int>(static_cast<float>(effect.edge) * factor);
}

// Rebuilds the unadjusted grid from scratch: one radius effect per station plus one per active dispatch.
void cSC4ProtectionSimulator::UpdateUnadjustedProtectionGrid() {
    const float s = unadjusted_->GetOneOverTractWidthX();
    const int w = unadjusted_->GetTractCountX(), h = unadjusted_->GetTractCountZ();
    unadjusted_->SetTractValues(0);
    auto& grid = unadjusted_->GetGridData();
    for (IProtectionStation* station : stations_) {
        ProtectionEffect e;
        host_->GetStationEffect(station, e);
        AddRadiusEffect(grid, w, h, static_cast<int>(e.x * s), static_cast<int>(e.z * s), e.radius * s,
                        static_cast<float>(e.peak), static_cast<float>(e.edge));
    }
    const std::uint32_t purpose = host_->DispatchPurpose();
    for (std::uint32_t id : host_->ActiveDispatches(purpose)) {
        ProtectionDispatchInfo info;
        if (host_->GetDispatch(id, info) && info.active) {
            ProtectionEffect e;
            host_->GetDispatchEffect(info, e);
            AddRadiusEffect(grid, w, h, static_cast<int>(info.targetX * s), static_cast<int>(info.targetZ * s),
                            e.radius * s, static_cast<float>(e.peak), static_cast<float>(e.edge));
        }
    }
}

void cSC4ProtectionSimulator::CalculateAndWriteAdjustedGridDataByCell(int tx, int tz, int radius) {
    int xEnd = tx + radius, zEnd = tz + radius;
    const int xStart = std::max(tx - radius, 0), zStart = std::max(tz - radius, 0);
    if (adjusted_->GetTractCountX() <= xEnd) xEnd = adjusted_->GetTractCountX() - 1;
    if (adjusted_->GetTractCountZ() <= zEnd) zEnd = adjusted_->GetTractCountZ() - 1;
    const auto& unadjusted = unadjusted_->GetGridData();
    auto& adjusted = adjusted_->GetGridData();
    for (int x = xStart; x <= xEnd; ++x)
        for (int z = zStart; z <= zEnd; ++z)
            adjusted[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)] = static_cast<std::uint8_t>(
                ClampByte(RoundEven(static_cast<float>(unadjusted[static_cast<std::size_t>(x)][static_cast<std::size_t>(z)]) * scale)));
}

void cSC4ProtectionSimulator::UpdateBothGridsByPosition(float x, float z, float radius) {
    int tx = 0, tz = 0;
    adjusted_->PositionToTract(x, z, tx, tz);
    const float tractRadius = adjusted_->GetOneOverTractWidthX() * radius;
    UpdateUnadjustedProtectionGrid();
    CalculateAndWriteAdjustedGridDataByCell(tx, tz, static_cast<int>(tractRadius));
}

void cSC4ProtectionSimulator::DoDispatchActivated(std::uint32_t dispatchId) {
    ProtectionDispatchInfo info;
    if (!adjusted_ || !host_->GetDispatch(dispatchId, info)) return;
    ProtectionEffect effect;
    host_->GetDispatchEffect(info, effect);
    UpdateBothGridsByPosition(info.targetX, info.targetZ, effect.radius);
}

void cSC4ProtectionSimulator::DoOccupantInserted(IProtectionStation* station) {
    if (station->OccupantType() != kProtectionBuildingOccupantType) return;
    ProtectionEffect effect;
    if (!host_->GetStationEffect(station, effect)) return;
    stations_.push_back(station);
    HoldReference(stationReferences_, station->Object());
    std::uint32_t bits = 0;
    host_->GetStationInfo(station, nullptr, nullptr, &bits);
    host_->SetStationDispatchMask(station, (1u << (bits & 31)) - 1);

    // first free run of `bits` dispatch bits above bit 0
    std::vector<bool> used(static_cast<std::size_t>(dispatchBitsInUse) + 64, false);
    for (IProtectionStation* other : stations_) {
        if (other == station) continue;
        std::uint32_t offset = 0, count = 0;
        host_->GetStationInfo(other, nullptr, &offset, &count);
        if (used.size() < static_cast<std::size_t>(offset) + count) used.resize(static_cast<std::size_t>(offset) + count, false);
        for (std::uint32_t i = 0; i < count; ++i) used[offset + i] = true;
    }
    if (used.size() < static_cast<std::size_t>(dispatchBitsInUse) + bits + 64) used.resize(static_cast<std::size_t>(dispatchBitsInUse) + bits + 64, false);
    std::uint32_t offset = 1;
    if (dispatchBitsInUse > 1) {
        std::uint32_t start;
        std::uint32_t i = 0;
        do {
            start = offset;
            offset = 1;
            if (bits == 0) break;
            i = 0;
            while (!used[start + i]) {
                ++i;
                offset = start;
                if (bits <= i) goto found;
            }
            offset = start + 1 + i;
        } while (offset < dispatchBitsInUse);
        offset = start + 1 + i;
    }
found:
    host_->SetStationDispatchOffset(station, offset);
    dispatchBitsInUse = std::max(dispatchBitsInUse, offset + bits);
    host_->RegisterStationProperty(station, true);
    UpdateBothGridsByPosition(effect.x, effect.z, effect.radius);
}

void cSC4ProtectionSimulator::DoOccupantRemoved(IProtectionStation* station) {
    if (station->OccupantType() != kProtectionBuildingOccupantType) return;
    auto it = std::find(stations_.begin(), stations_.end(), station);
    if (it == stations_.end()) return;
    stations_.erase(it);
    host_->RegisterStationProperty(station, false);
    ProtectionEffect effect;
    host_->GetStationEffect(station, effect);
    UpdateBothGridsByPosition(effect.x, effect.z, effect.radius);
    DropReference(stationReferences_, station->Object());   // last, as in the original: the station can go away with it
}

void cSC4ProtectionSimulator::DoOccupantChanged(IProtectionStation* station) {
    if (station->OccupantType() != kProtectionBuildingOccupantType) return;
    if (std::find(stations_.begin(), stations_.end(), station) == stations_.end()) return;
    ProtectionEffect effect;
    host_->GetStationEffect(station, effect);
    UpdateBothGridsByPosition(effect.x, effect.z, effect.radius);
}

void cSC4ProtectionSimulator::HoldReference(cRetainedReferences& references, cIGZUnknown* object) {
    if (object) references.emplace_back(object);
}

void cSC4ProtectionSimulator::DropReference(cRetainedReferences& references, cIGZUnknown* object) {
    if (!object) return;
    references.erase(std::remove_if(references.begin(), references.end(), [object](const cRetainedReference& r) { return r.get() == object; }),
                     references.end());
}

bool cSC4ProtectionSimulator::ReconcileStations(const std::vector<IProtectionStation*>& buildings, int* dropped, int* added) {
    int gone = 0, joined = 0;
    for (auto it = stations_.begin(); it != stations_.end();) {
        if (std::find(buildings.begin(), buildings.end(), *it) != buildings.end()) { ++it; continue; }
        cIGZUnknown* const object = (*it)->Object();
        it = stations_.erase(it);
        DropReference(stationReferences_, object);
        ++gone;
    }
    for (IProtectionStation* building : buildings) {
        if (!building || building->OccupantType() != kProtectionBuildingOccupantType) continue;
        if (std::find(stations_.begin(), stations_.end(), building) != stations_.end()) continue;
        ProtectionEffect effect;
        if (!host_->GetStationEffect(building, effect)) continue;
        stations_.push_back(building);
        HoldReference(stationReferences_, building->Object());
        ++joined;
    }
    // the saved coverage was made from the list as it was
    if ((gone != 0 || joined != 0) && unadjusted_) UpdateUnadjustedProtectionGrid();
    if (dropped) *dropped = gone;
    if (added) *added = joined;
    return gone != 0 || joined != 0;
}

bool cSC4ProtectionSimulator::GetStations(std::list<IProtectionStation*>& out) const {
    out = stations_;
    return !out.empty();
}

int cSC4ProtectionSimulator::GetMaxPossibleDispatchCount() {
    int total = 0;
    for (IProtectionStation* station : stations_) {
        std::uint32_t count = 0;
        host_->GetStationInfo(station, nullptr, nullptr, &count);
        total += static_cast<int>(count);
    }
    return total;
}

bool cSC4ProtectionSimulator::CanDispatch(float x, float z, bool* enough) {
    const int needed = host_->MinimumDispatchesForService();
    if (needed <= 0 || !host_->IsAboveWater(x, z)) return false;
    *enough = static_cast<unsigned>(needed) <= static_cast<unsigned>(host_->AvailableDispatchCount(host_->DispatchPurpose()));
    return true;
}

IProtectionStation* cSC4ProtectionSimulator::DispatchFromNearestStation(float x, float z, std::uint32_t* dispatchId) {
    IProtectionStation* best = nullptr;
    float bestDistance = 3.4028235e+38f;
    for (IProtectionStation* station : stations_) {
        int available = 0;
        host_->GetStationInfo(station, &available, nullptr, nullptr);
        if (available == 0) continue;
        if (!host_->LotAllowsDispatch(station)) continue;
        float position[3];
        station->Position(position);
        const float dx = position[0] - x, dz = position[2] - z;
        const float distance = std::sqrt(dx * dx + dz * dz);
        if (distance < bestDistance) {
            bestDistance = distance;
            best = station;
        }
    }
    *dispatchId = 0;
    if (best) DispatchFromStation(best, dispatchId);
    return best;
}

bool cSC4ProtectionSimulator::DispatchFromStation(IProtectionStation* station, std::uint32_t* callNumber) {
    int maskBits = 0;
    std::uint32_t base = 0, count = 0;
    host_->GetStationInfo(station, &maskBits, &base, &count);
    const auto mask = static_cast<std::uint32_t>(maskBits);
    std::uint32_t index = 0, bit = 0;
    if (*callNumber == 0) {
        while (index < count) {
            bit = 1u << (index & 31);
            if (bit & mask) break;
            ++index;
        }
    } else {
        index = *callNumber - base;
        if (count < index) return false;
        bit = 1u << (index & 31);
    }
    host_->SetStationDispatchMask(station, mask & ~bit);
    *callNumber = index + base;
    return true;
}

bool cSC4ProtectionSimulator::ReturnDispatchToStation(IProtectionStation* station, std::uint32_t callNumber) {
    int maskBits = 0;
    std::uint32_t base = 0, count = 0;
    host_->GetStationInfo(station, &maskBits, &base, &count);
    const auto mask = static_cast<std::uint32_t>(maskBits);
    const auto home = static_cast<std::uint32_t>(__builtin_popcount(mask));
    const std::uint32_t bit = 1u << ((callNumber - base) & 31);
    if (home >= count || (bit & mask) != 0) return false;
    host_->SetStationDispatchMask(station, mask | bit);
    return true;
}

void cSC4ProtectionSimulator::DoDispatchEnd(std::uint32_t dispatchId) {
    ProtectionDispatchInfo info;
    if (host_->GetDispatch(dispatchId, info) && info.origin) ReturnDispatchToStation(info.origin, info.callNumber);
}

// ---- streams ------------------------------------------------------------------------------------------------------

// The record of a city file (i386 0x0007d392, spec 11; the layout ReadCityRecord reads): version 3, the department, the walk iterator,
// the adjusted (uint8) and unadjusted (int16) grids, the stations, the cycle counters, the strike flag and day and the next call number.
// A city that came from a file writes its department and grid references back as they were read. A city that did not writes its
// own grids and a null department: the port keeps the budget department outside this class, and the original's Init answers a
// null one with a new department. The stations are always the live list (Windows 0x006f5850 writes +0x78 through 0x005daff0):
// those the host hands out as objects, the others left out so that the count matches the references that follow.
bool cSC4ProtectionSimulator::WriteCityRecord(cIGZOStream& stream) const {
    stream.SetUint16(3);
    if (fromCityFile_) {
        fileDepartment_.Write(stream);                                    // i386 +0x6c
        stream << walk_;                                                  // +0x2c
        fileAdjusted_.Write(stream);                                      // +0x70
        fileUnadjusted_.Write(stream);                                    // +0x74
    } else {
        SC4WriteGZSerializable(stream, nullptr);
        stream << walk_;
        SC4WriteGZSerializable(stream, adjusted_ ? static_cast<const cISC4SimGridBase*>(adjusted_.get()) : nullptr);
        SC4WriteGZSerializable(stream, unadjusted_ ? static_cast<const cISC4SimGridBase*>(unadjusted_.get()) : nullptr);
    }
    std::vector<cIGZUnknown*> stations;                                   // +0x78
    for (IProtectionStation* station : stations_)
        if (cIGZUnknown* object = station ? station->Object() : nullptr) stations.push_back(object);
    stream.SetUint32(std::uint32_t(stations.size()));
    for (cIGZUnknown* object : stations) SC4WriteGZSerializable(stream, object);
    stream.SetSint32(zonedCount_);                                        // +0x80
    stream.SetSint32(protectionSum_);                                     // +0x84
    stream.SetSint32(protectedCount_);                                    // +0x88
    stream.SetFloat32(averageProtection_);                                // +0x8c
    stream.SetFloat32(coverageShare_);                                    // +0x90
    stream.SetUint8(flagE8_ ? 1 : 0);                                     // +0x98 strike flag
    stream.SetUint32(valueEC_);                                           // +0x9c strike day
    stream.SetUint32(dispatchBitsInUse);                                  // +0xa0 next call number
    return !stream.GetError();
}

// Windows 0x006f5850 writes the one record (version 3) whatever the stream is.
bool cSC4ProtectionSimulator::Write(cIGZOStream& stream) const { return WriteCityRecord(stream); }

// 0x1000aa362: the record of a city file. The grids and the station occupants are references (consumed here: the grids belong to the
// unrecovered coverage model, the stations are resolved by the host elsewhere); the walk iterator and the counters are kept. A stream that is
// not a city-file segment stream (the unit tests) carries the port's own reduced format, read below.
// The original's Read stores the saved adjusted (+0x70) and unadjusted (+0x74) grids as the live ones, so a loaded city keeps
// its coverage until a station, its funding or a strike changes it. The port reads them as references (kept for writing the
// record back); a reference whose object is a grid of the live grid's element type becomes the live grid (one reference held).
void cSC4ProtectionSimulator::AdoptFileGrids() {
    cIGZUnknown* adjusted = fileAdjusted_.get();
    cIGZUnknown* unadjusted = fileUnadjusted_.get();
    if (auto* grid = adjusted ? dynamic_cast<cSC4SimGrid<std::uint8_t>*>(adjusted) : nullptr) {
        grid->AddRef();
        adjusted_ = SimGridPtr<std::uint8_t>(grid);
    }
    if (auto* grid = unadjusted ? dynamic_cast<cSC4SimGrid<std::int16_t>*>(unadjusted) : nullptr) {
        grid->AddRef();
        unadjusted_ = SimGridPtr<std::int16_t>(grid);
    }
}

bool cSC4ProtectionSimulator::ReadCityRecord(cIGZIStream& stream) {
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version > 3) return false;
    const auto skipReference = [&stream](std::uint32_t iid) {
        void* raw = nullptr;
        SC4ReadGZSerializable(stream, iid, &raw, false);
        if (raw) static_cast<cIGZUnknown*>(raw)->Release();
    };
    (void)skipReference;
    fromCityFile_ = true;
    fileDepartment_.Read(stream);                                         // i386 +0x6c (IID 0x223e2b67)
    stream >> walk_;                                                      // +0x2c
    fileAdjusted_.Read(stream);                                           // +0x70 (IID 0xc9bd939a)
    fileUnadjusted_.Read(stream);                                         // +0x74 (IID 0xc9bd939a)
    std::uint32_t stationCount = 0;
    stream.GetUint32(stationCount);                                       // +0xb8: the occupants of the stations
    stationReferences_.clear();
    stations_.clear();                                                    // they pointed at the references just dropped
    if (stationCount < 10000000u)
        for (std::uint32_t i = 0; i < stationCount && !stream.GetError(); ++i) { stationReferences_.emplace_back(); stationReferences_.back().Read(stream); }
    stream.GetSint32(zonedCount_);                                        // +0xd0
    stream.GetSint32(protectionSum_);                                     // +0xd4
    stream.GetSint32(protectedCount_);                                    // +0xd8
    stream.GetFloat32(averageProtection_);                                // +0xdc
    if (version < 3) {
        float share = 0.0f;
        stream.GetFloat32(share);
        coverageShare_ = share * 0.01f;
    } else {
        stream.GetFloat32(coverageShare_);                                // +0xe0
    }
    std::uint8_t flag = 0;
    stream.GetUint8(flag); flagE8_ = flag != 0;                           // +0xe8
    stream.GetUint32(valueEC_);                                           // +0xec
    stream.GetUint32(dispatchBitsInUse);                                  // +0xf0
    AdoptFileGrids();
    return !stream.GetError();
}

bool cSC4ProtectionSimulator::Read(cIGZIStream& stream) { return ReadCityRecord(stream); }

}  // namespace sc4
