// The animation recorder window's host (sc4/WinAnimationRecorder.h; the Recorder cheat and the view command 0xcab22c64):
// the application's ini file and folder, the window control manager, an "Arial MT" window font, buffers, the image
// writer, the frame's pixels (the GL driver's read-back, as the snapshot taker reads them), the animation tick manager, the
// window location saver and the city view; and the recording outline's host (sc4/WinResizableOutline.h): its font and lines.
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "app/NativeAnimationTicks.h"
#include "app/NativeBoot.h"
#include "app/NativeCitySystems.h"
#include "app/NativeSnapshot.h"
#include "app/NativeWinMgr.h"
#include "gz/Buffer.h"
#include "gz/GZFont.h"
#include "gz/GimexFactory.h"
#include "gz/GimexReaderWriter.h"
#include "gz/WinCtrlFactory.h"
#include "gz/WinFont.h"
#include "platform/ToolEvents.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/App.h"
#include "sc4/ServiceLocator.h"
#include "sc4/View3DWin.h"
#include "sc4/WinAnimationRecorder.h"
#include "sc4/WinLocationSaver.h"
#include "sc4/WinResizableOutline.h"

namespace native {
cGZFont* HtmlFont(const std::string& faces, std::uint32_t size, bool bold, bool italic, std::uint32_t decoration);   // linux/game_main_linux.cpp

namespace {
using namespace sc4;

// RZ::FO() vslot 0x48 FontAcquire(face, type, size, style, reuse): the game font file of that face at that pixel size as a
// window font (one reference); a face the game data does not have falls back to the default window font style.
gz::IWinFont* AcquireFont(const char* face, int size) {
    if (cGZFont* font = HtmlFont(face ? face : "", static_cast<std::uint32_t>(size), false, false, 0))
        if (gz::IWinFont* made = gz::MakeWinFont(font)) return made;
    gz::IWinFontSource* fonts = gz::WinFontSource();
    gz::IWinFont* fallback = fonts ? fonts->Font(gz::kWinDefaultFontStyle) : nullptr;
    if (fallback) fallback->AddRef();
    return fallback;
}

// The outline's font: the window font plus the cIGZFont style bits (vslots 0x78 / 0x80).
class OutlineFont final : public IOutlineFont {
public:
    explicit OutlineFont(gz::IWinFont* font) : font_(font) {}
    ~OutlineFont() { if (font_) font_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (--refs_ == 0) { delete this; return 0; }
        return refs_;
    }
    std::uint32_t GetStyle() override {
        cIGZFont* font = font_ ? font_->AsFont() : nullptr;
        return font ? font->GetStyle() : style_;
    }
    void SetStyle(std::uint32_t style) override {
        style_ = style;
        cIGZFont* font = font_ ? font_->AsFont() : nullptr;
        if (!font) return;
        const std::uint32_t current = font->GetStyle();
        for (int bit = 0; bit < 32; ++bit) {
            const std::uint32_t flag = 1u << bit;
            if ((current ^ style) & flag) font->SetStyle(static_cast<int>(flag), (style & flag) != 0);
        }
    }
    void DrawText(IWinBuffer* target, int x, int y, const char* text, std::uint32_t length, std::uint32_t color,
                  std::uint32_t color2, const cRZRect* clip, int flags) override {
        if (font_) font_->DrawText(target, x, y, text, length, color, color2, clip, flags);
    }
private:
    gz::IWinFont* font_;
    std::uint32_t refs_ = 0;
    std::uint32_t style_ = 0;
};

class OutlineHost final : public IResizableOutlineHost {
public:
    IOutlineFont* CreateFont(const char* face, int, int size, int, int) override {
        gz::IWinFont* font = AcquireFont(face, size);
        if (!font) return nullptr;
        auto* outline = new OutlineFont(font);
        outline->AddRef();
        return outline;
    }
    // cIGZBuffer vslot 0xf0 DrawLine on the window's draw buffer
    void DrawLine(IWinBuffer* target, int x0, int y0, int x1, int y1, std::uint32_t color, std::uint32_t thickness) override {
        if (cIGZBuffer* buffer = target ? target->AsGZBuffer() : nullptr)
            buffer->DrawLine(x0, y0, x1, y1, static_cast<int>(color), thickness);
    }
} g_outlineHost;

// nSGLDX7::IGDDriverColorBuffer slot 3 on the frame read-back: the rectangle (in main-window pixels) into `destination`.
class ColorBuffer final : public IWinAnimationColorBuffer {
public:
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { return refs_ > 1 ? --refs_ : (refs_ = 1); }   // one static instance
    cIGZBuffer* CopyColorBuffer(int x, int y, int width, int height, cIGZBuffer* destination) override {
        auto* buffer = dynamic_cast<cGZBuffer*>(destination);
        if (!buffer || width <= 0 || height <= 0) return nullptr;
        std::vector<std::uint8_t> frame;
        std::uint32_t frameW = 0, frameH = 0;
        if (!NativeReadFrame(frame, frameW, frameH) || frameW == 0 || frameH == 0) return nullptr;
        WinMgr* manager = ActiveWinMgr();
        cIGZWin* main = manager ? manager->GetMainWindow() : nullptr;
        const double scaleX = main && main->GetW() > 0 ? double(frameW) / main->GetW() : 1.0;
        const double scaleY = main && main->GetH() > 0 ? double(frameH) / main->GetH() : 1.0;
        auto* bits = static_cast<std::uint8_t*>(buffer->GetColorSurfaceBits());
        const std::uint32_t stride = buffer->GetColorSurfaceStride();
        if (!bits) return nullptr;
        for (int row = 0; row < height; ++row) {
            const int fy = static_cast<int>((y + row) * scaleY);
            for (int col = 0; col < width; ++col) {
                const int fx = static_cast<int>((x + col) * scaleX);
                std::uint8_t* out = bits + row * stride + col * 4;
                if (fx < 0 || fy < 0 || fx >= int(frameW) || fy >= int(frameH)) std::memset(out, 0, 4);
                else std::memcpy(out, &frame[(std::size_t(fy) * frameW + fx) * 4], 4);
            }
        }
        return destination;
    }
private:
    std::uint32_t refs_ = 1;
} g_colorBuffer;

// cISC4AnimationTickManager's three slots the window uses. Port: by calls, as the window has no need of the city (platform/ToolEvents.h).
class Tick final : public IWinAnimationTick {
public:
    void PauseAnimationSystem(bool paused) override { Send([paused](cSC4AnimationTickManager& atm) { atm.PauseAnimationSystem(paused); }); }
    void SetStepTickTimeDelta(std::uint32_t microseconds) override { Send([microseconds](cSC4AnimationTickManager& atm) { atm.SetStepTickTimeDelta(microseconds); }); }
    void StepAnimationSystem() override { Send([](cSC4AnimationTickManager& atm) { atm.StepAnimationSystem(); }); }
private:
    template <class Do> static void Send(Do run) {
        platform::CityCall([run] { if (cSC4AnimationTickManager* atm = AnimationTickManager()) run(*atm); });
    }
} g_tick;

class Host final : public IWinAnimationRecorderHost {
public:
    bool AppIniFilePath(cRZString& out) override {
        cSC4App* app = BootApplication();
        if (!app) return false;
        app->GetAppIniFilePath(out);
        return true;
    }
    bool AppDirectory(cRZString& out) override {
        cSC4App* app = BootApplication();
        if (!app) return false;
        app->GetAppDirectory(out);
        return true;
    }
    gz::cIGZWinCtrlMgr* WinCtrlMgr() override { return gz::WinCtrlMgr(); }
    // cIGZFontSys::FontAcquire(face, type, size, style, reuse): the game font of that face and pixel size as a window font
    gz::IWinFont* CreateFont(const char* face, int, int size, int, bool) override { return AcquireFont(face, size); }
    cIGZBuffer* CreateBuffer() override {
        auto* buffer = new cGZBuffer();
        buffer->AddRef();
        return buffer;
    }
    bool SaveImage(const cIGZString& path, cIGZBuffer* buffer, std::uint32_t flags) override {
        cGZGimexFactory factory;
        factory.AddRef();
        factory.makeReader = [] { return static_cast<cIGZGimexReader*>(new cGZGimexReader()); };
        factory.makeWriter = [] { return static_cast<cIGZGimexWriter*>(new cGZGimexWriter()); };
        return factory.SaveToFile(path, buffer, flags);
    }
    IWinAnimationColorBuffer* ColorBuffer() override {
        g_colorBuffer.AddRef();
        return &g_colorBuffer;
    }
    IWinAnimationTick* AnimationTick() override { return AnimationTickManager() ? &g_tick : nullptr; }
    cSLWinLocationSaver* WinLocationSaver() override { return static_cast<cSLWinLocationSaver*>(SL::spWinLocationSaver); }
    cIGZWin* View3DWindow() override { return static_cast<cIGZWin*>(CityView3DWin()); }
    cIGZBuffer* WindowBuffer(IWinBuffer* buffer) override { return buffer ? buffer->AsGZBuffer() : nullptr; }
} g_host;

}  // namespace

void InstallWinAnimationRecorderHost() {
    sc4::SetWinAnimationRecorderHost(&g_host);
    sc4::SetResizableOutlineHost(&g_outlineHost);
}

cIGZWin* NativeCreateWinAnimationRecorder() {
    WinMgr* manager = ActiveWinMgr();
    if (!manager) return nullptr;
    auto* recorder = new cSC4WinAnimationRecorder(manager);
    recorder->AddRef();
    return recorder;
}

// The TakeSnapshot command's capture (GOG Windows 0x005f9560): the driver's color-buffer extension copies the window's
// pixels (x, y, width, height) into a fresh buffer and the image factory writes it to `path` with quality 100.
bool NativeTakeWindowSnapshot(const cIGZString& path, std::uint32_t x, std::uint32_t y, std::uint32_t width, std::uint32_t height) {
    cIGZBuffer* buffer = g_host.CreateBuffer();
    bool saved = false;
    if (buffer->Init(width, height, cGZBufferColorType{kBufferColorARGB8888, 32}) &&
        g_colorBuffer.CopyColorBuffer(int(x), int(y), int(width), int(height), buffer))
        saved = g_host.SaveImage(path, buffer, 100);
    buffer->Release();
    return saved;
}

void NativeRecorderSetAnimationOutputDirectory(cIGZWin* recorder, const cIGZString& directory, bool create) {
    if (auto* window = dynamic_cast<cSC4WinAnimationRecorder*>(recorder)) window->SetAnimationOutputDirectory(directory, create);
}

}  // namespace native
