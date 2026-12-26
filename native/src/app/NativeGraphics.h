// NativeGraphics — the game's own 2-D draw path running on the native Metal driver. The screen buffer's draw context uses the
// recovered hardware engine (cGZDrawContextRenderToHardware) with the recovered hardware half (cGZDrawContextRenderToSimGL),
// which issues cIGZGDriver calls into cMetalGDriver; windows with a private buffer (winflag_pbuff) draw into CPU buffers with
// the recovered software engine and are shown on the screen by a hardware blit (buffer -> texture cache -> textured quads), which
// is what the shipped game does. Nothing here is a software presentation: the frame is whatever the driver holds.
//
// Not game code (there is no original counterpart): the seams the recovered classes expect (IWinGraphics, IDrawContextHost,
// IBufferHost, ISimGLDrawServices) implemented over the driver.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "gz/Buffer.h"
#include "gz/DrawContext.h"
#include "gz/DrawContextAsBuffer.h"
#include "gz/DrawContextRenderToHardware.h"
#include "gz/DrawContextRenderToSimGL.h"
#include "gz/Win.h"
#include "render/gd/IGZGDriver.h"

namespace native {

// RZ::GS() / the draw system as the hardware half reaches them.
class DriverServices final : public ISimGLDrawServices {
public:
    explicit DriverServices(gd::cIGZGDriver* driver) : driver_(driver) {}
    // The GL texture caches register with the draw system service, which flushes those unused for more than four of its
    // clock steps (cGZDrawSystem::OnTick); BufferCacheClock is that clock.
    void RegisterBufferCache(cIGZBufferHardwareCache* cache) override;
    void UnregisterBufferCache(cIGZBufferHardwareCache* cache) override;
    gd::cIGZGDriver* GetGDriver() override { return driver_; }
    void DriverStateChanged() override {}
    void ScreenDirty() override {}
    bool TranslucencyAllowed() override { return true; }
    float TranslucencyThreshold() override { return 0.5f; }
    std::uint32_t BufferCacheClock() override;

private:
    gd::cIGZGDriver* driver_;
};

// An IWinBuffer over a cGZBuffer (XRGB8888) with its own draw context. The screen buffer's context draws through the driver;
// a private buffer's context draws into its pixels.
class Buffer final : public IWinBuffer {
public:
    // `detailX` / `detailY` (phase 9, private buffers only): pixels per game pixel. The buffer is that much larger and its
    // context draws game coordinates at that detail; GetBounds stays the game-size rectangle every caller works with.
    Buffer(int width, int height, bool onScreen, float detailX = 1.0f, float detailY = 1.0f);
    ~Buffer();
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    // A private buffer goes with its last reference (it never did: every window's private buffer stayed for the rest of
    // the session, ~900 per city visit). The screen buffer belongs to Graphics (primary_) and is never deleted here.
    std::uint32_t Release() override {
        if (--refs_ > 0 || onScreen_) return static_cast<std::uint32_t>(refs_ < 0 ? 0 : refs_);
        delete this;
        return 0;
    }

