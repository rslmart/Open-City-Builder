// The interface's own look (app/UiLook.h, app/UiKit.h, gz/FinePicture.h): a picture of ours answers its old size and is drawn at the
// screen's own pixels at every scale; every recipe has the old picture's size and lets clicks through where the old one did (read
// from the player's own game files, SC4_TEST_GAME_DIR); a pack's picture wins; the setting survives the others.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <png.h>

#include "app/NativeGraphics.h"
#include "app/NativeUi.h"
#include "app/UiLook.h"
#include "app/UiPlaces.h"
#include "fake_winmgr.h"
#include "dbpf/DBPFReader.h"
#include "gz/RZDraw.h"
#include "gz/cGZDBSegmentPackedFile.h"
#include "gz/cGZPersistResourceManager.h"
#include "platform/MainThread.h"
#include "render/gd/GDriverBase.h"
#include "rz/cRZString.h"
#include "sc4/ServiceLocator.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using native::UiLook;
using native::uikit::Canvas;
using native::uikit::Path;
using native::uikit::Rgb;

namespace native {
std::string g_settings;
std::string SettingsDirectory() { return g_settings; }
}  // namespace native

namespace {
struct Driver final : gd::cGDriverBase {};
constexpr std::uint32_t kKey = 0xff00ff;

// a bar with straight edges and a disc, per state of a button; and a frame as the windows have them, a grid of 3 x 3 tiles
constexpr native::uikit::Recipe kStrip{1, 1, 20, 16, 4, 1, false, [](Canvas& c, int state, int) {
    c.Fill(Path().Box(3, 2, 7, 14, 0), Rgb(0x204060u * unsigned(state) + 0x101010u));
    c.Fill(Path().Ellipse(13, 8, 5, 5), Rgb(0xffffff));
}};
constexpr native::uikit::Recipe kFrame{1, 2, 48, 48, 1, 1, true, [](Canvas& c, int, int) {
    c.Fill(Path().Box(1, 1, 47, 47, 8), Rgb(0x5f7c91));
    c.Fill(Path().Box(3, 3, 45, 45, 6), Rgb(0xf3f7f9));
}};

struct Shot {
    int w = 0, h = 0;
    std::vector<std::uint32_t> pixels;
    std::uint32_t At(int x, int y) const { return pixels[std::size_t(y * w + x)]; }
    bool operator==(const Shot&) const = default;
};
template <class Draw>
Shot Window(native::Graphics& graphics, float scale, int width, int height, Draw&& draw) {
    graphics.SetDetailScale(scale, scale);
    auto* window = static_cast<native::Buffer*>(graphics.DrawSystemCreateBuffer(width, height));
    window->Fill(0xff000000u, {0, 0, width, height});
    draw(window->QueryDrawTarget()->LockContext());
    window->QueryDrawTarget()->UnlockContext();
    Shot shot{int(window->Pixels()->Width()), int(window->Pixels()->Height()), {}};
    for (int y = 0; y < shot.h; ++y)
        for (int x = 0; x < shot.w; ++x) shot.pixels.push_back(window->Pixels()->GetPixel(std::uint32_t(x), std::uint32_t(y)));
    window->Release();
    return shot;
}
int Edge(float v, float scale) { return gz::DetailEdge(v, scale); }

void TestFine(native::Graphics& graphics) {
    cGZBuffer* strip = native::uikit::MakePicture(kStrip);
    cGZBuffer* frame = native::uikit::MakePicture(kFrame);
    CHECK(strip->Width() == 80 && strip->Height() == 16 && frame->Width() == 48 && frame->Height() == 48);
    const auto* fine = dynamic_cast<const gz::IFinePicture*>(strip);
    const auto button = [&](float scale, int state) {
        return Window(graphics, scale, 30, 20, [&](gz::cIGZDrawContext* c) { c->Blt(strip, {state * 20, 0, state * 20 + 20, 16}, {5, 3, 25, 19}); });
    };
    for (const float scale : {1.0f, 4.0f / 3.0f, 2.0f}) {
        for (int state = 0; state < 4; ++state) {
            const Shot shot = button(scale, state);
            // exactly what the picture draws for these pixels, inside the old rectangle, and nothing around it
            const int l = Edge(5, scale), t = Edge(3, scale), r = Edge(25, scale), b = Edge(19, scale);
            std::vector<std::uint32_t> wanted(std::size_t((r - l) * (b - t)));
            fine->Paint({r - l, b - t, l / double(scale) - 5 + state * 20, t / double(scale) - 3, 1 / double(scale), 1 / double(scale)}, wanted.data(), std::uint32_t(r - l) * 4);
            int different = 0, outside = 0;
            for (int y = 0; y < shot.h; ++y)
                for (int x = 0; x < shot.w; ++x)
                    if (x >= l && x < r && y >= t && y < b) different += shot.At(x, y) != wanted[std::size_t((y - t) * (r - l) + x - l)];
                    else outside += shot.At(x, y) != 0xff000000u;
            CHECK(different == 0 && outside == 0);
            // sharp: the bar is as wide as its share of the screen, with at most one mixed pixel at an edge
            const int row = Edge(3 + 8, scale);
            int full = 0, mixed = 0;
            for (int x = l; x < Edge(5 + 7.6f, scale); ++x) {
                const std::uint32_t a = shot.At(x, row) >> 24;
                full += a == 255;
                mixed += a != 0 && a != 255;
            }
            CHECK(mixed <= 2 && std::fabs(float(full) + float(mixed) / 2 - 4 * scale) <= 1.01f);
        }
    }
    CHECK(button(1, 1) != button(1, 2));
    {   // at twice the size the disc has finer steps than doubled pixels
        const Shot shot = button(2, 1);
        int finer = 0;
        for (int y = 0; y + 1 < shot.h; y += 2)
            for (int x = 0; x + 1 < shot.w; x += 2) finer += shot.At(x, y) != shot.At(x + 1, y) || shot.At(x, y) != shot.At(x, y + 1);
        CHECK(finer > 20);
    }
    for (const float scale : {1.0f, 4.0f / 3.0f, 2.0f}) {   // the frame round a window of 100 x 70: no seam between its tiles
        const Shot shot = Window(graphics, scale, 100, 70, [&](gz::cIGZDrawContext* c) { RZDrawBltEdge(c, frame, {0, 0, 16, 16}, {0, 0, 100, 70}, true); });
        int seams = 0;
        for (int y = 0; y < shot.h; ++y)
            for (int x = Edge(16, scale); x < Edge(84, scale); ++x) seams += shot.At(x, y) != shot.At(shot.w / 2, y);
        for (int y = Edge(16, scale); y < Edge(54, scale); ++y)
            for (int x = 0; x < shot.w; ++x) seams += shot.At(x, y) != shot.At(x, shot.h / 2);
        CHECK(seams == 0);
        CHECK(shot.At(0, 0) == 0xff000000u && shot.At(shot.w / 2, shot.h / 2) == 0xfff3f7f9u && shot.At(shot.w / 2, Edge(2, scale)) == 0xff5f7c91u);
    }
    strip->Release();
    frame->Release();
}

struct Old { int w = 0, h = 0; std::vector<std::uint8_t> bgra; bool Key(int x, int y) const { const auto* p = &bgra[std::size_t(y * w + x) * 4]; return p[0] == 255 && p[1] == 0 && p[2] == 255; } };
bool ReadOld(const dbpf::Package& game, std::uint32_t group, std::uint32_t instance, Old& out) {
    const dbpf::Entry* entry = game.Find(0x856ddbac, group, instance);
    std::vector<std::uint8_t> bytes;
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    if (!entry || !game.Read(*entry, bytes) || !png_image_begin_read_from_memory(&image, bytes.data(), bytes.size())) return false;
    image.format = PNG_FORMAT_BGRA;
    out.w = int(image.width);
    out.h = int(image.height);
    out.bgra.resize(PNG_IMAGE_SIZE(image));
    return png_image_finish_read(&image, nullptr, out.bgra.data(), 0, nullptr) != 0;
}

// The second picture of the Mayor's figures is only ever seen in these pieces (the texts' windows, script 2bc90671): elsewhere
// its old shape answers no click.
bool Shown(std::uint32_t instance, int x, int y) {
    constexpr int kPieces[4][4] = {{95, 28, 260, 52}, {270, 28, 310, 52}, {109, 85, 251, 104}, {122, 111, 250, 129}};
    if (instance != 0x14015545) return true;
    for (const auto& p : kPieces)
        if (x >= p[0] && y >= p[1] && x < p[2] && y < p[3]) return true;
    return false;
}

void TestRecipes() {
    const char* dir = std::getenv("SC4_TEST_GAME_DIR");
    dbpf::Package game;
    const bool there = dir && game.Open(std::string(dir) + "/SimCity_1.dat", false);
    if (!there) std::printf("app_uilook: no game files, the old pictures are not compared\n");
    for (const native::uikit::Recipe& recipe : native::UiLookRecipes()) {
        cGZBuffer* ours = native::uikit::MakePicture(recipe);
        const int w = int(ours->Width()), h = int(ours->Height());
        const auto cell = [&](int column) {
            std::vector<std::uint32_t> pixels;
            for (int y = 0; y < recipe.cellHeight; ++y)
                for (int x = 0; x < recipe.cellWidth; ++x) pixels.push_back(ours->GetPixel(std::uint32_t(x + column * recipe.cellWidth), std::uint32_t(y)));
            return pixels;
        };
        for (int column = 1; column < recipe.columns; ++column) CHECK(cell(column) != cell(column - 1));   // every state looks different
        Old old;
        if (there && recipe.group != native::lowbar::kPictures) {   // the low bar's own have no old ones
            CHECK(ReadOld(game, recipe.group, recipe.instance, old) && old.w == w && old.h == h);
            int moved = 0, wrong = 0;
            for (int y = 0; y < std::min(h, old.h); ++y)
                for (int x = 0; x < std::min(w, old.w); ++x) {
                    const bool clear = ours->IsPixelTransparent(std::uint32_t(x), std::uint32_t(y)), was = old.Key(x, y);
                    if (clear == was || !Shown(recipe.instance, x, y)) continue;
                    ++moved;   // only on the old outline: next to a pixel of the other kind
                    const bool edge = (x > 0 && old.Key(x - 1, y) == clear) || (x + 1 < w && old.Key(x + 1, y) == clear) ||
                                      (y > 0 && old.Key(x, y - 1) == clear) || (y + 1 < h && old.Key(x, y + 1) == clear);
                    if (!edge) { ++wrong; std::printf("  %08x at %d,%d: clear %d, was %d\n", recipe.instance, x, y, clear, was); }
                }
            if (moved) std::printf("app_uilook: %08x: %d of %d pixels at the outline answer a click otherwise\n", recipe.instance, moved, w * h);
            CHECK(wrong == 0 && moved <= (recipe.instance == 0x13d14ca0 ? 20 : 0));   // the panel: single pixels on its curve, 17 now
        }
        ours->Release();
    }
}

// A window that shows a picture, as the game's picture windows do.
struct Showing final : cGZWin {
    using cGZWin::cGZWin;
    cGZBuffer* picture = nullptr;
    bool GZPaint() override {
        if (picture) static_cast<gz::cIGZDrawContext*>(drawContext_)->Blt(picture, {0, 0, int(picture->Width()), int(picture->Height())}, drawArea_);
        return true;
    }
};
// Where a click lands: the picture's window blends it into a window that is hit where its own buffer is not the key.
std::vector<bool> Hits(native::Graphics& graphics, float scale, cGZBuffer* picture) {
    graphics.SetDetailScale(scale, scale);
    FakeMgr manager;
    const int w = int(picture->Width()), h = int(picture->Height());
    auto *hit = new Showing(&manager), *shows = new Showing(&manager);
    shows->picture = picture;
    for (Showing* window : {hit, shows}) {
        window->AddRef();
        window->SetArea(0, 0, w, h);
        for (const std::uint32_t flag : {std::uint32_t(kWinVisible), std::uint32_t(kWinPrivateBuffer), std::uint32_t(kWinPrivateBufferTransparent), 0x40000u /* erase */})
            window->SetFlag(flag, true);
    }
    hit->SetFlag(kWinHitTestTransparency, true);
    shows->SetFlag(kWinFlag4, true);   // blends
    hit->Init();
    CHECK(hit->ChildAdd(shows) && hit->PlotComposite());
    std::vector<bool> hits;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) hits.push_back(hit->IsPointInWindowWindowCoordinates(x, y));
    hit->Shutdown();
    shows->Release();
    hit->Release();
    return hits;
}
// The two grounds of the main panel: clicks go where they went, as composed on the screen, at every scale.
void TestClicks(native::Graphics& graphics) {
    const char* dir = std::getenv("SC4_TEST_GAME_DIR");
    dbpf::Package game;
    if (!dir || !game.Open(std::string(dir) + "/SimCity_1.dat", false)) return;
    for (const native::uikit::Recipe& recipe : native::UiLookRecipes()) {
        if (recipe.instance != 0x13d14ca0 && recipe.instance != 0x4bbe9c7d) continue;
        Old old;
        CHECK(ReadOld(game, recipe.group, recipe.instance, old));
        auto* theirs = new cGZBuffer;   // as the game's decoder makes it
        theirs->AddRef();
        CHECK(theirs->Init(std::uint32_t(old.w), std::uint32_t(old.h), cGZBufferColorType{kBufferColorARGB8888, 32}) && theirs->Lock(cIGZBuffer::kLockWrite));
        theirs->SetTransparency(0xffff00ffu);
        for (int y = 0; y < old.h; ++y)
            std::memcpy(static_cast<char*>(theirs->GetColorSurfaceBits()) + std::size_t(y) * theirs->GetColorSurfaceStride(), &old.bgra[std::size_t(y * old.w) * 4],
                        std::size_t(old.w) * 4);
        theirs->Unlock(cIGZBuffer::kLockWrite);
        cGZBuffer* ours = native::uikit::MakePicture(recipe);
        for (const float scale : {1.0f, 4.0f / 3.0f, 2.0f}) {
            const std::vector<bool> now = Hits(graphics, scale, ours), before = Hits(graphics, scale, theirs);
            int different = 0, hit = 0;
            for (std::size_t i = 0; i < before.size(); ++i) different += now.at(i) != before[i], hit += before[i];
            if (different) std::printf("app_uilook: %08x at %.2f: %d pixels answer a click otherwise\n", recipe.instance, double(scale), different);
            CHECK(hit > old.w * old.h / 4 && hit < old.w * old.h && different <= 20);
        }
        ours->Release();
        theirs->Release();
    }
    graphics.SetDetailScale(1, 1);
}

