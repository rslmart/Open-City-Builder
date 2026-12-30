// City-file helpers: the save version record, open / close, string records, the serial number, a new city's save path
// (" (n)" while the name is taken), and a real city file.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <unistd.h>

#include "rz/cRZString.h"
#include "sc4/CellKey.h"
#include "sc4/DBSegment.h"
#include "sc4/SaveGame.h"
#include "sc4/cSTETerrain.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
// an object for a save's lists
struct Listed final : cIGZSerializable {
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != sc4::kGZIID_cIGZSerializable) return false;
        *out = static_cast<cIGZSerializable*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Write(cIGZOStream& s) const override { return s.SetUint32(7); }
    bool Read(cIGZIStream&) override { return false; }
    std::uint32_t GetGZCLSID() const override { return 0xaaaa0001; }
};
}  // namespace

// Combine takes its terrain from a packed save as from a plain one, opened and read as OpenParts does (SC4OpenSaveGame, ReadPart).
// Parts of a 1024x1024 tile are 512 cities, so packed unless that is switched off.
static void TestPackedPartTerrain(const std::string& path) {
    sc4::cSTETerrain made;
    made.Init(4, 4, sc4::TerrainTuning{});
    std::vector<float> want;
    for (std::size_t i = 0; i < made.Vertices().size(); ++i) want.push_back(made.Vertices()[i].altitude = 250.0f + 1.25f * float(i));
    made.SetTerrainTypeRaw(2);
    for (const bool packed : {false, true}) {
        sc4::SetCityCellCounts(512, 512);
        sc4::g_packLargeCities = packed;
        cIGZPersistDBSegment* writer = sc4::SC4OpenSaveGame(cRZString(path.c_str()), true, false);
        CHECK(writer && sc4::SC4WriteAppLoadSaveVersion(writer) && made.Save(writer));
        if (!writer) continue;
        Listed listed;
        sc4::cISC4DBSegmentOStream* stream = nullptr;
        CHECK(static_cast<sc4::cSC4DBSegment*>(writer)->OpenOStream({0x10101010, 0x20202020, 1}, &stream, true));
        if (stream) {
            CHECK(sc4::SC4WriteGZSerializable(*stream, &listed) && static_cast<sc4::cSC4DBSegment*>(writer)->CloseOStream(stream));
            stream->Release();
        }
        CHECK(sc4::SC4CloseSaveGame(writer));

        cIGZPersistDBSegment* reader = sc4::SC4OpenSaveGame(cRZString(path.c_str()), false, true);
        CHECK(reader != nullptr);
        if (!reader) continue;
        CHECK(sc4::SC4ReadAppLoadSaveVersion(reader) == (packed ? 0x46u : 0x43u));
        std::vector<std::uint8_t> list;
        std::uint32_t first = 0;
        CHECK(sc4::SC4ReadBinaryRecord(reader, {0xaaaa0001, sc4::kClassObjectGroup, 0}, list, 1000) && list.size() >= 4);
        if (list.size() >= 4) std::memcpy(&first, list.data(), 4);
        CHECK((first == PackedBlockHeader::kBlockMagic) == packed);
        std::vector<float> altitudes;
        std::int32_t type = 0;
        CHECK(sc4::cSTETerrain::ReadPart(reader, 4, 4, altitudes, type) && altitudes == want && type == 2);
        sc4::SC4CloseSaveGame(reader);
        unlink(path.c_str());
    }
    sc4::g_packLargeCities = true;
    sc4::SetCityCellCounts(256, 256);
}

