// Combine and Split of four large tiles (app/NativeHugeTiles.cpp) on a region folder in the temporary directory.
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include <unistd.h>

#include "app/NativeHugeTiles.h"
#include "sc4/SLBuffer.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace fs = std::filesystem;

namespace {
// config.bmp as a 16 x 16 picture.
struct Host final : ISLBufferHost {
    bool GetBufferResource(const cGZPersistResourceKey&, std::int32_t, bool, cIGZBuffer**) override { return false; }
    bool HasResource(const cGZPersistResourceKey&) override { return false; }
    bool PreferOpaque() override { return false; }
    bool LoadBufferFromFile(const std::string&, std::int32_t, cIGZBuffer** out) override {
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        buffer->Init(16, 16, {kBufferColorXRGB8888, 32});
        *out = buffer;
        return true;
    }
    cIGZBuffer* CreateBuffer() override { auto* buffer = new cGZBuffer(); buffer->AddRef(); return buffer; }
};

void Write(const fs::path& path, const std::string& text) { std::ofstream(path) << text; }
std::string Text(const fs::path& path) {
    std::ifstream stream(path);
    return {std::istreambuf_iterator<char>(stream), {}};
}
}  // namespace

int main() {
    Host host;
    SetSLBufferHost(&host);
    const fs::path root = fs::temp_directory_path() / ("ocb-hugetiles-" + std::to_string(getpid()));
    const fs::path region = root / "Region", kept = region / "Combined Tiles" / "0_8";
    fs::create_directories(region);
    const std::string dir = region.string() + "/";

    native::HugeTileParts parts;
    for (int i = 0; i < 4; ++i) {
        const fs::path save = region / ("City - " + std::to_string(i) + ".sc4");
        Write(save, "part " + std::to_string(i));
        parts.saves[std::size_t(i)] = save.string();
    }
    CHECK(native::CombineHugeTile(dir, 0, 8, parts));
    CHECK(fs::exists(kept / "City - 3.sc4") && !fs::exists(region / "City - 3.sc4"));
    const fs::path city = region / "City - Big.sc4";
    Write(city, "the 512 city");

    // the bitmap cannot be written (a folder is in the way of the temporary file): the 512 city and its parts stay as they are
    fs::create_directories(region / "config.bmp.new" / "x");
    CHECK(!native::SplitHugeTile(dir, 0, 8, city.string()));
    CHECK(Text(city) == "the 512 city" && fs::exists(kept / "City - 0.sc4") && fs::exists(kept / "parts.txt"));

    fs::remove_all(region / "config.bmp.new");
    CHECK(native::SplitHugeTile(dir, 0, 8, city.string()));
    CHECK(!fs::exists(city) && !fs::exists(region / "Combined Tiles"));
    for (int i = 0; i < 4; ++i) CHECK(Text(region / ("City - " + std::to_string(i) + ".sc4")) == "part " + std::to_string(i));

    // a list that names files outside its own folder: they are not parts, and Split leaves them where they are
    fs::create_directories(kept);
    Write(root / "other.sc4", "other");
    Write(kept / "own.sc4", "own");
    Write(kept / "parts.txt", "0 ../../../other.sc4\n1 " + (root / "other.sc4").string() + "\n2 ..\n3 own.sc4\r\n");
    native::HugeTileParts read;
    CHECK(native::ReadHugeTileParts(dir, 0, 8, read));
    CHECK(read.saves[0].empty() && read.saves[1].empty() && read.saves[2].empty() && read.saves[3] == (kept / "own.sc4").string());
    CHECK(native::SplitHugeTile(dir, 0, 8, ""));
    CHECK(Text(root / "other.sc4") == "other" && Text(region / "own.sc4") == "own");

    // the tile's folder a link to another place: nothing in it is a part
    fs::create_directories(root / "elsewhere");
    fs::create_directories(region / "Combined Tiles");
    Write(root / "elsewhere" / "own.sc4", "elsewhere");
    Write(root / "elsewhere" / "parts.txt", "0 own.sc4\n");
    std::error_code error;
    fs::create_directory_symlink(root / "elsewhere", kept, error);
    // and config.bmp's temporary name a link: the file behind it is not written
    if (!error) {
        fs::create_symlink(root / "other.sc4", region / "config.bmp.new", error);
        CHECK(!native::ReadHugeTileParts(dir, 0, 8, read) && native::SplitHugeTile(dir, 0, 8, ""));
        CHECK(fs::exists(root / "elsewhere" / "parts.txt") && Text(root / "elsewhere" / "own.sc4") == "elsewhere");
        CHECK(Text(root / "other.sc4") == "other" && !fs::is_symlink(region / "config.bmp"));
    }

    fs::remove_all(root);
    SetSLBufferHost(nullptr);
    std::printf(failures ? "FAILED\n" : "app_nativehugetiles ok\n");
    return failures != 0;
}
