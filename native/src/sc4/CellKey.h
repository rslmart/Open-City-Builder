// CellKey — city cells as keys, and the save switch for cities larger than the original's 256 cells (phase 14, the 512x512
// Cities mod).
//
// The original packs a cell as (x << 8) | z in 16 bits and stores cell coordinates in single bytes, both of which only hold
// cities up to 256 cells a side. The port keeps cells 16 bits a side in memory: CellKey packs (x << 16) | z, so an ordered
// container keyed by it iterates x-major exactly as the original's 16-bit key does for every city up to 256.
//
// Saves: a city up to 256 cells writes the original's bytes (the GOG build opens it); a larger city writes 16-bit cells in
// the same places (WideCells) and a save version the GOG build refuses (SaveGame.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace sc4 {

constexpr std::uint32_t CellKey(int x, int z) { return (std::uint32_t(x) & 0xffffu) << 16 | (std::uint32_t(z) & 0xffffu); }
constexpr int CellKeyX(std::uint32_t key) { return int(key >> 16); }
constexpr int CellKeyZ(std::uint32_t key) { return int(key & 0xffffu); }

// The key of the original's expression std::uint16_t((x << 8) | z) (z unmasked: 256 carries into x, as there) for a city up to
// 256 cells, CellKey(x, z) for a larger one.
inline std::uint32_t OriginalCellKey(int x, int z);

// The hash of a CellKey: the original's 16-bit key for a cell inside 256 x 256, so a hash container keyed by cells lays out and
// iterates exactly as before for a city up to 256 cells (saves written from one keep their byte order).
struct CellKeyHash {
    std::size_t operator()(std::uint32_t key) const {
        const std::uint32_t x = key >> 16, z = key & 0xffffu;
        return x < 256u && z < 256u ? std::size_t(x << 8 | z) : std::size_t(key);
    }
};

// The original's 16-bit form, (x << 8) | z: what a save of a city up to 256 cells stores.
constexpr std::uint16_t NarrowCellKey(std::uint32_t key) { return std::uint16_t((CellKeyX(key) & 0xff) << 8 | (CellKeyZ(key) & 0xff)); }
constexpr std::uint32_t CellKeyFromNarrow(std::uint16_t narrow) { return CellKey(narrow >> 8, narrow & 0xff); }

// Whether the city being loaded, played or saved is larger than 256 cells a side: its records carry 16-bit cells. Set by
// cSC4City::SetSize for a new city and from the save's version on a load (AppCity LoadCity); it keeps the last city's value
// after that city closes.
inline bool gWideCells = false;
inline bool WideCells() { return gWideCells; }

// The largest city side the port opens (512 with the 512x512 Cities mod, 1024 with 1024x1024 Cities; the original's is 256).
constexpr int kMaxCityCells = 1024;

// The side of a table with one entry per city cell, x * side + z: the original's 256 for a city up to 256 cells (its tables
// are fixed at 0x10000 cells), 512 or 1024 for a larger one.
constexpr int CellTableSideFor(int cells) { return cells <= 256 ? 256 : (cells <= 512 ? 512 : kMaxCityCells); }
// That side for the city being loaded, played or saved; set with WideCells.
inline int gCityTableSide = 256;
inline int CityTableSide() { return gCityTableSide; }
// A save's version names the cell width and the table side before any record is read (SaveGame.h): 0x43 is a city of 257 to
// 512 cells, 0x44 and 0x45 one of 1024; every other version is a city up to 256. The city's own record is checked against it.
// 0x45 also stores random-walk list entries in 32 bits (SimStreamOps.cpp); 0x44 stored them in 16. 0x46 and 0x47 are 0x43 and 0x45
// with packed class records.
inline bool gSaveListEntries32 = false;
inline bool SaveListEntries32() { return gSaveListEntries32; }
inline void SetCellsForSaveVersion(std::uint32_t version) {
    if (version == 0x46) version = 0x43;
    if (version == 0x47) version = 0x45;
    gWideCells = version == 0x43 || version == 0x44 || version == 0x45;
    gCityTableSide = version >= 0x44 && version <= 0x45 ? kMaxCityCells : (version == 0x43 ? 512 : 256);
    gSaveListEntries32 = version == 0x45;
}
// Whether a city record's cell counts are ones a save of that table side holds: 1 to 256; 257 to 512 on the longer side; exactly
// 1024 x 1024.
constexpr bool CellCountsFitTableSide(int cellsX, int cellsZ, int side) {
    const int longer = cellsX > cellsZ ? cellsX : cellsZ;
    if (cellsX < 1 || cellsZ < 1) return false;
    return side == 256 ? longer <= 256 : (side == 512 ? longer > 256 && longer <= 512 : cellsX == kMaxCityCells && cellsZ == kMaxCityCells);
}
inline void SetCityCellCounts(int cellsX, int cellsZ) {
    const int cells = cellsX > cellsZ ? cellsX : cellsZ;
    gWideCells = cells > 256;
    gCityTableSide = CellTableSideFor(cells);
}

