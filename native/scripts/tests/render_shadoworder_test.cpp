// What the shadow pass (render/scene/GroundArrays.h) draws of the overlay manager's shadows, against Windows 1.1.641: the cells, and
// which of two overlapping shadows wins (the depth test is "less": the first one drawn).
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "render/scene/GroundArrays.h"
#include "sc4/OverlayManager.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Texture final : IOverlayTexture {
    int number;
    explicit Texture(int n) : number(n) {}
    void AddRef() override {}
    void Release() override {}
    int GlTextureId() const override { return number; }
};

// One manager as the model shadows' layer.
struct Source {
    cSTEOverlayManager& manager;
    std::uint32_t Slots(int layer) const { return layer == scene::kShadowLayer ? static_cast<std::uint32_t>(manager.Overlays().size()) : 0; }
    const cOverlay* Overlay(int, std::uint32_t slot) const {
        const cOverlay& overlay = manager.Overlays()[slot];
        return overlay.freeLink == -1 ? &overlay : nullptr;
    }
    int TextureId(const cOverlay& overlay) const { return overlay.texture->GlTextureId(); }
    float Height(int, int) const { return 0.0f; }
    bool Flipped(int, int) const { return false; }
    float Falloff(const cS3DVector2&) const { return 1.0f; }
};

std::uint32_t Add(cSTEOverlayManager& manager, Texture& texture, const cRZRect& rect) {
    return manager.AddOverlay(&texture, rect, cS3DMatrix4{}, kOverlayFlagShadow);
}

scene::ShadowArrays Build(cSTEOverlayManager& manager, int cells) {
    scene::ShadowView view;
    view.strength = 0.5f;
    view.maxX = view.maxZ = cells;
    Source source{manager};
    scene::ShadowArrays arrays;
    scene::BuildShadows(view, source, arrays);
    return arrays;
}

std::size_t Vertices(const scene::ShadowArrays& arrays) {
    std::size_t n = 0;
    for (const auto& [look, triangles] : arrays.batches) n += triangles.size();
    return n;
}

// Every shadow covers one more row and column than its rectangle's width and height (0x00737828 -> 0x00735720); an empty one none.
void Cells() {
    Texture texture(5);   // before the manager, which lets it go when it dies
    cSTEOverlayManager manager;
    Add(manager, texture, {1, 1, 3, 3});
    Add(manager, texture, {0, 0, 0, 0});
    const scene::ShadowArrays arrays = Build(manager, 8);
    CHECK(Vertices(arrays) == 3 * 3 * 6);
    float right = 0.0f, bottom = 0.0f;
    for (const auto& [look, triangles] : arrays.batches)
        for (const scene::GroundVertex& v : triangles) right = std::max(right, v.x), bottom = std::max(bottom, v.z);
    CHECK(right == 4 * 16.0f && bottom == 4 * 16.0f);
}

// The texture drawn first in the cell: the first batch with a triangle there.
int Winner(const scene::ShadowArrays& arrays, int x, int z) {
    for (const auto& [look, triangles] : arrays.batches)
        for (std::size_t n = 0; n < triangles.size(); n += 6)
            if (triangles[n].x == x * 16.0f && triangles[n].z == z * 16.0f) return look.texture;
    return 0;
}

// The original goes over the cells row by row, then column by column, each cell's overlays the newest first, and draws each where it
// meets it first. Numbers of the textures say nothing.
void Order() {
    Texture three(3), five(5), seven(7), nine(9);
    cSTEOverlayManager manager, land;
    Add(manager, three, {1, 1, 3, 3});              // older, same place as the next
    Add(manager, five, {1, 1, 3, 3});               // newer: wins
    CHECK(Winner(Build(manager, 16), 2, 2) == 5);
    Add(manager, nine, {0, 3, 2, 5});               // begins lower: loses though newer
    CHECK(Winner(Build(manager, 16), 1, 3) == 5);
    Add(manager, seven, {3, 0, 5, 2});              // begins higher: wins though further right
    CHECK(Winner(Build(manager, 16), 3, 1) == 7);
    CHECK(Winner(Build(manager, 16), 0, 4) == 9);

    // A chain: 3 over 5 over 7, and 3 again where 3 meets only 3. Every cell keeps the winner of the order, with batches merged.
    cSTEOverlayManager chain;
    Add(chain, three, {0, 0, 2, 2});
    Add(chain, five, {2, 0, 4, 2});
    Add(chain, seven, {4, 0, 6, 2});
    Add(chain, three, {8, 8, 9, 9});
    const scene::ShadowArrays arrays = Build(chain, 16);
    CHECK(Winner(arrays, 2, 0) == 3 && Winner(arrays, 4, 0) == 5 && Winner(arrays, 8, 8) == 3);
    CHECK(arrays.batches.size() == 3);   // the lone one joins the first of its texture

    // A newer shadow of the texture that lies there stays in its batch, behind the older one of the same rectangle only by order.
    cSTEOverlayManager same;
    Add(same, five, {1, 1, 3, 3});
    Add(same, five, {1, 1, 3, 3});
    CHECK(Build(same, 16).batches.size() == 1);
}

