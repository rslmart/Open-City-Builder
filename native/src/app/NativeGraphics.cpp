#include "app/NativeGraphics.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

#include "gz/DrawContextRenderToBuffer.h"
#include "gz/DrawSystem.h"
#include "gz/GZFramework.h"
#include "platform/CityLock.h"

namespace native {

namespace {

// The recovered hardware engine with its hardware half attached. The original is one object (the SimGL class derives from the
// engine); the port keeps them as two and ties them here. Points and lines it answers Tesselate for are tesselated by the
// draw context (cGZDrawContext::TesselateDrawPoint / TesselateLine).
class HardwareEngine final : public cGZDrawContextRenderToHardware {
public:
    explicit HardwareEngine(ISimGLDrawServices* services) : simgl_(this, services) { SetHardwareRenderHost(&simgl_); }

private:
    cGZDrawContextRenderToSimGL simgl_;
};

// The software engine for private buffers: every non-antialiased primitive it answers Rasterize for is turned into spans by the
// draw context (cGZDrawContext::Rasterize*) and comes back through DrawPreclippedSpanList.
class SoftwareEngine final : public gz::cIGZDrawEngine {
public:
    explicit SoftwareEngine(cGZDrawContextRenderToBuffer* inner) : inner_(inner) {}
    ~SoftwareEngine() { inner_->Release(); }
    bool QueryInterface(std::uint32_t iid, void** out) override { return inner_->QueryInterface(iid, out); }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { if (--refs_ == 0) { delete this; return 0; } return refs_; }
    bool Init(gz::IDrawTargetBuffer* t) override { return inner_->Init(t); }
    void Shutdown() override { inner_->Shutdown(); }
    void GetCanvasArea(cRZRect& o) override { inner_->GetCanvasArea(o); }
    void SetClipRect(const cRZRect& c) override { inner_->SetClipRect(c); }
    void SetColorTable(int a, int b, const std::uint32_t* c) override { inner_->SetColorTable(a, b, c); }
    void SetAlphaBlend(int b) override { inner_->SetAlphaBlend(b); }
    void SetBltModulate(bool o) override { inner_->SetBltModulate(o); }
    void SetAntialiasing(bool o) override { inner_->SetAntialiasing(o); }
    void SetLineThickness(float t) override { inner_->SetLineThickness(t); }
    void SetGradientTransform(const float (*m)[4], float a, float b) override { inner_->SetGradientTransform(m, a, b); }
    bool SetBltSource(cIGZUnknown* s, float x, float y, float sx, float sy, cRZRect& c) override { return inner_->SetBltSource(s, x, y, sx, sy, c); }
    void ClearBltTiling() override { inner_->ClearBltTiling(); }
    void SetBltTiling(const cRZRect& t) override { inner_->SetBltTiling(t); }
    void Flush() override { inner_->Flush(); }
    void Suspend() override { inner_->Suspend(); }
    void Resume() override { inner_->Resume(); }
    bool LockTarget(gz::cGZBufferSurfaceDesc& d, bool w) override { return inner_->LockTarget(d, w); }
    void UnlockTarget() override { inner_->UnlockTarget(); }
    void DrawPreclippedSpanList(const std::uint32_t* s, int c) override { inner_->DrawPreclippedSpanList(s, c); }

