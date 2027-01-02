// The static view in the card's memory (render/gd/CityCards.h, built-in mod "modernbase") on a real OpenGL card: the same calls made as today and written
// down, then drawn from what was written; both frames are read back and must be the same but for a rounding. A Mac only: it has a context without a window.
#define GL_SILENCE_DEPRECATION
#include <cstdio>
#if !defined(__APPLE__)
int main() { std::puts("gd_citycards: skipped (it needs a context without a window)"); }
#else
#include <epoxy/gl.h>

#include <OpenGL/OpenGL.h>

#include <array>
#include <cstring>
#include <functional>
#include <random>
#include <vector>

#include "platform/MainThread.h"
#include "render/gd/CardDifference.h"
#include "render/gd/CityCards.h"
#include "render/gd/GLGDriver.h"

namespace gd { struct cGDCombiner { std::uint8_t raw[12]; }; }   // as sc4/DrawContext.h has it, byte by byte

static int failures = 0;
#define CHECK(cond) \
    do { \
        if (!(cond)) std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond), ++failures; \
    } while (0)

namespace {
struct Corner { float x, y, z; std::uint8_t color[4]; float uv[4]; };   // V3F_C4UB_2T2F
std::mt19937 dice(5);
constexpr int kWide = 300, kHigh = 200;

struct Lab {
    std::unique_ptr<gd::cGLGDriver> driver = gd::cGLGDriver::Create(kWide, kHigh, kWide * 3 / 2, kHigh * 3 / 2);
    std::vector<std::uint8_t> frames[2];   // of the last Same: today's, the card's

    // A picture of noise: any point that is not the right one shows.
    std::uint32_t Picture(std::uint32_t w, std::uint32_t h, bool dxt3 = false) {
        const std::uint32_t id = driver->CreateTexture(dxt3 ? 6 : 4, w, h, 1, 0);
        std::vector<std::uint32_t> points(std::size_t(w) * h);
        for (std::uint32_t& point : points) point = std::uint32_t(dice());
        driver->LoadTextureLevel(id, 0, 0, 0, w, h, dxt3 ? 9 : 3, 1, 0, points.data());
        CHECK(driver->GetError() == 0);
        return id;
    }
    void Stage(std::uint32_t stage, std::uint32_t picture, bool smooth, bool clampU, bool clampV) {
        driver->TexStage(stage);
        driver->SetTexture(picture, stage);
        driver->Enable(gd::state::Texturing);
        driver->TexEnv(0, 0, stage ? 2u : 1u);
        for (std::uint32_t p = 0; p < 4; ++p) driver->TexParameter(0, p, p < 2 ? (smooth ? 1u : 0u) : ((p == 2 ? clampU : clampV) ? 2u : 3u));
        driver->TexStageCoord(stage);
        driver->TexStage(0);
    }
    // A four-cornered strip, turned a little; the two coordinate sets go from `from` to `to`.
    void Quad(float x, float y, float size, float from, float to, std::uint8_t light = 255, bool away = false) {
        Corner c[4];
        for (int i = 0; i < 4; ++i) {
            const float u = float(away ? i & 1 : 1 - (i & 1)), v = float(i >> 1), at = to - from;
            c[i] = {x + size * (0.95f * u + 0.2f * v), y + size * (0.95f * v - 0.2f * u), 0.0f, {light, 200, light, 230}, {from + u * at, from + v * at, from + v * at, from + u * at}};
        }
        driver->InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, c);
        driver->DrawArrays(gd::prim::TriangleStrip, 0, 4);
    }
    gd::ICityCards& cards = *driver->CityCards();
    gd::CardTape tape;

