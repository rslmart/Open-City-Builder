// NativeHugeTiles — Combine and Split on the region screen (phase 14). See NativeHugeTiles.h.
#include "app/NativeHugeTiles.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <fstream>
#include <sstream>
#include <system_error>
#include <vector>

#include "gz/Buffer.h"
#include "rz/cRZString.h"
#include "sc4/Region.h"
#include "sc4/SLBuffer.h"

namespace native {
namespace {

namespace fs = std::filesystem;

constexpr const char* kPartsFile = "parts.txt";

fs::path CombinedDir(const std::string& regionDir, int x, int z) {
    return fs::path(regionDir) / "Combined Tiles" / (std::to_string(x) + "_" + std::to_string(z));
}

bool Debug() { return std::getenv("SC4_DEBUG") != nullptr; }

struct Square {
    int x, z, side;
    std::uint8_t r, g, b;
};

// config.bmp read through the loader the region parser uses (any format it reads), the squares painted (`squares` is given the
// bitmap's width and height), and written back as an uncompressed 24-bit bottom-up BMP of the same size (the format the region
// tools and the original read). `side` > 0: a new black side x side bitmap instead of the file's own.
bool PaintConfigBitmap(const std::string& regionDir, const std::function<std::vector<Square>(int, int)>& makeSquares, int side = 0) {
    const std::string path = regionDir + "config.bmp";
    int width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    if (side > 0) {
        width = height = side;
        rgb.assign(static_cast<std::size_t>(side) * side * 3, 0);
    } else {
        cSLBuffer buffer(cRZString(path.c_str()), static_cast<std::int32_t>(kRegionConfigBitmapColorType), true);
        cIGZBuffer* pixels = buffer.GetBuffer();
        if (!pixels) return false;
        const cRZRect* area = pixels->GetBufferArea();
        width = area->right - area->left;
        height = area->bottom - area->top;
        if (width <= 0 || height <= 0) return false;
        rgb.resize(static_cast<std::size_t>(width) * height * 3);
        for (int row = 0; row < height; ++row)
            for (int col = 0; col < width; ++col) {
                std::uint8_t r = 0, g = 0, b = 0;
                pixels->ConvertNativeValueToRGB(pixels->GetPixel(std::uint32_t(col), std::uint32_t(row)), r, g, b);
                std::uint8_t* at = &rgb[(static_cast<std::size_t>(row) * width + col) * 3];
                at[0] = r, at[1] = g, at[2] = b;
            }
    }
    for (const Square& square : makeSquares(width, height)) {
        if (square.x < 0 || square.z < 0 || square.x + square.side > width || square.z + square.side > height) return false;
        for (int row = square.z; row < square.z + square.side; ++row)
            for (int col = square.x; col < square.x + square.side; ++col) {
                std::uint8_t* at = &rgb[(static_cast<std::size_t>(row) * width + col) * 3];
                at[0] = square.r, at[1] = square.g, at[2] = square.b;
            }
    }
    const std::uint32_t stride = (static_cast<std::uint32_t>(width) * 3 + 3) & ~3u;
    const std::uint32_t dataSize = stride * static_cast<std::uint32_t>(height);
    std::vector<std::uint8_t> file(54 + dataSize, 0);
    auto put16 = [&](std::size_t at, std::uint32_t v) { file[at] = std::uint8_t(v), file[at + 1] = std::uint8_t(v >> 8); };
    auto put32 = [&](std::size_t at, std::uint32_t v) { put16(at, v & 0xffff), put16(at + 2, v >> 16); };
    file[0] = 'B', file[1] = 'M';
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(width));
    put32(22, static_cast<std::uint32_t>(height));
    put16(26, 1);
    put16(28, 24);
    put32(34, dataSize);
    put32(38, 2835);
    put32(42, 2835);
    for (int row = 0; row < height; ++row) {
        std::uint8_t* out = &file[54 + static_cast<std::size_t>(height - 1 - row) * stride];
        for (int col = 0; col < width; ++col) {
            const std::uint8_t* at = &rgb[(static_cast<std::size_t>(row) * width + col) * 3];
            out[col * 3] = at[2], out[col * 3 + 1] = at[1], out[col * 3 + 2] = at[0];
        }
    }
    const std::string temp = path + ".new";
    std::error_code error;
    if (!fs::remove(temp, error) && error) return false;   // a leftover, or a link in a downloaded region: never written through
    std::ofstream stream(temp, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    stream.close();   // a full disk may show only here
    if (stream) fs::rename(temp, path, error);
    if (stream && !error) return true;
    fs::remove(temp, error);
    return false;
}

// A name in `directory` that no file has yet: `name`, then "stem (2).ext", "stem (3).ext" ...
fs::path FreeName(const fs::path& directory, const fs::path& name) {
    fs::path candidate = directory / name;
    for (int n = 2; fs::exists(candidate); ++n)
        candidate = directory / (name.stem().string() + " (" + std::to_string(n) + ")" + name.extension().string());
    return candidate;
}

// The tile's folder may come with a downloaded region: one that is a link to another place is not read, emptied or removed.
bool LinkedElsewhere(const fs::path& dir) {
    std::error_code error;
    return fs::is_symlink(fs::symlink_status(dir, error)) || fs::is_symlink(fs::symlink_status(dir.parent_path(), error));
}

}  // namespace

bool ReadHugeTileParts(const std::string& regionDir, int x, int z, HugeTileParts& out) {
    const fs::path dir = CombinedDir(regionDir, x, z);
    if (LinkedElsewhere(dir)) return false;
    std::ifstream stream(dir / kPartsFile);
    if (!stream) return false;
    out = HugeTileParts{};
    bool any = false;
    std::error_code error;
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();   // a list written on Windows
        std::istringstream fields(line);
        int index = -1;
        std::string name;
        if (!(fields >> index) || index < 0 || index > 3) continue;
        std::getline(fields >> std::ws, name);
        if (name.empty() || name == "-") continue;
        const fs::path save = dir / name;
        // files of this folder only: the list may come with a downloaded region, and Split moves what it names
        if (save.filename() != fs::path(name) || !fs::is_regular_file(fs::symlink_status(save, error))) continue;
        out.saves[static_cast<std::size_t>(index)] = save.string();
        any = true;
    }
    return any;
}