// The mayor rating's bar is one row of its picture all the way down: ours stays drawn at the screen's pixels.
void TestRatingRow(native::Graphics& graphics) {
    cGZBuffer* rating = nullptr;
    for (const native::uikit::Recipe& recipe : native::UiLookRecipes())
        if (recipe.instance == 0x14015549) rating = native::uikit::MakePicture(recipe);
    constexpr int kRow = 19;
    cGZBuffer* bar = native::uikit::MakeRowPicture(*rating, kRow);
    CHECK(bar && bar->Width() == rating->Width() && bar->Height() == rating->Height());
    for (int x = 0; bar && x < int(bar->Width()); ++x)
        CHECK(bar->GetPixel(std::uint32_t(x), 0) == rating->GetPixel(std::uint32_t(x), kRow) && bar->GetPixel(std::uint32_t(x), 10) == bar->GetPixel(std::uint32_t(x), 0));
    for (const float scale : {4.0f / 3.0f, 2.0f}) {
        const int w = Edge(102, scale), h = Edge(11, scale);
        const Shot shot = Window(graphics, scale, 102, 11, [&](gz::cIGZDrawContext* c) { c->Blt(bar, {0, 0, 102, 11}, {0, 0, 102, 11}); });
        std::vector<std::uint32_t> line{std::vector<std::uint32_t>(std::size_t(w))};
        dynamic_cast<const gz::IFinePicture*>(rating)->Paint({w, 1, 0, kRow, 1 / double(scale), 1}, line.data(), std::uint32_t(w) * 4);
        int different = 0;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) different += (line[std::size_t(x)] & 0xffffff) != kKey && shot.At(x, y) != line[std::size_t(x)];
        CHECK(different == 0);
    }
    graphics.SetDetailScale(1, 1);
    auto* plain = new cGZBuffer;   // a plugin's picture keeps the old way
    plain->AddRef();
    CHECK(plain->Init(102, 26, cGZBufferColorType{kBufferColorARGB8888, 32}) && !native::uikit::MakeRowPicture(*plain, kRow));
    plain->Release();
    if (bar) bar->Release();
    rating->Release();
}