    void Clear() {
        driver->SetViewport();
        driver->ClearColor(0.3f, 0.5f, 0.7f, 1.0f);
        driver->Clear(gd::kClearColor | gd::kClearDepth);
    }
    void Write(const std::function<void()>& draw) {
        tape.Clear();
        cards.Record(&tape);
        draw();
        cards.Record(nullptr);
        CHECK(cards.Put(0, tape.corners.data(), tape.corners.size()) && All(tape.indices));
    }
    bool All(const std::vector<std::uint32_t>& indices) { return indices.empty() || cards.List(indices, {{0, indices.size()}}) != 0; }
    void Read(std::vector<std::uint8_t>& frame) {
        std::uint32_t w = 0, h = 0;
        CHECK(driver->ReadBack(frame, w, h) && w == kWide * 3 / 2 && h == kHigh * 3 / 2);
    }
    void Equal(const char* name) {
        const gd::CardDifference d = gd::CompareCards(frames[0], frames[1], kWide * 3 / 2, kHigh * 3 / 2);
        std::size_t drawn = 0;
        for (std::size_t i = 0; i < frames[0].size(); i += 4) drawn += frames[0][i] != frames[0][0] || frames[0][i + 1] != frames[0][1];
        std::printf("%s: states %zu refused %u; drawn %zu any %zu more %zu largest %d at %d,%d patches %zu\n", name, tape.states.size(), tape.refused, drawn, d.any, d.more, d.largest, d.x, d.y, d.patches.size());
        CHECK(drawn > kWide * kHigh / 4);
        CHECK(d.Holds(frames[0].size() / 4));
    }
    // Today's frame and the card's are the same.
    void Same(const char* name, unsigned refused, const std::function<void()>& draw) {
        Clear(), draw(), Read(frames[0]);
        Write(draw);
        CHECK(tape.refused == refused && !tape.runs.empty());
        Clear();
        cards.Look({}, {1, 1, 1});
        cards.Draw(tape.runs.data(), tape.runs.size(), tape.states);
        Read(frames[1]);
        Equal(name);
    }
};
}  // namespace