    const cRZRect* GetBounds() const override { return detailed_ ? &logical_ : buffer_->GetBufferArea(); }
    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return buffer_->ConvertRGBValueToNative(r, g, b); }
    void NativeToRGB(std::uint32_t native, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { buffer_->ConvertNativeValueToRGB(native, r, g, b); }
    void* GetDrawContext() override { return asBuffer_->GetDrawContext(); }
    // Windows cGZWin::set_fade_state / fade_advance (0x0099caad / 0x0099c026): the fade alpha is the private buffer's shade
    // colour (white, iid 0x86d72b57), which PlotPresent reads back as the blit colour.
    bool SetFadeAlpha(std::uint8_t alpha) override { return buffer_->SetShadeColor(0xff, 0xff, 0xff, alpha); }
    bool GetShadeColor(std::uint8_t& r, std::uint8_t& g, std::uint8_t& b, std::uint8_t& a) override { return buffer_->GetShadeColor(r, g, b, a); }
    bool Fill(std::uint32_t color, const cRZRect& rect) override;
    void SetTransparency(std::uint32_t color) override { buffer_->SetTransparency(color); }
    bool GetTransparency() override { return buffer_->GetTransparency(); }
    bool IsPixelTransparent(int x, int y) override;
    bool GetTransparentColor(std::uint32_t& color) override { return buffer_->GetTransparentColor(color); }
    void RemoveTransparency() override { buffer_->RemoveTransparency(); }
    gz::IDrawTargetBuffer* AsDrawSource() override { return buffer_; }
    bool Blt(IWinBuffer* source, const cRZRect& sourceRect, const cRZRect& destRect) override;

    cIGZBufferDrawTarget* QueryDrawTarget() override { return asBuffer_; }
    cIGZBuffer* AsBuffer() { return asBuffer_; }
    cIGZBuffer* AsGZBuffer() override { return asBuffer_; }
    cGZBuffer* Pixels() { return buffer_; }
    bool OnScreen() const { return onScreen_; }
    // The detail scale (1 x 1 for the screen and for a buffer made without one) and a game rectangle in this buffer's pixels.
    bool Detailed() const { return detailed_; }
    float DetailX() const { return detailX_; }
    float DetailY() const { return detailY_; }
    cRZRect ToPixels(const cRZRect& r) const;
    // Every window's private buffer, the main thread's list (BufferDetailScale, debug dumps). A buffer made elsewhere is in none: the
    // simulation thread draws a call number or a sign's text in one of its own (built-in mod "simthread").
    static const std::vector<Buffer*>& All();

private:
    friend class Graphics;   // DrawSystemCreateBuffer lists what it makes
    int refs_ = 1;
    bool onScreen_;
    bool listed_ = false;
    bool detailed_ = false;
    float detailX_ = 1.0f, detailY_ = 1.0f;
    cRZRect logical_{};
    cGZBuffer* buffer_ = nullptr;
    gz::cGZDrawContext* context_ = nullptr;
    gz::cGZDrawContextAsBuffer* asBuffer_ = nullptr;
};

class Graphics final : public IWinGraphics, public gz::IDrawContextHost, public IBufferHost {
public:
    Graphics(gd::cIGZGDriver* driver, int width, int height);
    ~Graphics();

    Buffer* Primary() { return primary_.get(); }
    DriverServices& Services() { return services_; }

    std::uint32_t MakeNativeColor(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return primary_->MakeNativeColor(r, g, b); }
    void NativeToRGB(std::uint32_t n, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { primary_->NativeToRGB(n, r, g, b); }
    IWinBuffer* PrimaryBuffer() override { return primary_.get(); }
    bool DrawSystemActive() override { return true; }
    // An empty window has no private buffer (cGZBuffer::Init refuses a zero size; the native buffer crashed on one).
    IWinBuffer* DrawSystemCreateBuffer(int width, int height) override;
    bool BufferDetailScale(IWinBuffer* buffer, float& sx, float& sy) override;
    // Phase 9: private buffers made from now on hold this many pixels per game pixel (window pixels / game resolution), so
    // windows are drawn at the frame's resolution. SC4_UIDETAIL=0 keeps them at the game's resolution.
    void SetDetailScale(float sx, float sy);
    IWinBuffer* GraphicsCreateBuffer() override { return nullptr; }
    bool GetPrivateBufferKeyColor(std::uint32_t& nativeColor) override { nativeColor = primary_->MakeNativeColor(0xff, 0x00, 0xff); return true; }

    gz::cIGZDrawEngine* CreateEngine(gz::IDrawTargetBuffer* target) override;

    bool HasGraphicsSystem() override { return true; }
    cGZBufferColorType DisplayColorType() override { return {kBufferColorARGB8888, 32}; }
    bool QueryTextureBitCount(std::uint32_t& bits) override { bits = 32; return true; }

private:
    gd::cIGZGDriver* driver_;
    DriverServices services_;
    std::unique_ptr<Buffer> primary_;
    float detailX_ = 1.0f, detailY_ = 1.0f;
};

}  // namespace native
