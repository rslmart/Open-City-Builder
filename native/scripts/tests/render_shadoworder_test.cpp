// What the shadow pass (render/scene/GroundArrays.h) draws of the overlay manager's shadows, against Windows 1.1.641: the cells.
#include <cstdio>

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

}  // namespace

int main() {
    Cells();
    if (!failures) std::printf("shadow order: all checks passed\n");
    return failures ? 1 : 0;
}