// A packed file that has these pictures (four bytes each, never read), registered as the game does it (AppResources.cpp).
void Register(cGZPersistResourceManager& manager, const std::string& path, std::vector<std::uint32_t> pictures) {
    std::vector<std::uint32_t> words(24);
    std::memcpy(words.data(), "DBPF", 4);
    words[1] = 1;
    words[8] = 7;
    words[9] = std::uint32_t(pictures.size());
    words[10] = 96;
    words[11] = words[9] * 20;
    for (std::uint32_t instance : pictures) words.insert(words.end(), {0x856ddbac, 0x46a006b0, instance, 96, 4});
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(words.data()), std::streamsize(words.size() * 4));
    auto* segment = new cGZDBSegmentPackedFile;
    segment->AddRef();
    CHECK(segment->Init() && segment->SetPath(cRZString(path.c_str())) && segment->Open(true, false) && manager.RegisterDBSegment(*segment));
    segment->Release();
}

// The file that wins decides, for the picture and for its line in a script. SC4_GAME_DIR is ours (main).
void TestDoors() {
    const std::string game = std::getenv("SC4_GAME_DIR");
    const std::uint32_t kPanel = 0x13d14ca0, kPlain = 0x144161eb, kOwn = 0x13d14c60, kBeside = 0x13d14c70, kPlugin = 0x13d14c80, kNamedAlike = 0x13d14c90, kArrow = 0x53244588;
    auto* manager = new cGZPersistResourceManager;
    manager->AddRef();
    Register(*manager, game + "/SimCity_1.DAT", {kPanel, kPlain, kOwn, kBeside, kPlugin, kNamedAlike, kArrow});
    Register(*manager, game + "/simcity_ui.dat", {kBeside});
    Register(*manager, game + "/Plugins/dark.dat", {kPlugin});
    Register(*manager, game + "/Plugins/SimCity_1.dat", {kNamedAlike});
    SL::spRM = manager;
    const auto shown = [](std::uint32_t instance) {
        cGZBuffer* picture = native::UiLookPicture(0x46a006b0, instance);
        if (picture) picture->Release();
        return picture != nullptr;
    };
    const auto blended = [](std::uint32_t instance) {
        char line[128];
        std::snprintf(line, sizeof line, "<LEGACY clsid=GZWinText winflag_alphablend=no >\r\n<LEGACY clsid=GZWinBtn winflag_alphablend=no image={46a006b0,%08x} >", instance);
        std::string text = line, yes = line;
        yes.replace(yes.rfind("=no"), 3, "=yes");
        const bool changed = native::UiLookScript(text);
        CHECK(text == (changed ? yes : line));
        return changed;
    };
    const auto column = [](std::uint32_t instance) {   // a tool column's own window names a button's picture too
        char line[128];
        std::snprintf(line, sizeof line, "<LEGACY clsid=GZWinGen winflag_alphablend=no image={46a006b0,%08x} >", instance);
        std::string text = line;
        return !native::UiLookScript(text) && text == line;
    };
    const auto arrow = [](std::uint32_t instance) {
        cGZBuffer* picture = native::UiLookPanelArrow(0x46a006b0, instance);
        if (picture) picture->Release();
        return picture != nullptr;
    };
    CHECK(!shown(kOwn) && !blended(kOwn) && !arrow(kArrow));   // Original: nothing is ours
    native::SetSessionUiLook(UiLook::Faithful);
    CHECK(shown(kOwn) && blended(kOwn) && column(kOwn));
    CHECK(shown(kPanel) && !blended(kPanel));   // its window holds texts
    // the panel's arrow is also the minimize button of other windows: only the city view's own button shows ours
    CHECK(arrow(kArrow) && !shown(kArrow) && !blended(kArrow) && !arrow(kOwn));
    for (const std::uint32_t instance : {kPlain, kBeside, kPlugin, kNamedAlike, 0x13d14c10u}) CHECK(!shown(instance) && !blended(instance));   // the last: in no file
    SL::spRM = nullptr;
    CHECK(shown(kPlugin));   // early start: only the shipped packages are read
    native::SetSessionUiLook(UiLook::Original);
    manager->Release();
}