int main() {
    const CGLPixelFormatAttribute wants[] = {kCGLPFAOpenGLProfile, CGLPixelFormatAttribute(kCGLOGLPVersion_3_2_Core), kCGLPFAColorSize, CGLPixelFormatAttribute(24), CGLPixelFormatAttribute(0)};
    CGLPixelFormatObj format = nullptr;
    CGLContextObj context = nullptr;
    GLint count = 0;
    if (CGLChoosePixelFormat(wants, &format, &count) != kCGLNoError || CGLCreateContext(format, nullptr, &context) != kCGLNoError) return std::puts("gd_citycards: skipped (no OpenGL here)"), 0;
    CGLSetCurrentContext(context);
    platform::MarkMainThread();
    Lab lab;
    gd::cGLGDriver& driver = *lab.driver;
    const float place[16] = {2.0f / kWide, 0, 0, 0, 0, -2.0f / kHigh, 0, 0, 0, 0, -0.5f, 0, -1, 1, 0.5f, 1};   // the game's points of the viewport, from its top left
    driver.MatrixMode(0), driver.LoadIdentity();
    driver.MatrixMode(1), driver.LoadMatrix(place);
    driver.Disable(gd::state::DepthTest), driver.Disable(gd::state::Blend);

    // Pictures of several sizes beside each other on one layer: repeated seams, clamped edges, each on its own axis, smooth and not, tested by their alpha.
    const std::uint32_t pictures[4] = {lab.Picture(64, 64), lab.Picture(32, 64, true), lab.Picture(16, 32), lab.Picture(8, 8)};
    driver.Enable(gd::state::AlphaTest), driver.AlphaFunc(gd::test::GEqual, 0.4f), driver.Enable(gd::state::CullFace);
    lab.Same("taps", 0, [&] {
        for (int i = 0; i < 16; ++i) {
            lab.Stage(0, pictures[i % 4], i / 4 % 2 == 0, i / 8 == 1, (i / 4 + i / 8) % 2 == 1);
            lab.Quad(5.0f + 62.0f * float(i % 4), 12.0f + 40.0f * float(i / 4), 37.0f + float(i % 3), -1.3f, 1.9f, 255, i == 5);   // one shows its back
        }
    });
    CHECK(lab.tape.indices.size() == 90 && lab.tape.states.size() == 1);   // the back is left out
    CHECK(lab.cards.Bytes().pictures == 16u * 256 * 256 * 4 && lab.cards.Bytes().corners == 75 * sizeof(gd::CardCorner));   // and a quarter more room
    driver.Disable(gd::state::AlphaTest), driver.Disable(gd::state::CullFace);

    // For the perf log one draw in kCardTimedDraw is timed.
    double took = 0.0;
    lab.tape.takeMs = &took, lab.tape.takes = 0;
    lab.Write([&] {
        lab.Stage(0, pictures[0], true, false, false);
        for (std::uint32_t i = 0; i < gd::kCardTimedDraw; ++i) lab.Quad(2.0f * float(i), 2, 40, 0, 1);
    });
    lab.tape.takeMs = nullptr;
    CHECK(took > 0.0 && lab.tape.takes == gd::kCardTimedDraw);

    // A mixed set of things written in one go, where much of the state stays or goes back to what it was, gives to the byte what each of them gives
    // alone, after a state in which nothing is as it needs it (the slow way: every state is sent and applied anew).
    {
        const auto corner = [](float x, float y, float u, float v) { return Corner{x, y, 0.0f, {255, 180, 90, 230}, {u, v, v, u}}; };   // (and some of another colour, below)
        std::array<Corner, 12> ground;
        for (int i = 0; i < 12; ++i) ground[std::size_t(i)] = corner(20.0f * float(i % 4) + 30.0f * float(i / 4), 30.0f * float(i / 2 % 2) + 20.0f * float(i / 4), float(i % 2), float(i / 2 % 2));
        ground[2].color[1] = 40, ground[5].color[2] = 250, ground[6].color[2] = 250, ground[9].color[3] = 100;
        const std::uint16_t cellIndices[6] = {4, 6, 5, 5, 6, 7};   // not from the first corner on
        const std::uint8_t byteIndices[3] = {8, 10, 9};
        const std::uint32_t wideIndices[6] = {0, 2, 1, 1, 2, 3};
        const auto wrap = [&](std::uint32_t u, std::uint32_t v, std::uint32_t smooth) {
            driver.TexParameter(0, 0, smooth), driver.TexParameter(0, 1, smooth), driver.TexParameter(0, 2, u), driver.TexParameter(0, 3, v);
        };
        const auto plain = [&](float shade, float x) {   // the whole state that a thing of this kind sets
            float view[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, x, 0, 0, 1};
            driver.MatrixMode(0), driver.LoadMatrix(view);
            driver.ColorMultiplier(shade, shade, shade), driver.AlphaMultiplier(1.0f);
            driver.TexStage(1), driver.Disable(gd::state::Texturing), driver.TexStage(0);
        };
        const auto cell = [&](std::uint32_t picture, float red) {   // a lot's ground: its combiner, and repeated for a moment as after every render state
            plain(1.0f, 0.0f);
            driver.SetTexture(picture, 0), driver.Enable(gd::state::Texturing);
            wrap(3, 3, 1), driver.TexStageCoord(0), driver.TexStageMatrix(nullptr, 0, 0, 0);
            wrap(2, 2, 1);
            const float factor[4] = {red, 0.5f, 0.6f, 0.9f};
            driver.TexEnv(0, 0, factor), driver.SetCombiner(gd::cGDCombiner{{3, 0, 2, 0, 1, 0, 3, 0}}, 0);
            driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, ground.data());
            driver.DrawElements(gd::prim::Triangles, 6, 3, cellIndices);
        };
        const auto model = [&](std::uint32_t picture, float shade, float x, int kind) {
            plain(shade, x);
            driver.SetTexture(picture, 0), driver.Enable(gd::state::Texturing), driver.TexEnv(0, 0, 1u);
            wrap(3, 3, 0), driver.TexStageCoord(0), driver.TexStageMatrix(nullptr, 0, 0, 0);
            driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, ground.data());
            if (kind == 0) driver.DrawElements(gd::prim::Triangles, 3, 1, byteIndices);
            else driver.DrawElements(gd::prim::Triangles, 6, 5, wideIndices);
            driver.DrawArrays(gd::prim::TriangleStrip, 4, 4);
        };
        const auto decal = [&](std::uint32_t picture, bool camera) {
            const float material[16] = {0.03f, 0, 0, 0, 0, -0.03f, 0, 0, 0, 0, 1, 0, 0.37f, 0.21f, 0, 1};
            plain(0.9f, 3.0f);
            driver.SetTexture(picture, 0), driver.Enable(gd::state::Texturing), driver.TexEnv(0, 0, 1u);
            wrap(3, 3, 1), driver.TexStageCoord(0), driver.TexStageMatrix(nullptr, 0, 0, 0);
            driver.TexStage(1), driver.SetTexture(pictures[1], 1), driver.Enable(gd::state::Texturing), driver.TexEnv(0, 0, 2u), wrap(3, 2, 1);
            driver.TexStageCoord(camera ? 0x10u : 1u), driver.TexStageMatrix(camera ? material : nullptr, 0, 0, 0), driver.TexStage(0);
            driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, ground.data());
            driver.DrawArrays(gd::prim::TriangleStrip, 0, 4);
        };
        const auto lines = [&] {   // refused
            plain(1.0f, 0.0f);
            driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, ground.data());
            driver.DrawArrays(gd::prim::Lines, 0, 2);
        };
        const auto torn = [&] { model(pictures[1], 0.8f, 40.0f, 1), driver.DrawArrays(gd::prim::Lines, 0, 2); };   // taken, then refused
        const std::vector<std::function<void()>> things = {
            [&] { cell(pictures[0], 0.7f); }, [&] { cell(pictures[0], 0.7f); }, [&] { cell(pictures[2], 0.7f); }, [&] { cell(pictures[2], 0.2f); },
            [&] { model(pictures[0], 0.5f, 7.0f, 0); }, [&] { model(pictures[0], 0.5f, 7.0f, 1); }, [&] { model(pictures[1], 0.8f, 7.0f, 1); }, [&] { model(pictures[1], 0.8f, 40.0f, 0); },
            [&] { decal(pictures[2], false); }, [&] { decal(pictures[2], true); }, lines, [&] { cell(pictures[2], 0.2f); }, [&] { model(pictures[1], 0.8f, 40.0f, 0); },
            [&] { decal(pictures[0], true); }, torn, [&] { cell(pictures[0], 0.7f); },
        };
        const auto spoil = [&] {
            float view[16] = {0.5f, 0, 0, 0, 0, 0.5f, 0, 0, 0, 0, 0.5f, 0, -9, 9, 0, 1};
            const float factor[4] = {0.1f, 0.2f, 0.3f, 0.4f};
            driver.MatrixMode(0), driver.LoadMatrix(view);
            driver.ColorMultiplier(0.13f, 0.14f, 0.15f), driver.AlphaMultiplier(0.25f);
            for (std::uint32_t stage = 2; stage-- > 0;) {
                driver.TexStage(stage), driver.SetTexture(pictures[3], stage), driver.Enable(gd::state::Texturing), driver.TexEnv(0, 0, 0u);
                wrap(2, 3, 0), driver.TexStageCoord(1), driver.TexStageMatrix(view, 0, 0, 0);
                driver.TexEnv(0, 0, factor);
                driver.Disable(gd::state::Texturing);
            }
            lab.Quad(0, 0, 5, 0, 1);   // applied, so the next state is a change
        };
        lab.Write([&] {
            for (const auto& thing : things) thing();
        });
        for (const gd::CardState& state : lab.tape.states) CHECK(state.mark == (state.blend ? gd::kDrawBlended : gd::kDrawOpaque));   // none is cut out
        const std::vector<gd::CardCorner> corners = lab.tape.corners;
        const std::vector<std::uint32_t> indices = lab.tape.indices;
        const std::vector<gd::CardRun> runs = lab.tape.runs;
        CHECK(lab.tape.refused == 2 && runs.size() == 21);
        std::uint64_t hash = 14695981039346656037ull;
        const auto add = [&hash](const void* p, std::size_t n) {
            for (std::size_t i = 0; i < n; ++i) hash = (hash ^ static_cast<const std::uint8_t*>(p)[i]) * 1099511628211ull;
        };
        add(corners.data(), corners.size() * sizeof corners[0]), add(indices.data(), indices.size() * sizeof indices[0]);
        add(runs.data(), runs.size() * sizeof runs[0]);
        for (const gd::CardState& state : lab.tape.states) add(&state, offsetof(gd::CardState, mark));   // (the mark came later)
        std::printf("mixed: %zu corners, %zu indices, %zu runs, bytes %016llx\n", corners.size(), indices.size(), runs.size(), static_cast<unsigned long long>(hash));
        CHECK(hash == 0x903a4f25ed85b64aull);   // of the same draws by the writing as it was before it was made cheaper (c61ca265)
        std::size_t corner0 = 0, index0 = 0, run0 = 0;
        for (const auto& thing : things) {
            spoil();
            lab.Write(thing);
            const gd::CardTape& alone = lab.tape;
            const bool fits = corner0 + alone.corners.size() <= corners.size() && index0 + alone.indices.size() <= indices.size() && run0 + alone.runs.size() <= runs.size();
            CHECK(fits);
            if (!fits) break;
            CHECK(std::memcmp(alone.corners.data(), corners.data() + corner0, alone.corners.size() * sizeof corners[0]) == 0);
            for (std::size_t i = 0; i < alone.indices.size(); ++i) CHECK(alone.indices[i] + corner0 == indices[index0 + i]);
            for (std::size_t i = 0; i < alone.runs.size(); ++i)
                CHECK(alone.runs[i].state == runs[run0 + i].state && alone.runs[i].first + index0 == runs[run0 + i].first && alone.runs[i].count == runs[run0 + i].count);
            corner0 += alone.corners.size(), index0 += alone.indices.size(), run0 += alone.runs.size();
        }
        CHECK(corner0 == corners.size() && index0 == indices.size() && run0 == runs.size());
        driver.MatrixMode(0), driver.LoadIdentity(), driver.ColorMultiplier(1, 1, 1), driver.AlphaMultiplier(1);
        driver.TexStage(1), driver.Disable(gd::state::Texturing), driver.TexStage(0);
    }

    // The frame's alpha, which the ambient occlusion reads: the ground's layers leave the same marks from the card. Draws that differ in nothing but
    // their layer stay apart.
    {
        const auto ground = [&] {
            const auto at = [&](int offset, float x, float y) { driver.Punt(gd::kDepthOffsetExtension, &offset), lab.Stage(0, pictures[0], false, true, true), lab.Quad(x, y, 90, 0, 1); };
            driver.Disable(gd::state::Blend), at(-3, 5, 20), at(0, 150, 20);
            driver.Enable(gd::state::Blend), driver.BlendFunc(4, 5);
            at(2, 5, 80), at(3, 5, -40), at(0, 60, 20), at(1, 90, 20);   // a decal, a shadow, a street on a slope, something else
            driver.BlendFunc(8, 1), at(0, 180, 20);                      // a beam of light
        };
        const auto marks = [&] {
            std::vector<std::uint8_t> alpha(std::size_t(kWide * 3 / 2) * (kHigh * 3 / 2)), all(alpha.size() * 4);   // (ReadBack gives an alpha of 255)
            glReadPixels(0, 0, kWide * 3 / 2, kHigh * 3 / 2, GL_RGBA, GL_UNSIGNED_BYTE, all.data());
            for (std::size_t i = 0; i < alpha.size(); ++i) alpha[i] = all[i * 4 + 3];
            return alpha;
        };
        driver.Enable(gd::state::DepthTest), driver.DepthFunc(gd::test::LEqual), driver.DepthMask(true);
        lab.Clear(), ground();
        const std::vector<std::uint8_t> today = marks();
        const std::size_t before = lab.tape.states.size();
        lab.Write(ground);
        CHECK(lab.tape.refused == 0 && lab.tape.runs.size() == 7);
        for (std::size_t i = 1; i < lab.tape.runs.size(); ++i) CHECK(lab.tape.runs[i].state != lab.tape.runs[i - 1].state);
        lab.Clear(), lab.cards.Look({}, {1, 1, 1}), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
        const std::vector<std::uint8_t> card = marks();
        std::size_t apart = 0, seen[256] = {};
        for (std::size_t i = 0; i < today.size(); ++i) apart += std::abs(int(today[i]) - int(card[i])) > 1, ++seen[card[i]];
        std::printf("marks: %zu differ; terrain %zu decal %zu shadow %zu light %zu\n", apart, seen[176], seen[165], seen[157], seen[115]);
        CHECK(apart * 1000 <= today.size() && seen[176] > 500 && seen[165] > 500 && seen[157] > 500 && seen[115] > 500 && glGetError() == GL_NO_ERROR);
        lab.tape.states.resize(before);   // (counted below)
        int none = 0;
        driver.Punt(gd::kDepthOffsetExtension, &none), driver.Disable(gd::state::DepthTest), driver.Disable(gd::state::Blend);
    }

    // The clamped edge: where the coordinate is 0 and where it is 1, a smooth reading takes half of its colour from beyond the picture, and that is
    // the edge's own again; not the other edge's (repeated), not a neighbour's on the layer.
    std::uint32_t columns[64];
    for (int i = 0; i < 64; ++i) columns[i] = i % 8 == 0 ? 0xffff0000u : i % 8 == 7 ? 0xff0000ffu : 0xff00ff00u;
    const std::uint32_t edged = driver.CreateTexture(4, 8, 8, 1, 0);
    driver.LoadTextureLevel(edged, 0, 0, 0, 8, 8, 3, 1, 0, columns);
    lab.Same("clamped", 0, [&] {
        lab.Stage(0, pictures[3], true, false, false), lab.Quad(2, 2, 5, 0, 1);   // a neighbour on the layer
        lab.Stage(0, edged, true, true, true);
        Corner c[4];
        for (int i = 0; i < 4; ++i) c[i] = {30.0f + 200.0f * float(i & 1), 10.0f + 150.0f * float(i >> 1), 0.0f, {255, 255, 255, 255}, {-0.5f + 2.0f * float(i & 1), -0.5f + 2.0f * float(i >> 1), 0, 0}};
        driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, c), driver.DrawArrays(gd::prim::TriangleStrip, 0, 4);
    });
    for (const auto& [x, blue, red] : {std::array{120, 0, 255}, {270, 255, 0}}) {   // the frame's points at 0.003 and 1.003, half way down
        const std::size_t at = (std::size_t(142) * (kWide * 3 / 2) + std::size_t(x)) * 4;
        for (const auto& f : lab.frames) {
            std::printf("clamped at %d: %d,%d,%d\n", x, f[at + 2], f[at + 1], f[at]);
            CHECK(f[at] == blue && f[at + 1] == 0 && f[at + 2] == red);
        }
    }

    // A picture laid over another, by corners and by the eye's place as a material has it; and the signed formula, with one over it, too.
    lab.Same("decal", 0, [&] {
        const float material[16] = {0.03f, 0, 0, 0, 0, -0.03f, 0, 0, 0, 0, 1, 0, 0.37f, 0.21f, 0, 1};
        for (int i = 0; i < 4; ++i) {
            lab.Stage(0, pictures[0], true, false, false), lab.Stage(1, pictures[1 + i % 2], i != 1, false, false);
            driver.TexStage(1), driver.TexStageCoord(i == 1 ? 0x10u : 1u), driver.TexStageMatrix(i == 1 ? material : nullptr, 0, 0, 0), driver.TexStage(0);
            if (i > 1) {
                const float factor[4] = {0.7f, 0.4f, 0.55f, 1.0f};
                driver.TexEnv(0, 0, factor);
                driver.SetCombiner(gd::cGDCombiner{{3, 0, 2, 0, 1, 0, 3, 0}}, 0);
            }
            lab.Quad(10.0f + 120.0f * float(i % 2), 25.0f + 80.0f * float(i / 2), 65.0f, 0.1f, 1.4f, 180, i == 3);   // without culling a back is seen
        }
    });
    CHECK(lab.tape.states.size() == 3 && lab.tape.runs.size() == 4);   // the plain one is new, the signed one too
    driver.TexStage(1), driver.Disable(gd::state::Texturing), driver.TexStage(0);

    // What no corner can carry is said, and nothing of it is written.
    lab.Write([&] {
        lab.Stage(0, pictures[0], true, false, false);
        Corner line[2] = {};
        driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, line);
        driver.DrawArrays(gd::prim::Lines, 0, 2);
        lab.Quad(80, 40, 120, 0, 1);
    });
    CHECK(lab.tape.refused == 1 && lab.tape.runs.size() == 1 && lab.tape.corners.size() == 4);

    // The view scrolls and the daylight changes: the corners stay as they were written down, at night. One lights itself; one takes the light's red only.
    const auto lit = [&](float light) {
        return [&, light] {
            lab.Stage(0, pictures[0], true, false, false);
            driver.ColorMultiplier(light, light * 0.9f, light * 0.8f), lab.tape.selfLit = false;
            lab.Quad(40, 40, 100, 0, 1);
            driver.ColorMultiplier(0.7f, 0.6f, 0.5f), lab.tape.selfLit = true;
            lab.Quad(150, 60, 100, 0, 1);
            const float factor[4] = {0.7f * light, 0.4f * light, 0.55f * light, 1.0f};
            driver.TexEnv(0, 0, factor), driver.SetCombiner(gd::cGDCombiner{{3, 0, 2, 0, 1, 0, 3, 0}}, 0);
            lab.Quad(50, 120, 60, 0, 1);
            driver.ColorMultiplier(1, 1, 1);
        };
    };
    const auto at = [&](float x, float y) {
        float moved[16];
        std::copy_n(place, 16, moved);
        moved[12] += x * 2.0f / kWide, moved[13] -= y * 2.0f / kHigh;
        driver.MatrixMode(1), driver.LoadMatrix(moved);
    };
    lab.tape.day[0] = 0.3f, lab.tape.day[1] = 0.3f * 0.9f, lab.tape.day[2] = 0.3f * 0.8f;
    lab.Write(lit(0.3f));
    const float day[3] = {0.8f, 0.8f * 0.9f, 0.8f * 0.8f};
    at(24, -10), lab.Clear(), lit(0.8f)(), lab.Read(lab.frames[0]);
    at(0, 0), lab.Clear();
    const gd::CardMove by{{{0, 0, 0, 24 * 2.0f / kWide}, {0, 0, 0, 10 * 2.0f / kHigh}}};
    lab.cards.Look(by, day);
    lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
    lab.Read(lab.frames[1]);
    lab.Equal("moved");

    // Within the clip there is, and nothing out of it: the rest is still the clear colour.
    lab.Clear();
    driver.SetViewport(60, 30, 100, 90);
    lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
    std::vector<std::uint8_t> clipped;
    lab.Read(clipped);
    std::size_t inside = 0, outside = 0;
    for (int y = 0; y < kHigh * 3 / 2; ++y)
        for (int x = 0; x < kWide * 3 / 2; ++x) {
            const std::size_t i = (std::size_t(y) * (kWide * 3 / 2) + std::size_t(x)) * 4;
            const bool in = x >= 90 && x < 240 && y >= kHigh * 3 / 2 - 45 - 135 && y < kHigh * 3 / 2 - 45;
            const std::uint8_t* const wanted = in ? &lab.frames[1][i] : &clipped[0];
            (in ? inside : outside) += std::equal(wanted, wanted + 3, &clipped[i]);
        }
    std::printf("clip: %zu inside, %zu outside\n", inside, outside);
    CHECK(inside == 150u * 135 && outside == clipped.size() / 4 - 150u * 135);
    driver.SetViewport();

    // Moved by a little more than whole points: an edge that lay before the middle of a point lies behind it then, as today.
    const auto upright = [&] {
        Corner c[4];
        for (int i = 0; i < 4; ++i) c[i] = {i & 1 ? 200.0f : 60.495f / 1.5f, i & 2 ? 180.0f : 20.0f, 0.0f, {255, 200, 255, 255}, {0.3f, 0.3f, 0.3f, 0.3f}};
        lab.Stage(0, pictures[0], false, false, false);
        driver.Disable(gd::state::CullFace);
        driver.InterleavedArrays(gd::vf::V3F_C4UB_2T2F, 0, c), driver.DrawArrays(gd::prim::TriangleStrip, 0, 4);
    };
    lab.tape.day[0] = lab.tape.day[1] = lab.tape.day[2] = 1.0f, lab.tape.selfLit = false;
    at(10.015f / 1.5f, 0), lab.Clear(), upright(), lab.Read(lab.frames[0]);
    at(0, 0), lab.Write(upright), lab.Clear();
    lab.cards.Look({{{0, 0, 0, 10.015f / 1.5f * 2.0f / kWide}}}, {1, 1, 1});
    lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
    lab.Read(lab.frames[1]);
    lab.Equal("moved between points");

    // The game loads another picture into a texture that corners name; then so many come that the layers are made anew, with the ones there are.
    std::vector<std::uint32_t> large;
    for (int i = 0; i < 20; ++i) large.push_back(lab.Picture(256, 256));
    const auto shown = [&](std::size_t count) {
        return [&, count] {
            lab.Stage(0, pictures[0], false, false, false), lab.Quad(0, 0, 100, 0, 1);
            for (std::size_t i = 0; i < count; ++i) lab.Stage(0, large[i], false, false, false), lab.Quad(float(i % 7) * 40.0f, 60.0f + float(i / 7) * 40.0f, 40, 0, 1);
        };
    };
    lab.Same("before", 0, shown(2));
    std::vector<std::uint32_t> points(64 * 64, 0xff20c0f0u);
    driver.LoadTextureLevel(pictures[0], 0, 0, 0, 64, 64, 3, 1, 0, points.data());
    lab.Clear(), shown(2)(), lab.Read(lab.frames[0]);
    lab.Clear(), lab.cards.Look({}, {1, 1, 1}), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states), lab.Read(lab.frames[1]);
    lab.Equal("another picture");
    lab.Same("many", 0, shown(large.size()));
    CHECK(lab.cards.Bytes().pictures == 32u * 256 * 256 * 4);
    const std::uint64_t serial = lab.cards.Serial();
    lab.cards.Drop();
    CHECK(lab.cards.Bytes().pictures == 0 && lab.cards.Bytes().corners == 0 && lab.cards.Bytes().indices == 0 && lab.cards.Serial() == serial && glGetError() == GL_NO_ERROR);
    lab.Same("after", 0, shown(3));

    // The corners come in pieces, and there is more and more room for them: those before are still there.
    lab.cards.Drop();
    lab.Clear(), shown(9)(), lab.Read(lab.frames[0]);
    lab.tape.Clear(), lab.cards.Record(&lab.tape), shown(9)(), lab.cards.Record(nullptr);
    const std::vector<gd::CardCorner>& all = lab.tape.corners;
    for (std::size_t from = 0; from < all.size(); from += 4) CHECK(lab.cards.Put(from, all.data() + from, 4));
    CHECK(lab.All(lab.tape.indices) && lab.cards.Bytes().corners >= all.size() * sizeof(gd::CardCorner));
    lab.Clear(), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states), lab.Read(lab.frames[1]);
    lab.Equal("in pieces");

    // A part of the list alone goes up once the card has drawn what it had. The second quad's indices become room: no triangle.
    std::vector<std::uint32_t> less = lab.tape.indices;
    std::fill_n(less.begin() + 6, 6, 0u);
    glFinish();
    CHECK(lab.cards.List(less, {{6, 12}}) == 6 * sizeof less[0]);
    lab.Clear(), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states), lab.Read(lab.frames[1]);
    const std::vector<std::uint8_t> part = lab.frames[1];
    CHECK(part != lab.frames[0] && glGetError() == GL_NO_ERROR);
    CHECK(lab.All(less));
    lab.Clear(), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states), lab.Read(lab.frames[1]);
    CHECK(part == lab.frames[1]);

    // Without a fence for what was drawn, and when the store cannot be mapped, all of the list goes into a new store. The map's error is not the new one's.
    const std::size_t whole = less.size() * sizeof less[0];
    const auto fence = epoxy_glFenceSync;
    epoxy_glFenceSync = [](GLenum, GLbitfield) -> GLsync { return nullptr; };
    lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
    epoxy_glFenceSync = fence;
    glFinish();
    CHECK(lab.cards.List(less, {{6, 12}}) == whole);
    const auto map = epoxy_glMapBufferRange;
    epoxy_glMapBufferRange = [](GLenum, GLintptr, GLsizeiptr, GLbitfield) -> void* { return glEnable(GL_NONE), nullptr; };
    CHECK(lab.cards.List(less, {{6, 12}}) == whole);
    epoxy_glMapBufferRange = map;
    CHECK(lab.cards.List(less, {{6, 12}}) == 6 * sizeof less[0] && glGetError() == GL_NO_ERROR);

    // A store that would pass the most the card's part may hold is not asked for, and nothing is taken.
    const gd::CardBytes had = lab.cards.Bytes();
    CHECK(!lab.cards.Put(gd::kMostCardBytes / sizeof(gd::CardCorner), lab.tape.corners.data(), 4));
    CHECK(lab.cards.Bytes().limit && lab.cards.Bytes().corners == had.corners && glGetError() == GL_NO_ERROR);

    // The card has no memory for more layers: the pictures that are there stay, what needs another one is drawn as ever, and nothing is asked again.
    lab.cards.Drop();
    lab.Same("few", 0, shown(2));
    static int asked = 0;
    const auto real = epoxy_glTexImage3D;
    epoxy_glTexImage3D = [](GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*) { ++asked, glEnable(GL_NONE); };   // an error of the card's own
    lab.Write(shown(large.size()));
    epoxy_glTexImage3D = real;
    CHECK(asked == 1 && lab.cards.Full() && lab.tape.refused == 5 && lab.cards.Bytes().pictures == 16u * 256 * 256 * 4 && glGetError() == GL_NO_ERROR);
    lab.Clear(), shown(large.size())(), lab.Read(lab.frames[0]);
    lab.Clear(), lab.cards.Draw(lab.tape.runs.data(), lab.tape.runs.size(), lab.tape.states);
    for (std::size_t i = large.size() - lab.tape.refused; i < large.size(); ++i) lab.Stage(0, large[i], false, false, false), lab.Quad(float(i % 7) * 40.0f, 60.0f + float(i / 7) * 40.0f, 40, 0, 1);
    lab.Read(lab.frames[1]);
    lab.Equal("no memory");
    lab.cards.Drop();
    glEnable(GL_NONE);   // somebody else's error is not taken for one of ours
    lab.Write(shown(large.size()));
    CHECK(lab.tape.refused == 0 && !lab.cards.Full());
    if (failures == 0) std::puts("gd_citycards: all passed");
    return failures != 0;
}
#endif
