// Combine and Split of four tiles (app/NativeHugeTiles.cpp), and the end of an interrupted one when the region opens
// (cSC4Region::Init), on a region folder in the temporary directory.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>

#include <sys/wait.h>
#include <unistd.h>

#include "app/NativeHugeTiles.h"
#include "sc4/SLBuffer.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace fs = std::filesystem;

namespace {
// config.bmp: the 24-bit BMP Combine and Split write.
struct Host final : ISLBufferHost {
    bool GetBufferResource(const cGZPersistResourceKey&, std::int32_t, bool, cIGZBuffer**) override { return false; }
    bool HasResource(const cGZPersistResourceKey&) override { return false; }
    bool PreferOpaque() override { return false; }
    bool LoadBufferFromFile(const std::string& path, std::int32_t, cIGZBuffer** out) override {
        std::ifstream stream(path, std::ios::binary);
        const std::string file{std::istreambuf_iterator<char>(stream), {}};
        if (file.size() < 54 || file.compare(0, 2, "BM") != 0) return false;
        const auto byte = [&](std::size_t at) { return std::uint32_t(static_cast<unsigned char>(file[at])); };
        const std::uint32_t width = byte(18), height = byte(22), stride = (width * 3 + 3) & ~3u;   // (under 256 a side)
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        buffer->Init(width, height, {kBufferColorXRGB8888, 32});
        for (std::uint32_t row = 0; row < height; ++row)
            for (std::uint32_t col = 0; col < width; ++col) {
                const std::size_t at = 54 + (height - 1 - row) * stride + col * 3;
                buffer->SetPixel(col, row, byte(at + 2) << 16 | byte(at + 1) << 8 | byte(at));
            }
        *out = buffer;
        return true;
    }
    cIGZBuffer* CreateBuffer() override { auto* buffer = new cGZBuffer(); buffer->AddRef(); return buffer; }
};

// The region's own host: no city is read, so the saves stay where Init's recovery leaves them.
struct RegionFiles final : IRegionHost {
    std::string regions;
    void GetRegionDirectory(cRZString& out) override { out = cRZString(regions.c_str()); }
    void GetRegionDownloadDirectory(cRZString&) override {}
    bool ReadRegionalCity(const cIGZString&, cISC4RegionalCity**) override { return false; }
    bool WriteRegionalCity(const cIGZString&, cISC4RegionalCity*) override { return false; }
    void CreateSavePathForCity(const cIGZString&, const cIGZString&, std::uint32_t, cRZString&) override {}
    std::uint32_t CreateCitySerialNumber() override { return 1; }
    int ReadBinaryRecordToFile(const cGZPersistResourceKey&, const cIGZString&) override { return -1; }
    bool HasResource(const cGZPersistResourceKey&) override { return false; }
    std::uint32_t RandomUint32UniformBelow(std::uint32_t) override { return 0; }
    void SetTutorialActive(int, bool) override {}
    void SettleCombinedTiles(const cRZString& directory, cISC4Region& region) override {
        std::vector<cISC4Region::cLocation> locations;
        region.GetCityLocations(locations);
        native::SettleHugeTiles(directory.ToChar(), locations);
    }
    void GetCityPosition(const cISC4RegionalCity*, int&, int&) override {}
    void GetCitySize(const cISC4RegionalCity*, int&, int&) override {}
    void SetCityPosition(cISC4RegionalCity*, int, int, bool) override {}
    std::uint32_t GetCitySerialNumber(const cISC4RegionalCity*) override { return 0; }
    void SetCitySerialNumber(cISC4RegionalCity*, std::uint32_t) override {}
    void GetCitySaveFilePath(const cISC4RegionalCity*, cRZString&) override {}
    void SetCitySaveFilePath(cISC4RegionalCity*, const cIGZString&) override {}
    void GetCityName(const cISC4RegionalCity*, cRZString&) override {}
    std::uint32_t GetTutorialGUID(const cISC4RegionalCity*) override { return 0; }
    void SetTutorialGUID(cISC4RegionalCity*, std::uint32_t) override {}
};
void OpenRegion() {
    cSC4Region region;
    region.SetDirectoryName(cRZString("Region"));
    region.Init();
}

void Write(const fs::path& path, const std::string& text) { std::ofstream(path) << text; }
std::string Text(const fs::path& path) {
    std::ifstream stream(path);
    return {std::istreambuf_iterator<char>(stream), {}};
}
// Every file under `dir` with its bytes.
std::map<std::string, std::string> Files(const fs::path& dir) {
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::recursive_directory_iterator(dir))
        if (entry.is_regular_file()) files[fs::relative(entry.path(), dir).string()] = Text(entry.path());
    return files;
}