// A cell coordinate the original stores in one byte: one byte for a city up to 256 cells, two for a larger one.
template <class Stream> void PutCellByte(Stream& stream, int value) {
    if (WideCells()) stream.SetUint16(std::uint16_t(value));
    else stream.SetUint8(std::uint8_t(value));
}
// A 16-bit cell read from a save names a cell of the city's tables (x * side + z): one at or past the side would index outside
// them. It reads as 0 and the load is refused (AppCity LoadCity asks CityLoadRefused before the city is brought up; the readers
// themselves cannot fail a load). The first refusal is reported.
inline bool gCityLoadRefused = false;
inline bool CityLoadRefused() { return gCityLoadRefused; }
// Why the last load failed, where that is known (a damaged packed save, DBSegment.cpp): the first reason. For the player.
inline std::string gCityLoadFault;
inline const std::string& CityLoadFault() { return gCityLoadFault; }
inline void SetCityLoadFault(const std::string& fault) { if (gCityLoadFault.empty()) gCityLoadFault = fault; }
inline void SetCityLoadRefused(bool refused) {
    gCityLoadRefused = refused;
    if (!refused) gCityLoadFault.clear();   // a load begins
}
inline std::uint16_t LoadedWideCell(std::uint32_t value, const char* record) {
    if (value < std::uint32_t(gCityTableSide)) return std::uint16_t(value);
    if (!gCityLoadRefused) std::fprintf(stderr, "city: %s %u in a save of a city %d cells a side: refused\n", record, value, gCityTableSide);
    gCityLoadRefused = true;
    return 0;
}
template <class Stream, class T> void GetCellByte(Stream& stream, T& value) {
    if (WideCells()) { std::uint16_t v = 0; stream.GetUint16(v); value = T(LoadedWideCell(v, "cell")); }
    else { std::uint8_t v = 0; stream.GetUint8(v); value = T(v); }
}
// A cell key the original stores as (x << 8) | z in 16 bits: that for a city up to 256 cells, the 32-bit CellKey for a larger one.
template <class Stream> void PutCellKey16(Stream& stream, std::uint32_t key) {
    if (WideCells()) stream.SetUint32(key);
    else stream.SetUint16(NarrowCellKey(key));
}
template <class Stream> void GetCellKey16(Stream& stream, std::uint32_t& key) {
    if (WideCells()) {
        stream.GetUint32(key);
        key = CellKey(LoadedWideCell(key >> 16, "cell key x"), LoadedWideCell(key & 0xffffu, "cell key z"));
        return;
    }
    std::uint16_t narrow = 0;
    stream.GetUint16(narrow);
    key = CellKeyFromNarrow(narrow);
}

inline std::uint32_t OriginalCellKey(int x, int z) {
    return WideCells() ? CellKey(x, z) : CellKeyFromNarrow(std::uint16_t((x << 8) | z));
}

// A cell coordinate the original keeps in a byte: truncated to 8 bits as there for a city up to 256 cells, whole for a larger one.
inline std::uint16_t CellCoord(int value) { return WideCells() ? std::uint16_t(value) : std::uint16_t(std::uint8_t(value)); }
// The same for a value read from a save wider than a cell (old lot records): checked as the cells GetCellByte reads.
inline std::uint16_t LoadedCellCoord(int value) { return WideCells() ? LoadedWideCell(std::uint32_t(value), "cell") : std::uint16_t(std::uint8_t(value)); }

// A compressed route's absolute cell (its header and its jumps): x, z as one byte each in the original; in a 512-cell city two
// bytes each, low byte first. Read with the cursor; past the end reads 0, as the original's readers do.
inline void PutRouteCell(std::vector<std::uint8_t>& out, int x, int z) {
    if (!WideCells()) {
        out.push_back(std::uint8_t(x));
        out.push_back(std::uint8_t(z));
        return;
    }
    for (int v : {x, z}) {
        out.push_back(std::uint8_t(v));
        out.push_back(std::uint8_t(v >> 8));
    }
}
inline int GetRouteCellValue(const std::vector<std::uint8_t>& data, std::size_t& cursor) {
    int value = cursor < data.size() ? data[cursor] : 0;
    ++cursor;
    if (WideCells()) {
        value |= (cursor < data.size() ? data[cursor] : 0) << 8;
        ++cursor;
    }
    return value;
}

}  // namespace sc4
