// City-file helpers of the application (SC4OpenSaveGame .. SC4CreateCitySerialNumber, 0x1001e9090..0x1001e9ff4).
//  * The save version lives in a 4-byte record {0xea3ff4f5, 0xea3ff506, 0xea3ff4f5}; a file without it counts as version
//    0x41 (when the record exists but cannot be read the version is 0). The Windows build writes 0x41 and loads 0x3e..0x41
//    (0x005dbf30 / 0x005dbfa0 and their callers); the Mac 64-bit build writes 0x42 (64-bit object ids, DBSegment.h). The port
//    writes 0x41 with 32-bit ids, so the Windows game opens its saves, and loads 0x3e..0x47: Mac saves and the saves of
//    earlier port builds stay playable. 0x43 is the port's own (phase 14): a city larger than 256 cells a side, 32-bit ids
//    and 16-bit cells (CellKey.h); the Windows build refuses it. The version is read before any object, so it decides the
//    cell width of every record of the file. 0x44 is a 1024-cell city (the 1024x1024 Cities mod): as 0x43, and each
//    occupant's box of occupant-manager cells is four 16-bit values (its grid is 320 cells a side); builds before it skip the file.
//  * The regional city record {0xca027edb, 0xca027ee1, 0} (stream version 1) holds the region's view of the city; the
//    object is created through COM (class 0x6a037c24) or, when that fails, by the host's factory.
//  * String records are {0x2026960b, group, instance} serial records holding one string.
//  * City serial numbers: the seconds since 1 Jan 2000 (local time) shifted left by four, plus a random nibble.
#pragma once
#include "platform/Hook.h"
#include <atomic>
#include <cstdint>
#include <functional>

#include "gz/cIGZPersistDBSegment.h"
#include "gz/cIGZString.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "sc4/ISC4RegionalCity.h"

namespace sc4 {

struct SaveGameServices {
    platform::Hook<"SaveGameServices::createCitySegment", cIGZPersistDBSegment*()> createCitySegment;     // new cSC4DBSegment (AddRef'd)
    platform::Hook<"SaveGameServices::createRegionalCity", cISC4RegionalCity*()> createRegionalCity;       // new cSC4RegionalCity (AddRef'd) when COM has none
};
SaveGameServices& GetSaveGameServices();

constexpr std::uint32_t kLoadSaveVersionDefault = 0x41, kLoadSaveVersionOldest = 0x3e, kLoadSaveVersionNewest = 0x47;
constexpr std::uint32_t kLoadSaveVersionWideCells = 0x43;   // port: a city of 257 to 512 cells (WideCells)
constexpr std::uint32_t kLoadSaveVersionGiantCells = 0x44;   // port: a 1024-cell city (the same, and occupant boxes of 16 bits)
constexpr std::uint32_t kLoadSaveVersionGiantLists = 0x45;   // port: the same, and random-walk list entries of 32 bits (written since)
constexpr std::uint32_t kLoadSaveVersionPackedWide = 0x46, kLoadSaveVersionPackedGiant = 0x47;   // port: as 0x43 and 0x45, with packed class records (gz/PackedObjectList.h)
// Port: the player's setting (Play Options, app/NativeAutoSave.h). A city up to 256 cells is saved the same either way.
inline std::atomic<bool> g_packLargeCities{true};
std::uint32_t SC4ReadAppLoadSaveVersion(cIGZPersistDBSegment* segment);       // @ 0x1001e9148
bool SC4WriteAppLoadSaveVersion(cIGZPersistDBSegment* segment);               // @ 0x1001e9585; port: and has the segment pack its lists if the version says so
cIGZPersistDBSegment* SC4OpenSaveGame(const cIGZString& path, bool write, bool requireKnownVersion);   // @ 0x1001e9090
bool SC4CloseSaveGame(cIGZPersistDBSegment* segment);                         // @ 0x1001e91b6
bool SC4ReadStringRecord(cIGZPersistDBSegment* segment, std::uint32_t group, std::uint32_t instance, cIGZString& out);   // @ 0x1001e9453
bool SC4WriteStringRecord(cIGZPersistDBSegment* segment, std::uint32_t group, std::uint32_t instance, const cIGZString& value);   // @ 0x1001e94ea
bool SC4ReadRegionalCity(cIGZPersistDBSegment* segment, cRZAutoRefCount<cISC4RegionalCity>& out);   // @ 0x1001e9603
bool SC4WriteRegionalCity(cIGZPersistDBSegment* segment, cISC4RegionalCity* city);                  // @ 0x1001e97dc
bool SC4WriteRegionalCity(const cIGZString& path, cISC4RegionalCity* city);                          // @ 0x1001e9799
std::uint32_t SC4CreateCitySerialNumber();                                    // @ 0x1001e9ff4
// The regional city record of the save game at `path` (opened for reading, closed again).
bool SC4ReadRegionalCity(const cIGZString& path, cRZAutoRefCount<cISC4RegionalCity>& out);
// A city's save file in `directory`: "City - <name>.sc4", sanitized; while that file exists and is not this city's (same
// serial, or a city without one, when `serial` is not 0), " (2)", " (3)" ... before the extension (i386 0x001639a6).
void SC4CreateSavePathForCity(const cIGZString& directory, const cIGZString& cityName, std::uint32_t serial, cRZString& out);

}  // namespace sc4