// The new-region dialog's sizes: 32 squares a side writes the bitmap it always did (all yellow, 24-bit, bottom-up); 48 and 64
// are read back by the region's own config.bmp reader as that many 512x512 tiles, up to the far corner.
void RegionSizes(const fs::path& region) {
    const std::string dir = region.string() + "/";
    std::string expected = std::string("BM") + '\x36' + '\x0c' + std::string(6, '\0') + '\x36' + std::string(3, '\0') + '\x28' + std::string(3, '\0');
    for (int i = 0; i < 2; ++i) expected += '\x20' + std::string(3, '\0');   // 32 wide, 32 high
    expected += std::string("\x01\0\x18\0", 4) + std::string(4, '\0') + std::string("\0\x0c\0\0", 4);
    for (int i = 0; i < 2; ++i) expected += std::string("\x13\x0b\0\0", 4);
    expected += std::string(8, '\0');
    for (int i = 0; i < 32 * 32; ++i) expected += std::string("\0\xff\xff", 3);
    CHECK(native::MakeHugeTileRegion(dir) && Text(region / "config.bmp") == expected);
    CHECK(native::MakeHugeTileRegion(dir, 32) && Text(region / "config.bmp") == expected);
    for (int side : {48, 64}) {
        CHECK(native::MakeHugeTileRegion(dir, side));
        CHECK(Text(region / "config.bmp").size() == std::size_t(54 + side * side * 3));
        cSC4Region read;
        read.SetDirectoryName(cRZString("Region"));
        read.Init();
        std::vector<cISC4Region::cLocation> tiles;
        read.GetCityLocations(tiles);
        std::set<std::pair<int, int>> at;
        for (const cISC4Region::cLocation& tile : tiles)
            if (tile.size == 3 && tile.x % 8 == 0 && tile.z % 8 == 0 && tile.x < side && tile.z < side) at.insert({tile.x, tile.z});
        CHECK(tiles.size() == std::size_t(side / 8) * (side / 8) && at.size() == tiles.size() && at.count({side - 8, side - 8}));
    }
}

