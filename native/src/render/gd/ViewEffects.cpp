#include "render/gd/ViewEffects.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <sstream>

namespace gd {

namespace {
ViewEffectSettings g_settings;
bool g_cityOnScreen = false;
int ValidSamples(int n) { return n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1; }
}  // namespace

void SetViewEffectSettings(const ViewEffectSettings& settings) { g_settings = settings; }

ViewEffectSettings CurrentViewEffectSettings() {
    static const char* const forced = std::getenv("SC4_VIEWFX");
    if (forced && *forced) {
        static const ViewEffectSettings parsed = ParseViewEffects(forced);
        return parsed;
    }
    return g_settings;
}

void SetCityOnScreen(bool city) { g_cityOnScreen = city; }

ViewEffectSettings ActiveViewEffectSettings() {
    ViewEffectSettings s = CurrentViewEffectSettings();
    if (!g_cityOnScreen) s.antiAliasing = false;
    return s;
}

int CurrentAntiAliasing() {
    if (!g_cityOnScreen) return 1;
    static const char* const forced = std::getenv("SC4_MSAA");
    if (forced && *forced) return ValidSamples(std::atoi(forced));
    return CurrentViewEffectSettings().antiAliasing ? 4 : 1;
}

ViewEffectSettings ParseViewEffects(const std::string& text) {
    ViewEffectSettings s;
    std::stringstream in(text);
    std::string word;
    while (std::getline(in, word, ',')) {
        while (!word.empty() && word.front() == ' ') word.erase(word.begin());
        while (!word.empty() && (word.back() == ' ' || word.back() == '\r')) word.pop_back();
        if (word == "ao") s.ambientOcclusion = true;
        else if (word == "sharpen") s.sharpen = true;
        else if (word == "grade") s.colorGrade = true;
        else if (word == "bloom") s.bloom = true;
        else if (word == "aa") s.antiAliasing = true;
        else if (word == "test") s.test = true;
        else if (word == "depth") s.depth = true;
    }
    return s;
}

std::string FormatViewEffects(const ViewEffectSettings& s) {
    std::string out;
    const auto add = [&](bool on, const char* name) {
        if (!on) return;
        if (!out.empty()) out += ',';
        out += name;
    };
    add(s.ambientOcclusion, "ao");
    add(s.sharpen, "sharpen");
    add(s.colorGrade, "grade");
    add(s.bloom, "bloom");
    add(s.antiAliasing, "aa");
    return out;
}

ViewEffectParams MakeViewEffectParams(const ViewEffectSettings& s, std::uint32_t frameWidth, std::uint32_t frameHeight,
                                      const float* m, float pixelScale) {
    ViewEffectParams p{};
    const int flags = (s.ambientOcclusion ? kFxAO : 0) | (s.sharpen ? kFxSharpen : 0) | (s.colorGrade ? kFxGrade : 0) |
                      (s.bloom ? kFxBloom : 0) | (s.test ? kFxTest : 0) | (s.depth ? kFxDepth : 0) | (s.antiAliasing ? kFxSmooth : 0);
    p.p0[0] = 1.0f / float(frameWidth ? frameWidth : 1);
    p.p0[1] = 1.0f / float(frameHeight ? frameHeight : 1);
    p.p0[2] = float(flags);
    p.p0[3] = float(frameWidth);
    static bool told = false;
    if (m && !told && std::getenv("SC4_DEBUG")) {
        told = true;
        std::fprintf(stderr, "view effects: projection %g %g %g %g / %g %g %g %g / %g %g %g %g / %g %g %g %g, frame %ux%u\n", m[0], m[1], m[2], m[3], m[4], m[5],
                     m[6], m[7], m[8], m[9], m[10], m[11], m[12], m[13], m[14], m[15], frameWidth, frameHeight);
    }
    if (m) {   // cS3DCamera::ProjectionMatrix is row-major: the z row is m[8..11], the w row m[12..15]
        p.p1[0] = m[10];
        p.p1[1] = m[11];
        p.p1[2] = m[14];
        p.p1[3] = m[15];
        p.p2[0] = m[0];
        // shadows are drawn over the ground with a depth offset of 3 (NativeShadowOverlay.cpp), which SC4DrawContext doubles, in steps
        // of 1/65536 (cS3DCamera); a tenth more for rounding
        if (m[10] != 0.0f) p.p3[2] = 6.6f / 65536.0f / std::fabs(m[10]);
    }
    p.p2[1] = 9.0f * pixelScale;    // ambient occlusion radius: the same part of the city at every UI scale
    p.p2[2] = 0.7f;                 // its strength
    p.p2[3] = 0.6f;                 // sharpness (0..1)
    p.p3[0] = 1.0f;                 // color grade strength
    p.p3[1] = 0.7f;                 // bloom strength
    return p;
}

BloomParams MakeBloomParams(std::uint32_t sw, std::uint32_t sh, std::uint32_t tw, std::uint32_t th, float dx, float dy) {
    BloomParams p{};
    p.b0[0] = 1.0f / float(sw ? sw : 1);
    p.b0[1] = 1.0f / float(sh ? sh : 1);
    p.b0[2] = 1.0f / float(tw ? tw : 1);
    p.b0[3] = 1.0f / float(th ? th : 1);
    p.b1[0] = dx;
    p.b1[1] = dy;
    p.b1[2] = 0.5f;    // threshold: the brightest parts only (sunlit roofs, pale paving, water highlights)
    p.b1[3] = 0.2f;    // knee
    return p;
}

}  // namespace gd