// One manager for the model shadows and the land's decals in the original: the port's two count their adds together. The water
// manager's are drawn after them.
struct Layers {
    cSTEOverlayManager &model, &land, &water;
    cSTEOverlayManager& Of(int layer) const { return layer == scene::kShadowLayer ? model : layer == scene::kLandLayer ? land : water; }
    std::uint32_t Slots(int layer) const { return static_cast<std::uint32_t>(Of(layer).Overlays().size()); }
    const cOverlay* Overlay(int layer, std::uint32_t slot) const { return &Of(layer).Overlays()[slot]; }
    int TextureId(const cOverlay& overlay) const { return overlay.texture->GlTextureId(); }
    float Height(int, int) const { return 0.0f; }
    bool Flipped(int, int) const { return false; }
    float Falloff(const cS3DVector2&) const { return 1.0f; }
};
void Managers() {
    Texture three(3), five(5), seven(7);
    for (int landFirst = 0; landFirst < 2; ++landFirst) {
        cSTEOverlayManager model, land, water;
        Add(water, seven, {0, 0, 3, 3});   // higher and older, and still after the land's
        Add(landFirst ? land : model, three, {1, 1, 3, 3});
        Add(landFirst ? model : land, five, {1, 1, 3, 3});
        scene::ShadowView view;
        view.strength = 0.5f;
        view.maxX = view.maxZ = 8;
        Layers source{model, land, water};
        scene::ShadowArrays arrays;
        scene::BuildShadows(view, source, arrays);
        CHECK(Winner(arrays, 2, 2) == 5 && Winner(arrays, 0, 0) == 7);
    }
}

// 100,000 live shadows, about 1,000 of them in view: the time of a rebuild and its batches, for the report.
void Cost() {
    std::vector<Texture> textures;
    for (int n = 0; n < 20; ++n) textures.emplace_back(n + 1);
    cSTEOverlayManager manager;
    std::uint32_t seed = 12345;
    const auto random = [&](int below) { return static_cast<int>((seed = seed * 1103515245u + 12345u) >> 8) % below; };
    for (int n = 0; n < 100000; ++n) {
        const int x = random(1000), z = random(1000);
        Add(manager, textures[static_cast<std::size_t>(random(20))], {x, z, x + 2, z + 2});
    }
    static std::int32_t colStart[1024], colEnd[1024];
    for (int z = 0; z < 1024; ++z) colStart[z] = 450, colEnd[z] = 550;
    scene::ShadowView view;
    view.strength = 0.5f;
    view.maxX = view.maxZ = 1024;
    view.rows = {true, 450, 550, colStart, colEnd};
    double best = 1e9;
    std::size_t batches = 0, vertices = 0;
    for (int run = 0; run < 15; ++run) {
        Source source{manager};
        scene::ShadowArrays arrays;
        const auto from = std::chrono::steady_clock::now();
        scene::BuildShadows(view, source, arrays);
        best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count());
        batches = arrays.batches.size();
        vertices = Vertices(arrays);
    }
    std::printf("cost: %.3f ms, %zu vertices in %zu batches\n", best, vertices, batches);
}

}  // namespace

int main() {
    Cells();
    Order();
    Managers();
    Cost();
    if (!failures) std::printf("shadow order: all checks passed\n");
    return failures ? 1 : 0;
}
