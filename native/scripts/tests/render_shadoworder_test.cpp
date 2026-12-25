// What the shadow pass (render/scene/GroundArrays.h) draws of the overlay manager's shadows, against Windows 1.1.641: the cells, and
// and, the port's own, the order of the batches, which decides which of two overlapping shadows wins (the depth test is "less": the
// first one drawn) and how many draws there are.
#include <cstdio>
#include <vector>

#include "render/scene/GroundArrays.h"
#include "sc4/OverlayManager.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Texture final : IOverlayTexture {
    int number;
    std::uint64_t resource;
    Texture(int n, std::uint64_t r) : number(n), resource(r) {}
    void AddRef() override {}
    void Release() override {}
    int GlTextureId() const override { return number; }
    std::uint64_t ResourceId() const override { return resource; }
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
    std::uint64_t ResourceId(const cOverlay& overlay) const { return overlay.texture->ResourceId(); }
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
    Texture texture(5, 1);   // before the manager, which lets it go when it dies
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

std::vector<std::uint64_t> Resources(const scene::ShadowArrays& arrays) {   // as they are drawn
    std::vector<std::uint64_t> out;
    for (const auto& [look, triangles] : arrays.batches) out.push_back(look.resource);
    return out;
}

// The batches go by their textures' resource ids: the driver's numbers, which differ from run to run, and the order of the adds
// say nothing.
void Order() {
    for (int run = 0; run < 2; ++run) {
        Texture a(run ? 9 : 5, 100), b(run ? 5 : 9, 200);
        cSTEOverlayManager manager;
        Add(manager, run ? a : b, {1, 1, 3, 3});
        Add(manager, run ? b : a, {1, 1, 3, 3});
        CHECK((Resources(Build(manager, 16)) == std::vector<std::uint64_t>{100, 200}));
    }
}

// A dense field of lots, a shadow on each that lies over its neighbours', 32 textures: one draw for each texture.
void Field() {
    std::vector<Texture> textures;
    for (int n = 0; n < 32; ++n) textures.emplace_back(n + 1, 1000 - n);
    cSTEOverlayManager manager;
    for (int z = 0; z < 50; ++z)
        for (int x = 0; x < 50; ++x) Add(manager, textures[static_cast<std::size_t>((x * 7 + z * 13) % 32)], {x, z, x + 1, z + 1});
    const scene::ShadowArrays arrays = Build(manager, 64);
    CHECK(arrays.batches.size() == 32 && Vertices(arrays) == 50 * 50 * 4 * 6);
}

}  // namespace

int main() {
    Cells();
    Order();
    Field();
    if (!failures) std::printf("shadow order: all checks passed\n");
    return failures ? 1 : 0;
}