int main() {
    sc4::GetSaveGameServices().createCitySegment = []() -> cIGZPersistDBSegment* {
        auto* segment = new sc4::cSC4DBSegment();
        segment->AddRef();
        return segment->AsIGZPersistDBSegment();
    };
    const std::string path = "/tmp/sc4_savegame_test_" + std::to_string(getpid()) + ".sc4";
    {
        cIGZPersistDBSegment* segment = sc4::SC4OpenSaveGame(cRZString(path.c_str()), true, false);
        CHECK(segment != nullptr);
        if (segment) {
            CHECK(sc4::SC4ReadAppLoadSaveVersion(segment) == sc4::kLoadSaveVersionDefault);     // no marker yet
            CHECK(sc4::SC4WriteAppLoadSaveVersion(segment));
            CHECK(sc4::SC4WriteStringRecord(segment, 0x11, 0x22, cRZString("hello city")));
            cRZString back;
            CHECK(sc4::SC4ReadStringRecord(segment, 0x11, 0x22, back) && std::string(back.ToChar()) == "hello city");
            CHECK(!sc4::SC4ReadStringRecord(segment, 0x11, 0x23, back));
            CHECK(sc4::SC4CloseSaveGame(segment));
        }
    }
    {
        cIGZPersistDBSegment* segment = sc4::SC4OpenSaveGame(cRZString(path.c_str()), false, true);
        CHECK(segment != nullptr);
        if (segment) {
            CHECK(sc4::SC4ReadAppLoadSaveVersion(segment) == 0x41);   // what the Windows build writes (0x005dbfa0)
            cRZString back;
            CHECK(sc4::SC4ReadStringRecord(segment, 0x11, 0x22, back));
            sc4::SC4CloseSaveGame(segment);
        }
    }
    // The versions a load accepts: 0x3e..0x47 (0x42 = the Mac 64-bit build's saves and earlier port saves, 0x43 = the port's
    // 512-cell cities, 0x44 and 0x45 = its 1024-cell cities, 0x46 and 0x47 = both packed); 0x3d and 0x48 are refused when a known version is required.
    for (const std::uint32_t version : {0x3du, 0x3eu, 0x41u, 0x42u, 0x43u, 0x44u, 0x45u, 0x46u, 0x47u, 0x48u}) {
        cIGZPersistDBSegment* writer = sc4::SC4OpenSaveGame(cRZString(path.c_str()), true, false);
        CHECK(writer != nullptr);
        if (!writer) continue;
        std::uint32_t value = version;
        CHECK(writer->WriteRecord(cGZPersistResourceKey{0xea3ff4f5, 0xea3ff506, 0xea3ff4f5}, &value, 4));
        sc4::SC4CloseSaveGame(writer);
        cIGZPersistDBSegment* reader = sc4::SC4OpenSaveGame(cRZString(path.c_str()), false, true);
        const bool loadable = version >= 0x3e && version <= 0x47;
        CHECK((reader != nullptr) == loadable);
        if (reader) {
            CHECK(sc4::SC4ReadAppLoadSaveVersion(reader) == version);
            sc4::SC4CloseSaveGame(reader);
        }
    }
    // the version and the packed lists go together: larger cities only, and only with the setting on
    for (const int cells : {256, 512, 1024})
        for (const bool on : {true, false}) {
            sc4::SetCityCellCounts(cells, cells);
            sc4::g_packLargeCities = on;
            cIGZPersistDBSegment* writer = sc4::SC4OpenSaveGame(cRZString(path.c_str()), true, false);
            CHECK(writer && sc4::SC4WriteAppLoadSaveVersion(writer));
            const std::uint32_t version = sc4::SC4ReadAppLoadSaveVersion(writer);
            CHECK(version == (cells == 256 ? 0x41u : cells == 512 ? (on ? 0x46u : 0x43u) : (on ? 0x47u : 0x45u)));
            CHECK(static_cast<sc4::cSC4DBSegment*>(writer)->PacksLists() == (on && cells > 256) && sc4::SaveVersionPacksLists(version) == (on && cells > 256));
            sc4::SC4CloseSaveGame(writer);
            sc4::SetCellsForSaveVersion(version);
            CHECK(sc4::CityTableSide() == cells && sc4::WideCells() == (cells > 256) && sc4::SaveListEntries32() == (cells == 1024));
        }
    sc4::g_packLargeCities = true;
    sc4::SetCityCellCounts(256, 256);
    std::remove(path.c_str());
    TestPackedPartTerrain(path + ".part");
    CHECK(sc4::SC4OpenSaveGame(cRZString("/tmp/definitely/missing.sc4"), false, true) == nullptr);

    // the serial number: seconds since 2000 shifted left four bits
    const std::uint32_t serial = sc4::SC4CreateCitySerialNumber();
    CHECK((serial >> 4) > 100000000u / 16 * 0 && serial != 0);

    // a city file of the game itself (read only)
    const char* home = std::getenv("HOME");
    const std::string city = std::string(home ? home : "") + "/Library/Application Support/Steam/steamapps/common/SimCity 4 Deluxe/Sim City 4 Deluxe Edition.app/Contents/GameData/Regions/Timbuktu/City - New City (25).sc4";
    if (access(city.c_str(), R_OK) == 0) {
        cIGZPersistDBSegment* segment = sc4::SC4OpenSaveGame(cRZString(city.c_str()), false, true);
        CHECK(segment != nullptr);
        if (segment) {
            const std::uint32_t version = sc4::SC4ReadAppLoadSaveVersion(segment);
            std::printf("game city version %u\n", version);
            CHECK(version >= 0x3e && version <= 0x42);
            sc4::SC4CloseSaveGame(segment);
        }
    }
    // SC4CreateSavePathForCity: "City - <name>.sc4" in the folder; a file already there (not this city's) moves the new one to
    // " (2)", then " (3)"; the name is sanitized.
    {
        const std::string folder = "/tmp/sc4_savegame_paths_" + std::to_string(getpid()) + "/";
        std::filesystem::create_directories(folder);
        cRZString out;
        sc4::SC4CreateSavePathForCity(cRZString(folder.c_str()), cRZString("New City"), 0, out);
        CHECK(std::string(out.ToChar()) == folder + "City - New City.sc4");
        std::ofstream(folder + "City - New City.sc4") << "x";
        sc4::SC4CreateSavePathForCity(cRZString(folder.c_str()), cRZString("New City"), 0, out);
        CHECK(std::string(out.ToChar()) == folder + "City - New City (2).sc4");
        std::ofstream(folder + "City - New City (2).sc4") << "x";
        sc4::SC4CreateSavePathForCity(cRZString(folder.c_str()), cRZString("New City"), 0, out);
        CHECK(std::string(out.ToChar()) == folder + "City - New City (3).sc4");
        std::filesystem::remove_all(folder);
    }
    if (failures == 0) std::puts("sc4_savegame: all passed");
    return failures ? 1 : 0;
}