void TestSetting() {
    const char* tmp = std::getenv("TMPDIR");
    native::g_settings = std::string(tmp && *tmp ? tmp : "/tmp") + "/uilook-settings";
    const std::string file = native::g_settings + "/display.conf";
    const auto text = [&] { std::ifstream in(file); std::stringstream s; s << in.rdbuf(); return s.str(); };
    std::filesystem::remove_all(native::g_settings);
    CHECK(native::LoadDisplaySettings().look == UiLook::Original);
    native::SaveDisplayHeight(900);
    CHECK(text().find("\ninterface=") == std::string::npos);   // Original writes nothing new
    native::DisplaySettings settings = native::LoadDisplaySettings();
    settings.look = UiLook::Faithful;
    settings.figures = "1 0 20 7e";
    native::SaveDisplaySettings(settings);
    native::SaveDisplayHeight(1080);   // another display change
    settings = native::LoadDisplaySettings();
    CHECK(settings.look == UiLook::Faithful && settings.figures == "1 0 20 7e" && settings.gameHeight == 1080 && native::SessionUiLook() == UiLook::Original);   // from the next start
    settings.look = UiLook::Modern;
    native::SaveDisplaySettings(settings);
    CHECK(native::LoadDisplaySettings().look == UiLook::Modern);
    std::ofstream(file) << "game-height=720\ninterface=baroque\n";
    CHECK(native::LoadDisplaySettings().look == UiLook::Original && native::LoadDisplaySettings().gameHeight == 720);
    std::filesystem::remove_all(native::g_settings);
}