// Four 512x512 tiles, each combined from four large ones, into one 1024x1024 tile and back; then both stopped in the middle.
void GiantTile(const fs::path& region) {
    const std::string dir = region.string() + "/";
    CHECK(native::MakeHugeTileRegion(dir));
    native::HugeTileParts parts;
    for (int i = 0; i < 4; ++i) {
        const fs::path inner = region / "Combined Tiles" / (std::to_string((i & 1) * 8) + "_" + std::to_string((i >> 1) * 8));
        fs::create_directories(inner);
        Write(inner / "Large.sc4", "large " + std::to_string(i));
        Write(inner / "parts.txt", "0 Large.sc4\n1 -\n2 -\n3 -\n");
        const fs::path save = region / (i == 1 ? " City - 1.sc4" : "City - " + std::to_string(i) + ".sc4");   // (a name may begin with a space)
        Write(save, "tile " + std::to_string(i) + std::string("\0\r\n", 3));
        parts.saves[std::size_t(i)] = save.string();
    }
    const auto before = Files(region);
    const fs::path kept = region / "Combined Tiles" / "0_0_16", city = region / "City - Big.sc4";

    fs::create_directories(region / "config.bmp.new" / "x");   // the bitmap cannot be written
    CHECK(!native::CombineHugeTile(dir, 0, 0, 16, parts));
    fs::remove_all(region / "config.bmp.new");
    CHECK(Files(region) == before && !fs::exists(kept));

    CHECK(native::CombineHugeTile(dir, 0, 0, 16, parts));
    native::HugeTileParts read;
    CHECK(native::ReadHugeTileParts(dir, 0, 0, 16, read) && !read.damaged && read.saves[1] == (kept / " City - 1.sc4").string());
    CHECK(Text(kept / "City - 3.sc4") == before.at("City - 3.sc4") && !fs::exists(kept / "pending") && Text(region / "config.bmp") != before.at("config.bmp"));
    const auto combined = Files(region);
    OpenRegion();   // no marker: nothing is touched
    CHECK(Files(region) == combined);
    Write(kept / "pending", "");   // stopped after the paint: only the marker goes
    OpenRegion();
    CHECK(Files(region) == combined);
    CHECK(native::SplitHugeTile(dir, 0, 0, 16, ""));
    CHECK(Files(region) == before);

    // Combine stopped before the paint: two saves moved, the list cut off; not while config.bmp cannot be read
    fs::create_directories(kept);
    Write(kept / "pending", "");
    Write(kept / "parts.txt", "0 Ci");
    fs::rename(region / "City - 0.sc4", kept / "City - 0.sc4");
    fs::rename(region / "City - 2.sc4", kept / "City - 2.sc4");
    CHECK(native::ReadHugeTileParts(dir, 0, 0, 16, read) && read.damaged);
    for (const char* unreadable : {"", "not a bitmap"}) {
        if (*unreadable) Write(region / "config.bmp", unreadable);
        else fs::remove(region / "config.bmp");
        const auto stopped = Files(region);
        OpenRegion();
        CHECK(Files(region) == stopped);
    }
    std::ofstream(region / "config.bmp", std::ios::binary) << before.at("config.bmp");
    OpenRegion();
    CHECK(Files(region) == before && !fs::exists(kept));

    // Split stopped after the paint with one save back, and so was the first recovery
    CHECK(native::CombineHugeTile(dir, 0, 0, 16, parts));
    Write(city, "the 1024 city");
    for (int run = 1; run <= 2; ++run) {
        const pid_t child = fork();
        if (child == 0) {
            setenv("SC4_HUGETILESTOP", "1", 1);
            if (run == 1) native::SplitHugeTile(dir, 0, 0, 16, city.string());
            else OpenRegion();
            std::_Exit(0);
        }
        int status = 0;
        CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 86);
        CHECK(std::distance(fs::directory_iterator(kept), fs::directory_iterator()) == 6 - run && fs::exists(kept / "pending"));
    }
    for (int run = 0; run < 2; ++run) {
        OpenRegion();
        CHECK(Files(region) == before && !fs::exists(kept));
    }
}
}  // namespace

