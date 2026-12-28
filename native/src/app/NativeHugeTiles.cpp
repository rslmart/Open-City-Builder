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

#if defined(_WIN32)
#include "ocb_windows.h"
#endif
#include "gz/Buffer.h"
#include "rz/cRZFile.h"
#include "rz/cRZString.h"
#include "sc4/Region.h"
#include "sc4/SLBuffer.h"

namespace native {
namespace {

namespace fs = std::filesystem;

constexpr const char* kPartsFile = "parts.txt";

constexpr const char* kPendingFile = "pending";   // there while a Combine or Split of the tile is under way

// The folder of the tile of `side` region cells; a 1024x1024 tile's own name keeps it apart from its north-west 512x512 tile's.
fs::path CombinedDir(const std::string& regionDir, int x, int z, int side) {
    return fs::path(regionDir) / "Combined Tiles" / (std::to_string(x) + "_" + std::to_string(z) + (side == 8 ? "" : "_" + std::to_string(side)));
}

bool Debug() { return std::getenv("SC4_DEBUG") != nullptr; }

// A file renamed; on Windows the new name is on the disk when this returns, elsewhere after the folder's FlushToDisk.
bool Rename(const fs::path& from, const fs::path& to) {
#if defined(_WIN32)
    return MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::error_code error;
    fs::rename(from, to, error);
    return !error;
#endif
}

// A new file, on the disk; what has its name goes first (a leftover, or a link in a downloaded region: never written through).
bool WriteNew(const fs::path& path, const std::string& bytes) {
    std::error_code error;
    if (!fs::remove(path, error) && error) return false;
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream << bytes;
    stream.close();   // a full disk may show only here
    return stream && cRZFile::FlushToDisk(path);
}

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
    // Written beside the bitmap and renamed over it, so the region keeps a whole bitmap whatever happens. The file is the
    // game's own: something already there under its name (a leftover, a link) is removed, not written through.
    const std::string temp = path + ".new";
    std::error_code error;
    if (WriteNew(temp, std::string(file.begin(), file.end())) && Rename(temp, path)) return true;
    fs::remove(temp, error);
    return false;
}

// What is at `path` itself: Link is also, on Windows, a junction (the reparse points that stand for another place; OneDrive marks
// ordinary files as reparse points too) and anything else that is no file or folder; Unknown what cannot be told just now.
enum class Kind { None, File, Folder, Link, Unknown };
Kind KindOf(const fs::path& path) {
    std::error_code error;
    const fs::file_type type = fs::symlink_status(path, error).type();
    if (type == fs::file_type::not_found) return Kind::None;
    if (type == fs::file_type::none || type == fs::file_type::unknown) return Kind::Unknown;
#if defined(_WIN32)
    WIN32_FIND_DATAW found;
    const HANDLE search = FindFirstFileW(path.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return Kind::Unknown;
    FindClose(search);
    if ((found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(found.dwReserved0)) return Kind::Link;
#endif
    return type == fs::file_type::regular ? Kind::File : type == fs::file_type::directory ? Kind::Folder : Kind::Link;
}
// A name in `directory` that no file has yet: `name`, then "stem (2).ext", "stem (3).ext" ... Empty when it cannot be told
// whether one is taken (a cloud file out of reach): a rename would replace it.
fs::path FreeName(const fs::path& directory, const fs::path& name) {
    fs::path candidate = directory / name;
    Kind taken;
    for (int n = 2; (taken = KindOf(candidate)) != Kind::None; ++n) {
        if (taken == Kind::Unknown) return {};
        candidate = directory / name.stem();
        candidate += " (" + std::to_string(n) + ")";
        candidate += name.extension();
    }
    return candidate;
}

bool IsLink(const fs::path& path) { return KindOf(path) >= Kind::Link; }   // (or what cannot be told)
bool IsFile(const fs::path& path) { return KindOf(path) == Kind::File; }

// A city save itself, not a link to one: what Combine moves and a tile's folder gives back.
bool IsSave(const fs::path& path) { return path.extension() == ".sc4" && IsFile(path); }

// The tile's folder may come with a downloaded region: one that is a link to another place is not read, emptied or removed.
bool LinkedElsewhere(const fs::path& dir) { return IsLink(dir) || IsLink(dir.parent_path()); }

// Every save in the tile's folder back into the region directory, whatever its list says. The list, then the marker, then the
// folder go only when no save is left, so an interrupted or failed run can be done again.
void MovePartsBack(const std::string& regionDir, const fs::path& dir) {
    std::error_code error;
    std::vector<fs::path> saves;
    bool allBack = true;
    for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
        if (it->path().extension() != ".sc4") continue;
        const Kind kind = KindOf(it->path());
        if (kind == Kind::File) saves.push_back(it->path());
        if (kind == Kind::Unknown || kind == Kind::None) allBack = false;   // perhaps a save, or one that comes back: the marker stays
    }
    if (error) return;
    for (const fs::path& save : saves) {
        const auto shown = save.u8string();   // (string() can throw on Windows)
        const fs::path to = FreeName(regionDir, save.filename());
        if (to.empty() || !Rename(save, to)) {
            allBack = false;
            std::fprintf(stderr, "huge tiles: could not move %s back\n", reinterpret_cast<const char*>(shown.c_str()));
        } else if (std::getenv("SC4_HUGETILESTOP")) {   // dev: a crash in the middle, one save back, for the recovery test
            std::fprintf(stderr, "huge tiles: stopped after %s\n", reinterpret_cast<const char*>(shown.c_str()));
            std::_Exit(86);
        }
    }
    if (!allBack || !cRZFile::FlushToDisk(regionDir) || !cRZFile::FlushToDisk(dir)) return;
    fs::remove(dir / kPartsFile, error);
    if (!error) fs::remove(dir / kPendingFile, error);
    fs::remove(dir, error);                 // only when empty, as
    fs::remove(dir.parent_path(), error);   // the Combined Tiles folder: another tile may be combined
}

}  // namespace

bool ReadHugeTileParts(const std::string& regionDir, int x, int z, int side, HugeTileParts& out) {
    const fs::path dir = CombinedDir(regionDir, x, z, side);
    std::error_code error;
    const bool linked = LinkedElsewhere(dir);
    if (!linked && !fs::exists(dir, error) && !error) return false;
    out = HugeTileParts{};
    std::string text(0x4000, '\0');   // (four file names: a longer list is not Combine's, and cut off)
    std::ifstream file;
    if (!linked && IsFile(dir / kPartsFile)) file.open(dir / kPartsFile, std::ios::binary);
    file.read(text.data(), std::streamsize(text.size()));
    text.resize(std::size_t(file.gcount()));
    std::istringstream stream(text);
    std::array<bool, 4> known{};
    bool any = false;
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();   // a list written on Windows
        std::istringstream fields(line);
        int index = -1;
        std::string name;
        if (!(fields >> index) || index < 0 || index > 3) continue;
        fields.get();   // the one space: a name may begin with another
        std::getline(fields, name);
        std::string& save = out.saves[static_cast<std::size_t>(index)];
        try {   // files of this folder only: the list may come with a downloaded region
            if (fs::path(name).filename() == fs::path(name) && IsSave(dir / name)) save = (dir / name).string();
        } catch (const std::exception&) {   // Windows: a name with no wide form
        }
        any = any || !save.empty();
        if (!save.empty() || name == "-") known[static_cast<std::size_t>(index)] = true;
    }
    out.damaged = !(known[0] && known[1] && known[2] && known[3]);
    return any || out.damaged;
}