    gz::eEngineDrawResult Draw(gz::eDrawingOp op, const float* p, int count) override { return inner_->Draw(op, p, count); }

private:
    cGZDrawContextRenderToBuffer* inner_;
    std::uint32_t refs_ = 1;
};

// The screen buffer's pixels (its context asks for the engine lazily, when it first needs a target, so the choice is made by
// the target rather than by when the request arrives).
gz::IDrawTargetBuffer* g_screenTarget = nullptr;
std::vector<Buffer*> g_buffers;   // Buffer::All

}  // namespace

namespace {
// The framework's draw system service (0xeb2ea3cb), looked up on each use: a cache released after the service shut down
// finds none (the original's caches skip the call without a framework).
template <typename F> void WithDrawSystem(F&& use) {
    void* raw = nullptr;
    cGZFramework* framework = cGZFramework::FrameWork();
    if (!framework || !framework->GetSystemService(kGZSID_cGZDrawSystem, kGZIID_cIGZDrawSystem, &raw) || !raw) return;
    auto* system = static_cast<cIGZDrawSystem*>(raw);
    use(*system);
    system->Release();
}
}  // namespace

void DriverServices::RegisterBufferCache(cIGZBufferHardwareCache* cache) { WithDrawSystem([&](cIGZDrawSystem& s) { s.RegisterBufferCache(cache); }); }
void DriverServices::UnregisterBufferCache(cIGZBufferHardwareCache* cache) { WithDrawSystem([&](cIGZDrawSystem& s) { s.UnregisterBufferCache(cache); }); }
std::uint32_t DriverServices::BufferCacheClock() {
    std::uint32_t clock = 0;
    WithDrawSystem([&](cIGZDrawSystem& s) { clock = s.GetBufferCacheClock(); });
    return clock;
}

const std::vector<Buffer*>& Buffer::All() { return g_buffers; }

Buffer::Buffer(int width, int height, bool onScreen, float detailX, float detailY) : onScreen_(onScreen) {
    detailed_ = !onScreen && (std::fabs(detailX - 1.0f) > 1e-4f || std::fabs(detailY - 1.0f) > 1e-4f);
    if (detailed_) {
        detailX_ = detailX;
        detailY_ = detailY;
        logical_ = {0, 0, width, height};
        width = std::max(1, gz::DetailEdge(float(width), detailX));
        height = std::max(1, gz::DetailEdge(float(height), detailY));
    }
    buffer_ = new cGZBuffer();
    buffer_->AddRef();   // this object's own reference (the draw-context wrappers hold theirs)
    if (onScreen) g_screenTarget = buffer_;
    // The screen is only a size and a colour space (the driver holds the pixels). A private buffer is shown by uploading it as a
    // texture, and cGZBufferSimGLCache only knows the formats the shipped game used: ARGB8888 for 32-bit, 16-bit otherwise.
    buffer_->Init(std::uint32_t(width), std::uint32_t(height), cGZBufferColorType{onScreen ? kBufferColorXRGB8888 : kBufferColorARGB8888, 32});
    buffer_->Fill(0, nullptr);
    context_ = new gz::cGZDrawContext();
    context_->AddRef();
    context_->SetTarget(buffer_);   // asks the draw-context host for the engine
    asBuffer_ = new gz::cGZDrawContextAsBuffer();
    asBuffer_->AddRef();
    asBuffer_->Init(context_, buffer_);
    if (detailed_) {
        context_->SetDetailScale(detailX_, detailY_, logical_);
        asBuffer_->SetLogicalArea(logical_);
    }
}

cRZRect Buffer::ToPixels(const cRZRect& r) const {
    if (!detailed_) return r;
    return {gz::DetailEdge(float(r.left), detailX_), gz::DetailEdge(float(r.top), detailY_), gz::DetailEdge(float(r.right), detailX_),
            gz::DetailEdge(float(r.bottom), detailY_)};
}

// A game pixel is tested at the buffer pixel under its centre.
bool Buffer::IsPixelTransparent(int x, int y) {
    if (detailed_) {
        x = int(std::floor((float(x) + 0.5f) * detailX_));
        y = int(std::floor((float(y) + 0.5f) * detailY_));
    }
    return buffer_->IsPixelTransparent(std::uint32_t(x), std::uint32_t(y));
}

Buffer::~Buffer() {
    if (listed_) {
        platform::AssertMainSide("the end of a window's buffer");
        g_buffers.erase(std::remove(g_buffers.begin(), g_buffers.end(), this), g_buffers.end());
    }
    if (asBuffer_) asBuffer_->Release();
    if (context_) context_->Release();
    if (buffer_) buffer_->Release();
}

// On the screen a fill is a context operation (it reaches the driver); in a private buffer it writes pixels.
bool Buffer::Fill(std::uint32_t color, const cRZRect& rect) {
    return onScreen_ ? asBuffer_->Fill(color, rect, nullptr) : buffer_->Fill(color, ToPixels(rect), nullptr);
}

// A plain copy (the source's colour key honoured). With detail on either side both rectangles go to pixels; when the
// sizes then differ (a game-size picture into a detailed buffer) the context stretches it the way it draws every picture.
// The source is a window buffer of this class or a game picture (WinBufferOfGZBuffer: the grids' icons), never assumed.
bool Buffer::Blt(IWinBuffer* source, const cRZRect& sourceRect, const cRZRect& destRect) {
    auto* src = dynamic_cast<Buffer*>(source);
    cIGZBuffer* from = src ? static_cast<cIGZBuffer*>(src->buffer_) : (source ? source->AsGZBuffer() : nullptr);
    if (!from) return false;
    const bool sourceDetailed = src && src->detailed_;
    const cRZRect fromPixels = sourceDetailed ? src->ToPixels(sourceRect) : sourceRect;
    if (onScreen_) return asBuffer_->Blt(from, fromPixels, destRect, nullptr);
    if (!detailed_ && !sourceDetailed) return buffer_->Blt(from, sourceRect, destRect, nullptr);
    const cRZRect sized{destRect.left, destRect.top, destRect.left + (sourceRect.right - sourceRect.left),
                        destRect.top + (sourceRect.bottom - sourceRect.top)};   // cGZBuffer::Blt copies the source's size
    const cRZRect toPixels = ToPixels(sized);
    if (toPixels.right - toPixels.left == fromPixels.right - fromPixels.left &&
        toPixels.bottom - toPixels.top == fromPixels.bottom - fromPixels.top)
        return buffer_->Blt(from, fromPixels, toPixels, nullptr);
    gz::cIGZDrawContext* ctx = asBuffer_->LockContext();   // resumes the context when it was suspended
    ctx->PushTransform();
    ctx->OffsetAbsolute(cRZPoint{0, 0});
    ctx->ClipReset();
    ctx->PushState();
    ctx->ResetToDefaultState();
    ctx->SetColor(0xffffffffu);
    ctx->Blt(from, fromPixels, sized);
    ctx->PopState();
    ctx->PopTransform();
    ctx->Flush();
    asBuffer_->UnlockContext();
    return true;
}

Graphics::Graphics(gd::cIGZGDriver* driver, int width, int height) : driver_(driver), services_(driver) {
    SetWinGraphics(this);
    gz::SetDrawContextHost(this);
    SetBufferHost(this);
    primary_.reset(new Buffer(width, height, true));   // the screen: its context gets the hardware engine
}
Graphics::~Graphics() = default;

void Graphics::SetDetailScale(float sx, float sy) {
    const char* off = std::getenv("SC4_UIDETAIL");
    if (off && off[0] == '0') sx = sy = 1.0f;
    detailX_ = sx > 0.0f ? sx : 1.0f;
    detailY_ = sy > 0.0f ? sy : 1.0f;
}

IWinBuffer* Graphics::DrawSystemCreateBuffer(int width, int height) {
    if (width <= 0 || height <= 0) return nullptr;
    platform::AssertMainSide("a window's new buffer");
    auto* buffer = new Buffer(width, height, false, detailX_, detailY_);
    g_buffers.push_back(buffer);
    buffer->listed_ = true;
    return buffer;
}

bool Graphics::BufferDetailScale(IWinBuffer* buffer, float& sx, float& sy) {
    for (Buffer* b : g_buffers) {
        if (b != buffer) continue;
        if (!b->Detailed()) return false;
        sx = b->DetailX();
        sy = b->DetailY();
        return true;
    }
    return false;
}

gz::cIGZDrawEngine* Graphics::CreateEngine(gz::IDrawTargetBuffer* target) {
    if (target == g_screenTarget) {
        auto* engine = new HardwareEngine(&services_);
        engine->AddRef();
        engine->Init(target);
        return engine;   // one counted reference, as the context expects
    }
    auto* inner = new cGZDrawContextRenderToBuffer();
    inner->AddRef();
    inner->Init(target);
    return new SoftwareEngine(inner);
}

}  // namespace native
