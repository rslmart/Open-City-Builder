#include <map>
#include <cstdio>
#include <atomic>
#include <new>
#include <string>
#include <thread>
#include <vector>

#include "gz/Buffer.h"
#include "gz/DrawContext.h"
#include "platform/MainThread.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace gz;

namespace {
struct Engine final : cIGZDrawEngine {
    std::vector<std::string> log;
    cRZRect lastClip, canvas{0, 0, 100, 50};
    int lastBlend = -1; float lastThickness = -1;
    std::vector<float> lastPoints; eDrawingOp lastOp = eDrawingOp::Point;
    bool bltResult = true; cRZRect bltClip{10, 10, 20, 20};
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool Init(IDrawTargetBuffer*) override { log.push_back("init"); return true; }
    void Shutdown() override { log.push_back("shutdown"); }
    void GetCanvasArea(cRZRect& out) override { out = canvas; }
    void SetClipRect(const cRZRect& c) override { lastClip = c; log.push_back("clip"); }
    void SetColorTable(int, int, const std::uint32_t*) override { log.push_back("colors"); }
    void SetAlphaBlend(int b) override { lastBlend = b; log.push_back("alpha"); }
    void SetBltModulate(bool) override { log.push_back("mod"); }
    void SetAntialiasing(bool) override { log.push_back("aa"); }
    void SetLineThickness(float t) override { lastThickness = t; log.push_back("thick"); }
    void SetGradientTransform(const float (*)[4], float, float) override { log.push_back("grad"); }
    std::uint32_t firstTexel = 0;   // of the last source that is a plain buffer
    bool SetBltSource(cIGZUnknown* source, float, float, float, float, cRZRect& clip) override {
        if (auto* picture = dynamic_cast<cGZBuffer*>(source)) firstTexel = picture->GetPixel(0, 0);
        clip = bltClip;
        log.push_back("bltsrc");
        return bltResult;
    }
    void ClearBltTiling() override { log.push_back("cleartile"); }
    void SetBltTiling(const cRZRect&) override { log.push_back("tile"); }
    void Flush() override { log.push_back("flush"); }
    void Suspend() override { log.push_back("suspend"); }
    void Resume() override { log.push_back("resume"); }
    bool LockTarget(cGZBufferSurfaceDesc&, bool) override { log.push_back("lock"); return true; }
    void UnlockTarget() override { log.push_back("unlock"); }
    std::map<eDrawingOp, eEngineDrawResult> answer;   // ops the engine hands back (default: done)
    std::vector<std::pair<eDrawingOp, std::vector<float>>> draws;
    std::vector<std::vector<std::uint32_t>> spanLists;
    eEngineDrawResult Draw(eDrawingOp op, const float* p, int n) override {
        lastOp = op; lastPoints.assign(p, p + n * 2); log.push_back("draw");
        draws.push_back({op, lastPoints});
        auto it = answer.find(op);
        return it == answer.end() ? eEngineDrawResult::Done : it->second;
    }
    void DrawPreclippedSpanList(const std::uint32_t* s, int n) override { spanLists.emplace_back(s, s + n * 2); }
};
struct Host final : IDrawContextHost {
    Engine engine;
    cIGZDrawEngine* CreateEngine(IDrawTargetBuffer*) override { return &engine; }
};
struct Buffer final : IDrawTargetBuffer {
    cRZRect area{0, 0, 100, 50};
    int refs = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    const cRZRect* GetBufferArea() const override { return &area; }
    std::uint32_t ConvertRGBValueToNative(std::uint8_t r, std::uint8_t g, std::uint8_t b) override { return (r << 16) | (g << 8) | b | 0xff000000u; }
};
}  // namespace