bool CombineHugeTile(const std::string& regionDir, int x, int z, int side, const HugeTileParts& parts) {
    const fs::path dir = CombinedDir(regionDir, x, z, side);
    std::error_code error;
    // (an empty folder is a Combine that stopped before it moved anything)
    if (LinkedElsewhere(dir) || (fs::exists(dir, error) && !fs::is_empty(dir, error)) || error) {
        if (Debug()) std::fprintf(stderr, "huge tiles: %s already exists\n", dir.string().c_str());
        return false;
    }
    fs::create_directories(dir, error);
    if (error) return false;
    std::string list;
    for (std::size_t i = 0; i < parts.saves.size(); ++i)
        list += std::to_string(i) + ' ' + (parts.saves[i].empty() ? "-" : fs::path(parts.saves[i]).filename().string()) + '\n';
    bool ok = WriteNew(dir / kPendingFile, "") && WriteNew(dir / kPartsFile, list) && cRZFile::FlushToDisk(dir) &&
              cRZFile::FlushToDisk(dir.parent_path()) && cRZFile::FlushToDisk(regionDir);
    for (const std::string& save : parts.saves) {
        if (!ok || save.empty()) continue;
        const fs::path to = dir / fs::path(save).filename();
        ok = IsSave(save) && KindOf(to) == Kind::None && Rename(save, to);
    }
    const Square square = side == 8 ? Square{x, z, 8, 0xff, 0xff, 0x00} : Square{x, z, 16, 0xff, 0x00, 0xff};
    ok = ok && cRZFile::FlushToDisk(dir) && cRZFile::FlushToDisk(regionDir);
    if (!ok || !PaintConfigBitmap(regionDir, [&](int, int) { return std::vector<Square>{square}; })) {
        MovePartsBack(regionDir, dir);
        return false;
    }
    if (cRZFile::FlushToDisk(regionDir)) fs::remove(dir / kPendingFile, error);   // (one that stays is settled when the region opens)
    if (Debug()) std::fprintf(stderr, "huge tiles: combined %d,%d side %d\n", x, z, side);
    return true;
}