// UILOOK_SHEET=file.png: every recipe with all its states at three times its size on a grass ground, to look at. Also how long all
// pictures take at the start and at scale 2, and their memory.
void Sheet(const char* path) {
    constexpr int kScale = 3, kWidth = 2660, kGap = 12;
    std::vector<std::uint32_t> all;
    int x0 = kGap, y0 = kGap, row = 0;
    for (const native::uikit::Recipe& recipe : native::UiLookRecipes()) {
        cGZBuffer* picture = native::uikit::MakePicture(recipe);
        const int w = int(picture->Width()) * kScale, h = int(picture->Height()) * kScale;
        std::vector<std::uint32_t> pixels(std::size_t(w * h));
        dynamic_cast<const gz::IFinePicture*>(picture)->Paint({w, h, 0, 0, 1.0 / kScale, 1.0 / kScale}, pixels.data(), std::uint32_t(w) * 4);
        if (x0 + w + kGap > kWidth) {
            x0 = kGap;
            y0 += row + kGap;
            row = 0;
        }
        row = std::max(row, h);
        all.resize(std::size_t(kWidth) * std::size_t(y0 + row + kGap), 0xff5b7a32u);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const std::uint32_t p = pixels[std::size_t(y * w + x)], a = (p & 0xffffff) == kKey ? 0 : p >> 24;
                std::uint32_t& to = all[std::size_t((y0 + y) * kWidth + x0 + x)];
                std::uint32_t out = 0xff000000u;
                for (int shift = 0; shift < 24; shift += 8) out |= ((p >> shift & 255) * a + (to >> shift & 255) * (255 - a)) / 255 << shift;
                to = out;
            }
        x0 += w + kGap;
        picture->Release();
    }
    png_image image{};
    image.version = PNG_IMAGE_VERSION;
    image.width = kWidth;
    image.height = std::uint32_t(all.size() / kWidth);
    image.format = PNG_FORMAT_BGRA;
    png_image_write_to_file(&image, path, 0, all.data(), 0, nullptr);
    double start = 0, fine = 0;
    std::size_t plain = 0, doubled = 0;
    for (const native::uikit::Recipe& recipe : native::UiLookRecipes()) {
        const auto t0 = std::chrono::steady_clock::now();
        cGZBuffer* picture = native::uikit::MakePicture(recipe);
        const auto t1 = std::chrono::steady_clock::now();
        const int w = int(picture->Width()) * 2, h = int(picture->Height()) * 2;
        std::vector<std::uint32_t> pixels(std::size_t(w * h));
        dynamic_cast<const gz::IFinePicture*>(picture)->Paint({w, h, 0, 0, 0.5, 0.5}, pixels.data(), std::uint32_t(w) * 4);
        const auto t2 = std::chrono::steady_clock::now();
        start += std::chrono::duration<double, std::milli>(t1 - t0).count();
        fine += std::chrono::duration<double, std::milli>(t2 - t1).count();
        plain += std::size_t(w * h);   // bytes: w and h are the doubled sizes
        doubled += std::size_t(w * h) * 4;
        picture->Release();
    }
    std::printf("app_uilook: %zu pictures: %.0f ms and %zu kB at their own size, %.0f ms and %zu kB at scale 2\n", native::UiLookRecipes().size(), start,
                plain / 1024, fine, doubled / 1024);
}
}  // namespace

int main() {
    platform::MarkMainThread();
    const char* tmp = std::getenv("TMPDIR");
    const std::string game = std::string(tmp && *tmp ? tmp : "/tmp") + "/uilook-game";
    setenv("SC4_GAME_DIR", game.c_str(), 1);   // before anything asks for the game's folder
    Driver driver;
    native::Graphics graphics(&driver, 640, 480);
    TestFine(graphics);
    TestRecipes();
    TestClicks(graphics);
    TestRatingRow(graphics);
    TestDoors();
    TestSetting();
    std::filesystem::remove_all(game);
    if (const char* sheet = std::getenv("UILOOK_SHEET")) Sheet(sheet);
    std::printf(failures ? "%d failures\n" : "app_uilook: all passed\n", failures);
    return failures ? 1 : 0;
}