int main() {
    Host host; Buffer buffer;
    SetDrawContextHost(&host);
    auto* dc = new cGZDrawContext();
    dc->AddRef();
    CHECK(!dc->IsTargetAttached());
    dc->SetTarget(&buffer);
    CHECK(dc->IsTargetAttached() && buffer.refs == 1 && dc->GetEngine() == &host.engine);
    CHECK(dc->GetCanvasArea().right == 100 && dc->GetClipRect().bottom == 50);

    // clip + transform stack
    dc->PushTransform();
    dc->Offset({10, 5});
    CHECK(dc->GetOrigin().x == 10 && dc->GetOrigin().y == 5 && dc->GetTransformStackDepth() == 1);
    dc->Clip({0, 0, 20, 20});                         // moved to (10,5)-(30,25)
    CHECK(dc->GetClipRect().left == 10 && dc->GetClipRect().top == 5 && dc->GetClipRect().right == 30 && dc->GetClipRect().bottom == 25);
    CHECK(host.engine.lastClip.right == 30);
    dc->Clip({200, 200, 210, 210});                   // misses entirely
    CHECK(dc->GetClipRect().left == 0 && dc->GetClipRect().right == 0);
    dc->PopTransform();
    CHECK(dc->GetClipRect().right == 100 && dc->GetOrigin().x == 0 && dc->GetTransformStackDepth() == 0);
    dc->ClipReset();

    // drawing goes through the origin
    dc->Offset({3, 4});
    dc->Point(1, 2);
    CHECK(host.engine.lastOp == eDrawingOp::Point && host.engine.lastPoints[0] == 4.5f && host.engine.lastPoints[1] == 6.5f);
    dc->Line(0, 0, 10, 10);
    CHECK(host.engine.lastOp == eDrawingOp::Line && host.engine.lastPoints.size() == 4 && host.engine.lastPoints[2] == 13.5f);
    dc->Ellipse(0, 0, 4, 4);
    CHECK(host.engine.lastOp == eDrawingOp::FillEllipse);       // the original quirk
    dc->Fill({1, 1, 5, 5});
    CHECK(host.engine.lastOp == eDrawingOp::FillRect && host.engine.lastPoints[0] == 4.0f);
    dc->Clear();                                                 // untransformed
    CHECK(host.engine.lastPoints[0] == 0.0f && host.engine.lastPoints[2] == 100.0f);
    dc->OffsetAbsolute({0, 0});

    // state
    dc->PushState();
    dc->SetAlphaBlend(3);
    dc->SetLineThickness(-2.0f);
    CHECK(host.engine.lastBlend == 3 && host.engine.lastThickness == 0.0f);
    dc->SetLineThickness(2.4f);
    dc->PopState();
    CHECK(host.engine.lastBlend == 0 && host.engine.lastThickness == 1.0f);
    const std::size_t before = host.engine.log.size();
    dc->SetAlphaBlend(0);                                        // unchanged: engine not touched
    CHECK(host.engine.log.size() == before);
    dc->SetColor(2, 0x102030);
    CHECK(host.engine.log.back() == "colors");

    // blt sets the engine's clip to the intersection with the blit clip
    Buffer source;
    dc->Blt(&source, {0, 0, 10, 10}, {20, 20, 40, 40});
    CHECK(host.engine.lastPoints.size() == 4);                   // the destination fill
    host.engine.log.clear();
    dc->SetBlt(nullptr, 0, 0, 1, 1);
    CHECK(host.engine.lastClip.left == 10 && host.engine.lastClip.right == 20);   // blit clip inside the user clip
    dc->SetBltTiling({0, 0, 4, 4});
    CHECK(host.engine.lastClip.right == 100);                    // tiling: plain clip again
    dc->ClearBltTiling();
    dc->ClearBlt();
    CHECK(host.engine.lastClip.right == 100);

    dc->Suspend(); dc->Suspend();
    CHECK(dc->IsSuspended());
    dc->Resume();
    CHECK(dc->IsSuspended() && host.engine.log.back() == "suspend");
    dc->Resume();
    CHECK(!dc->IsSuspended() && host.engine.log.back() == "resume");

    // ---- the software fallbacks (Mac i386 0x0045c3dc..0x0045f998) ----
    auto span = [](int y, int x) { return static_cast<std::uint32_t>(y * 0x10000 + x); };
    auto reset = [&]() { host.engine.answer.clear(); host.engine.draws.clear(); host.engine.spanLists.clear(); };
    {   // a rasterized rectangle: rows ceil(v - 0.5), one span per row
        reset();
        host.engine.answer[eDrawingOp::FillRect] = eEngineDrawResult::Rasterize;
        dc->Fill({2, 3, 5, 5});
        CHECK(host.engine.spanLists.size() == 1);
        CHECK(host.engine.spanLists.size() == 1 && host.engine.spanLists[0] ==
              (std::vector<std::uint32_t>{span(3, 2), span(3, 5), span(4, 2), span(4, 5)}));
    }
    {   // a rasterized line through pixel centres 1..4: the diamond rule leaves the end pixel out; the spans are handed
        // over after the segment and again at the end (quirk kept)
        reset();
        host.engine.answer[eDrawingOp::Line] = eEngineDrawResult::Rasterize;
        dc->Line(1, 2, 4, 2);
        const std::vector<std::uint32_t> pixels{span(2, 1), span(2, 2), span(2, 2), span(2, 3), span(2, 3), span(2, 4)};
        CHECK(host.engine.spanLists.size() == 2);
        CHECK(!host.engine.spanLists.empty() && host.engine.spanLists[0] == pixels);
        CHECK(host.engine.spanLists.size() == 2 && host.engine.spanLists[1] == pixels);
    }
    {   // a tesselated line: one quad, the pixel thickness across and half a pixel past both ends
        reset();
        host.engine.answer[eDrawingOp::Line] = eEngineDrawResult::Tesselate;
        dc->Line(1, 2, 4, 2);
        CHECK(host.engine.draws.size() == 2 && host.engine.draws[1].first == eDrawingOp::FillQuad);
        CHECK(host.engine.draws.size() == 2 && host.engine.draws[1].second == (std::vector<float>{1, 2, 1, 3, 5, 3, 5, 2}));
    }
    {   // a rasterized filled ellipse (0,0)-(4,4): rows 0..3, the circle equation per row
        reset();
        host.engine.answer[eDrawingOp::FillEllipse] = eEngineDrawResult::Rasterize;
        dc->FillEllipse(0, 0, 4, 4);
        CHECK(host.engine.spanLists.size() == 1 && host.engine.spanLists[0] ==
              (std::vector<std::uint32_t>{span(0, 1), span(0, 3), span(1, 0), span(1, 4), span(2, 0), span(2, 4), span(3, 1), span(3, 3)}));
    }
    {   // a tesselated quad: two triangles 0 1 2 and 0 2 3
        reset();
        host.engine.answer[eDrawingOp::FillQuad] = eEngineDrawResult::Tesselate;
        const float quad[8] = {0, 0, 4, 0, 4, 4, 0, 4};
        dc->DrawNoTransform(eDrawingOp::FillQuad, quad, 4);
        CHECK(host.engine.draws.size() == 2 && host.engine.draws[1].first == eDrawingOp::FillTri);
        CHECK(host.engine.draws.size() == 2 && host.engine.draws[1].second == (std::vector<float>{0, 0, 4, 0, 4, 4, 0, 0, 4, 4, 0, 4}));
    }
    {   // a rasterized straight curve from x 0.5 to 3.5 on row 0: one forward-difference step (largest difference 0), and
        // the walk takes one step more than that (quirk kept, JLE at i386 0x0045f8bc), so it runs on to x 6.5: pixels 0..5
        reset();
        host.engine.answer[eDrawingOp::CubicBezier] = eEngineDrawResult::Rasterize;
        const float curve[8] = {0.5f, 0.5f, 1.5f, 0.5f, 2.5f, 0.5f, 3.5f, 0.5f};
        dc->DrawNoTransform(eDrawingOp::CubicBezier, curve, 4);
        std::vector<std::uint32_t> row;
        for (int x = 0; x <= 5; ++x) { row.push_back(span(0, x)); row.push_back(span(0, x) + 1); }
        CHECK(host.engine.spanLists.size() == 3 && host.engine.spanLists.back() == row);
    }
    reset();
    {   // Port (built-in mod "simthread"): pictures kept for a larger detail, while another thread lets go of buffers of its own and of one
        // that was drawn; a new buffer at the same address never shows the old one's picture.
        platform::MarkMainThread();
        dc->SetDetailScale(1.5f, 1.5f, {0, 0, 66, 33});
        const auto fill = [](cGZBuffer& b, std::uint32_t colour) {
            CHECK(b.Init(8, 8, {kBufferColorARGB8888, 32}));
            b.Fill(colour, nullptr);
        };
        const auto shown = [&](cGZBuffer& b) {
            dc->Blt(&b, {0, 0, 8, 8}, {0, 0, 8, 8});
            return host.engine.firstTexel;
        };
        alignas(cGZBuffer) unsigned char place[sizeof(cGZBuffer)];
        for (const std::uint32_t colour : {0xff112233u, 0xff445566u}) {
            auto* buffer = new (place) cGZBuffer();
            buffer->AddRef();
            fill(*buffer, colour);
            CHECK(shown(*buffer) == colour && shown(*buffer) == colour);
            std::thread([&] { buffer->~cGZBuffer(); }).join();
        }
        std::atomic<bool> stop{false};
        std::thread other([&] {
            while (!stop) {
                auto* own = new cGZBuffer();
                own->AddRef();
                own->Release();
            }
        });
        for (int i = 0; i < 200; ++i) {
            auto* buffer = new cGZBuffer();
            buffer->AddRef();
            fill(*buffer, 0xff000000u + static_cast<std::uint32_t>(i));
            CHECK(shown(*buffer) == 0xff000000u + static_cast<std::uint32_t>(i));
            buffer->Release();
        }
        stop = true;
        other.join();
        dc->SetDetailScale(1, 1, {0, 0, 100, 50});
    }

    dc->SetTarget(nullptr);
    CHECK(!dc->IsTargetAttached() && buffer.refs == 0 && dc->GetEngine() == nullptr);
    dc->Release();
    std::printf(failures ? "FAILED\n" : "gz_drawcontext ok\n");
    return failures != 0;
}