bool CombineHugeTile(const std::string& regionDir, int x, int z, const HugeTileParts& parts) {
    const fs::path dir = CombinedDir(regionDir, x, z);
    std::error_code error;
    if (fs::exists(dir)) {
        if (Debug()) std::fprintf(stderr, "huge tiles: %s already exists\n", dir.string().c_str());
        return false;
    }
    fs::create_directories(dir, error);
    if (error) return false;
    std::ofstream list(dir / kPartsFile, std::ios::trunc);
    std::vector<std::pair<fs::path, fs::path>> moved;
    auto undo = [&] {
        for (auto it = moved.rbegin(); it != moved.rend(); ++it) fs::rename(it->second, it->first, error);
        list.close();
        fs::remove(dir / kPartsFile, error);
        fs::remove(dir, error);   // only when empty: a save that could not move back stays with it
    };
    for (std::size_t i = 0; i < parts.saves.size(); ++i) {
        const std::string& save = parts.saves[i];
        if (save.empty() || !fs::exists(save)) {
            list << i << " -\n";
            continue;
        }
        const fs::path from(save), to = dir / from.filename();
        fs::rename(from, to, error);
        if (error) {
            undo();
            return false;
        }
        moved.emplace_back(from, to);
        list << i << ' ' << from.filename().string() << '\n';
    }
    list.close();
    if (!list || !PaintConfigBitmap(regionDir, [&](int, int) { return std::vector<Square>{{x, z, 8, 0xff, 0xff, 0x00}}; })) {
        undo();
        return false;
    }
    if (Debug()) std::fprintf(stderr, "huge tiles: combined %d,%d (%zu saves)\n", x, z, moved.size());
    return true;
}

bool SplitHugeTile(const std::string& regionDir, int x, int z, const std::string& citySave) {
    std::vector<Square> squares;
    for (int i = 0; i < 4; ++i) squares.push_back({x + (i & 1) * 4, z + (i >> 1) * 4, 4, 0x00, 0x00, 0xff});
    if (!PaintConfigBitmap(regionDir, [&](int, int) { return squares; })) return false;
    const fs::path dir = CombinedDir(regionDir, x, z);
    std::error_code error;
    if (!citySave.empty() && !fs::remove(citySave, error)) std::fprintf(stderr, "huge tiles: could not delete %s\n", citySave.c_str());
    if (LinkedElsewhere(dir)) return true;
    HugeTileParts parts;
    bool allBack = true;
    if (ReadHugeTileParts(regionDir, x, z, parts))
        for (const std::string& save : parts.saves) {
            if (save.empty()) continue;
            fs::rename(save, FreeName(regionDir, fs::path(save).filename()), error);
            if (!error) continue;
            allBack = false;
            std::fprintf(stderr, "huge tiles: could not move %s back\n", save.c_str());
        }
    if (allBack) fs::remove(dir / kPartsFile, error);
    fs::remove(dir, error);   // only when empty: a save that could not move back stays with it and its list
    fs::remove(dir.parent_path(), error);   // the Combined Tiles folder too, when no other tile is combined
    if (Debug()) std::fprintf(stderr, "huge tiles: split %d,%d\n", x, z);
    return true;
}

// A new region of 512 tiles: 32 x 32 cells (the most the region view's terrain map holds, 0x20 a side), 4 x 4 tiles of 512, so
// the four in the middle have a neighbor on every side (USER 2026-12-08: the 16 x 16 template gave 2 x 2, all corners).
constexpr int kHugeRegionSide = 32;
bool MakeHugeTileRegion(const std::string& regionDir) {
    const bool made = PaintConfigBitmap(regionDir, [](int width, int height) {
        std::vector<Square> squares;
        for (int z = 0; z + 8 <= height; z += 8)
            for (int x = 0; x + 8 <= width; x += 8) squares.push_back({x, z, 8, 0xff, 0xff, 0x00});
        return squares;
    }, kHugeRegionSide);
    if (Debug()) std::fprintf(stderr, "huge tiles: region %s of 512x512 tiles %s\n", regionDir.c_str(), made ? "made" : "FAILED");
    return made;
}

}  // namespace native
