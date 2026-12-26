// The windows' pictures (app/NativeGraphics.h) while the simulation thread draws a call number (app/NativeDispatchVehicleView.cpp): both make
// and delete buffers and draw text with a font of their own at once, as a click on a dispatch button does (built-in mod "simthread").
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "app/NativeFonts.h"
#include "app/NativeGraphics.h"
#include "gz/BufferFontRenderer.h"
#include "gz/DrawFontRenderer.h"
#include "gz/GZFont.h"
#include "platform/ToolEvents.h"
#include "render/gd/GDriverBase.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Driver final : gd::cGDriverBase {};
struct FontHost final : IDrawFontRendererHost {   // linux/game_main_linux.cpp's
    cIGZFontRenderer* CreateBufferFontRenderer() override { auto* r = new cGZBufferFontRenderer(); r->AddRef(); return r; }
    cIGZBuffer* CreateBuffer() override { auto* b = new cGZBuffer(); b->AddRef(); return b; }
    void NativeColorToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = n >> 16; g = n >> 8; b = n; }
    bool RasterizeScaled(cIGZFont* font, std::uint32_t character, float scale, cGZScaledGlyph& out) override {
        return static_cast<cGZFont*>(font)->RasterizeScaled(character, scale, out);
    }
} fontHost;

cGZFont* MakeFont(native::FreeTypeFontHost& faces, const std::string& path) {   // as MakeFont there; null: no such file
    auto* font = new cGZFont(&faces);
    font->AddRef();
    font->SetFilePath(cRZString(path.c_str()));
    font->SetSize(13);
    font->SetAntialiasing(3);
    font->SetCodePage(8);
    font->SetRenderer(new cGZDrawFontRenderer(&fontHost));
    if (font->Init()) return font;
    font->SetRenderer(nullptr);   // it holds the font, and a Shutdown without an Init keeps it, as in the original
    font->Release();
    return nullptr;
}

std::vector<std::uint32_t> Text(cGZFont* font, native::Buffer& buffer, const char* text) {
    if (font) font->DrawTextLine(buffer.AsBuffer(), 1, 1, text, 2, 0xffffffu, 0, nullptr, nullptr);
    std::vector<std::uint32_t> pixels;
    for (std::uint32_t y = 0; y < buffer.Pixels()->Height(); ++y)
        for (std::uint32_t x = 0; x < buffer.Pixels()->Width(); ++x) pixels.push_back(buffer.Pixels()->GetPixel(x, y));
    return pixels;
}
}  // namespace

int main() {
    platform::MarkMainThread();
    Driver driver;
    native::Graphics graphics(&driver, 640, 480);
    graphics.SetDetailScale(1.5f, 1.25f);
    const auto detailed = [&](IWinBuffer* buffer) {
        float x = 0, y = 0;
        return graphics.BufferDetailScale(buffer, x, y) && x == 1.5f && y == 1.25f;
    };
    float x = 7, y = 7;
    CHECK(!graphics.DrawSystemCreateBuffer(0, 5) && !graphics.BufferDetailScale(graphics.PrimaryBuffer(), x, y) && x == 7 && y == 7);
    IWinBuffer* window = graphics.DrawSystemCreateBuffer(20, 10);   // as long as the test: the list is never empty
    CHECK(detailed(window) && native::Buffer::All().size() == 1);

    struct Idle final : platform::CityWorkerHooks {
        bool CanTick() override { return false; }
        double MsUntilTick() override { return 0; }
        std::uint32_t Tick(std::uint32_t) override { return 0; }
    } idle;
    platform::CityStartWorker(platform::SimThreadMode::Normal, &idle);   // the main thread's fonts and buffers are its own from here on
    {
        native::FreeTypeFontHost faces;
        const char* game = std::getenv("SC4_TEST_GAME_DIR");
        const std::string file = std::string(game ? game : "") + "/Fonts/Arial MT.mxf";
        cGZFont* font = MakeFont(faces, file);
        if (!font) std::printf("app_nativegraphics: no %s, the text is not drawn\n", file.c_str());
        std::atomic<int> made{0};
        std::atomic<bool> stop{false};
        std::thread simulation([&] {
            cGZFont* own = MakeFont(faces, file);
            std::vector<std::uint32_t> first;
            while (!stop) {
                native::Buffer scratch(32, 32, false);
                const std::vector<std::uint32_t> pixels = Text(own, scratch, "42");
                if (first.empty()) first = pixels;
                CHECK(pixels == first);
                ++made;
            }
            bool drawn = false;
            for (const std::uint32_t pixel : first) drawn |= (pixel & 0xffffffu) != 0;
            CHECK(drawn == (own != nullptr));
            if (own) own->Release();
        });
        while (!made) std::this_thread::yield();
        std::vector<std::uint32_t> first;
        for (int i = 0; i < 300 || made < 300; ++i) {
            IWinBuffer* other = graphics.DrawSystemCreateBuffer(32, 32);
            const std::vector<std::uint32_t> pixels = Text(font, *static_cast<native::Buffer*>(other), "17");
            if (first.empty()) first = pixels;
            CHECK(pixels == first && detailed(window) && detailed(other) && native::Buffer::All().size() == 2);
            other->Release();
        }
        stop = true;
        simulation.join();
        if (font) font->Release();
    }
    platform::CityShutdownRelease();
    window->Release();
    CHECK(native::Buffer::All().empty());
    if (failures == 0) std::printf("app_nativegraphics: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