bool SplitHugeTile(const std::string& regionDir, int x, int z, int side, const std::string& citySave) {
    const fs::path dir = CombinedDir(regionDir, x, z, side);
    std::error_code error;
    if (LinkedElsewhere(dir)) return false;   // its saves could not be moved back
    const bool kept = fs::exists(dir, error);
    if (error || (kept && (!WriteNew(dir / kPendingFile, "") || !cRZFile::FlushToDisk(dir)))) return false;
    const int half = side / 2;
    const std::uint8_t yellow = half == 8 ? 0xff : 0x00;   // four 512x512 tiles, else four large ones (blue)
    std::vector<Square> squares;
    for (int i = 0; i < 4; ++i)
        squares.push_back({x + (i & 1) * half, z + (i >> 1) * half, half, yellow, yellow, std::uint8_t(~yellow)});
    if (!PaintConfigBitmap(regionDir, [&](int, int) { return squares; })) {
        if (kept) fs::remove(dir / kPendingFile, error);
        return false;
    }
    if (!cRZFile::FlushToDisk(regionDir)) return true;   // painted, perhaps not on the disk: nothing is deleted, the region's opening ends it
    if (!citySave.empty() && !fs::remove(citySave, error)) std::fprintf(stderr, "huge tiles: could not delete %s\n", citySave.c_str());
    if (kept) MovePartsBack(regionDir, dir);
    if (Debug()) std::fprintf(stderr, "huge tiles: split %d,%d side %d\n", x, z, side);
    return true;
}

void SettleHugeTiles(const std::string& regionDir, const std::vector<cISC4Region::cLocation>& locations) {
    const fs::path all = fs::path(regionDir) / "Combined Tiles";
    std::error_code error;
    if (locations.empty() || LinkedElsewhere(all / kPendingFile)) return;   // (no tile at all: not a bitmap to act on)
    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(all, error), end; !error && it != end; it.increment(error)) dirs.push_back(it->path());
    for (const fs::path& dir : dirs) {
        if (LinkedElsewhere(dir) || !IsFile(dir / kPendingFile)) continue;
        std::basic_istringstream<fs::path::value_type> name(dir.filename().native());
        fs::path::value_type separator{};
        int x = -1, z = -1, side = 8;
        name >> x >> separator >> z;
        if (name >> separator) name >> side;
        if ((side != 8 && side != 16) || CombinedDir(regionDir, x, z, side).filename() != dir.filename()) continue;
        // the tile there: Combine had finished, or Split had not begun. Within another tile as big or bigger (config.bmp
        // changed by hand): its saves would fit no square, so they stay.
        bool there = false, inside = false;
        for (const cISC4Region::cLocation& tile : locations) {
            const int size = 1 << tile.size;
            there = there || (tile.x == x && tile.z == z && size == side);
            inside = inside || (size >= side && x >= tile.x && x < tile.x + size && z >= tile.z && z < tile.z + size);
        }
        if (!cRZFile::FlushToDisk(regionDir)) continue;   // config.bmp as read may not be on the disk yet
        if (there) fs::remove(dir / kPendingFile, error);
        else if (!inside) MovePartsBack(regionDir, dir);
        if (Debug()) std::fprintf(stderr, "huge tiles: settled %d,%d side %d%s\n", x, z, side, there ? ", nothing to move" : inside ? ", left alone" : "");
    }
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