int main() {
    Host host;
    SetSLBufferHost(&host);
    const fs::path root = fs::temp_directory_path() / ("ocb-hugetiles-" + std::to_string(getpid()));
    const fs::path region = root / "Region", kept = region / "Combined Tiles" / "0_8";
    fs::create_directories(region);
    const std::string dir = region.string() + "/";
    CHECK(native::MakeHugeTileRegion(dir));

    native::HugeTileParts parts;
    for (int i = 0; i < 4; ++i) {
        const fs::path save = region / ("City - " + std::to_string(i) + ".sc4");
        Write(save, "part " + std::to_string(i));
        parts.saves[std::size_t(i)] = save.string();
    }
    CHECK(native::CombineHugeTile(dir, 0, 8, 8, parts));
    CHECK(fs::exists(kept / "City - 3.sc4") && !fs::exists(region / "City - 3.sc4"));
    const fs::path city = region / "City - Big.sc4";
    Write(city, "the 512 city");

    // the bitmap cannot be written (a folder is in the way of the temporary file): the 512 city and its parts stay as they are
    fs::create_directories(region / "config.bmp.new" / "x");
    CHECK(!native::SplitHugeTile(dir, 0, 8, 8, city.string()));
    CHECK(Text(city) == "the 512 city" && fs::exists(kept / "City - 0.sc4") && fs::exists(kept / "parts.txt"));

    fs::remove_all(region / "config.bmp.new");
    CHECK(native::SplitHugeTile(dir, 0, 8, 8, city.string()));
    CHECK(!fs::exists(city) && !fs::exists(region / "Combined Tiles"));
    for (int i = 0; i < 4; ++i) CHECK(Text(region / ("City - " + std::to_string(i) + ".sc4")) == "part " + std::to_string(i));

    // a list that names files outside its own folder: they are not parts, and Split leaves them where they are
    fs::create_directories(kept);
    Write(root / "other.sc4", "other");
    Write(kept / "own.sc4", "own");
    Write(kept / "parts.txt", "0 ../../../other.sc4\n1 " + (root / "other.sc4").string() + "\n2 ..\n3 own.sc4\r\n");
    native::HugeTileParts read;
    CHECK(native::ReadHugeTileParts(dir, 0, 8, 8, read));
    CHECK(read.damaged && read.saves[0].empty() && read.saves[1].empty() && read.saves[2].empty() && read.saves[3] == (kept / "own.sc4").string());
    CHECK(native::SplitHugeTile(dir, 0, 8, 8, ""));
    CHECK(Text(root / "other.sc4") == "other" && Text(region / "own.sc4") == "own");

    // the list itself a link, or longer than one Combine writes: not read
    fs::create_directories(kept);
    Write(kept / "own.sc4", "own");
    Write(root / "list.txt", "0 own.sc4\n1 -\n2 -\n3 -\n");
    fs::create_symlink(root / "list.txt", kept / "parts.txt");
    CHECK(native::ReadHugeTileParts(dir, 0, 8, 8, read) && read.damaged && read.saves[0].empty());
    fs::remove(kept / "parts.txt");
    Write(kept / "parts.txt", std::string(0x4000, '\n') + Text(root / "list.txt"));
    CHECK(native::ReadHugeTileParts(dir, 0, 8, 8, read) && read.damaged && read.saves[0].empty());
    fs::remove_all(region / "Combined Tiles");

    // the tile's folder a link to another place: nothing in it is a part, and Split does nothing
    fs::create_directories(root / "elsewhere");
    fs::create_directories(region / "Combined Tiles");
    Write(root / "elsewhere" / "own.sc4", "elsewhere");
    Write(root / "elsewhere" / "parts.txt", "0 own.sc4\n");
    std::error_code error;
    fs::create_directory_symlink(root / "elsewhere", kept, error);
    // and config.bmp's temporary name a link: the file behind it is not written
    if (!error) {
        Write(root / "elsewhere" / "pending", "");
        native::SettleHugeTiles(dir, {{0, 0, 2}});   // nor does the recovery follow it
        CHECK(fs::exists(root / "elsewhere" / "pending") && Text(root / "elsewhere" / "own.sc4") == "elsewhere");
        fs::create_symlink(root / "other.sc4", region / "config.bmp.new", error);
        CHECK(native::ReadHugeTileParts(dir, 0, 8, 8, read) && read.damaged && read.saves[0].empty());
        Write(city, "the 512 city");
        CHECK(!native::SplitHugeTile(dir, 0, 8, 8, city.string()) && Text(city) == "the 512 city");
        fs::remove(kept);
        CHECK(native::SplitHugeTile(dir, 0, 8, 8, ""));
        CHECK(fs::exists(root / "elsewhere" / "parts.txt") && Text(root / "elsewhere" / "own.sc4") == "elsewhere");
        CHECK(Text(root / "other.sc4") == "other" && !fs::is_symlink(region / "config.bmp"));
    }

    fs::remove_all(region);
    fs::create_directories(region);
    RegionFiles files;
    files.regions = root.string() + "/";
    SetRegionHost(&files);
    RegionSizes(region);
    GiantTile(region);
    SetRegionHost(nullptr);

    fs::remove_all(root);
    SetSLBufferHost(nullptr);
    std::printf(failures ? "FAILED\n" : "app_nativehugetiles ok\n");
    return failures != 0;
}
