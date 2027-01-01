// What the shadow pass (render/scene/GroundArrays.h) draws of the overlay manager's shadows, against Windows 1.1.641: the cells, and
// the order of the batches, which decides which of two overlapping shadows wins (the depth test is "less": the first one drawn).
#include <cstdio>
#include <map>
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
    std::map<std::pair<int, int>, scene::MeshCell> cells = {};
    scene::MeshCell Mesh(int x, int z) const { const auto at = cells.find({x, z}); return at == cells.end() ? scene::MeshCell{} : at->second; }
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
    for (const scene::ShadowBatch& batch : arrays.batches) {
        CHECK(batch.first == n && batch.count != 0);
        n += batch.count;
    }
    CHECK(n == arrays.vertices.size());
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
    for (const scene::GroundVertex& v : arrays.vertices) right = std::max(right, v.x), bottom = std::max(bottom, v.z);
    CHECK(right == 4 * 16.0f && bottom == 4 * 16.0f);
}

std::vector<std::uint64_t> Resources(const scene::ShadowArrays& arrays) {   // as they are drawn
    std::vector<std::uint64_t> out;
    for (const scene::ShadowBatch& batch : arrays.batches) out.push_back(batch.look.resource);
    return out;
}
using Ids = std::vector<std::uint64_t>;

// The original's order (Windows 0x00738390): the cells row by row, a cell's newest first. The first one drawn wins.
void Order() {
    Texture a(9, 100), b(5, 200);
    cSTEOverlayManager manager;
    Add(manager, a, {1, 1, 3, 3});
    Add(manager, b, {1, 1, 3, 3});
    CHECK((Resources(Build(manager, 16)) == Ids{200, 100}));   // of one cell the newest
    Add(manager, a, {2, 0, 4, 1});
    CHECK((Resources(Build(manager, 16)) == Ids{100, 200, 100}));   // the row above comes first, whatever its age; no draw is joined over another shadow
    Add(manager, b, {8, 8, 9, 9});
    const scene::ShadowArrays arrays = Build(manager, 16);
    CHECK((Resources(arrays) == Ids{100, 200, 100}));   // it overlaps nothing and joins the last draw of its texture
    CHECK(arrays.batches[1].count == (9 + 4) * 6);
    scene::ShadowView part;   // a view that begins below the first rows leaves the order as it was
    std::vector<std::int32_t> starts(16, 0), ends(16, 16);
    part.strength = 0.5f;
    part.maxX = part.maxZ = 16;
    part.rows = {true, 1, 16, starts.data(), ends.data()};
    Source source{manager};
    scene::ShadowArrays below;
    scene::BuildShadows(part, source, below);
    CHECK((Resources(below) == Ids{100, 200, 100}));
    part.joined = true;   // the switch of the lab: one draw for each look
    scene::ShadowArrays joined;
    scene::BuildShadows(part, source, joined);
    CHECK(joined.batches.size() == 2 && Vertices(joined) == Vertices(below));
}

// On a raised lot's cell the shadow lies on the lot, and where the ground is hidden there is none.
void Raised() {
    Texture texture(5, 1);
    cSTEOverlayManager manager;
    Add(manager, texture, {1, 1, 2, 2});
    scene::ShadowView view;
    view.strength = 0.5f;
    view.maxX = view.maxZ = 8;
    Source source{manager};
    source.cells[{1, 1}] = {true, true, true, 30.0f};
    source.cells[{2, 2}] = {false, false, true, 0.0f};
    scene::ShadowArrays arrays;
    scene::BuildShadows(view, source, arrays);
    int high = 0;
    for (const scene::GroundVertex& v : arrays.vertices) high += v.y == 30.0f;
    CHECK(high == 6 && arrays.vertices.size() == 3 * 6 + 3);
}

}  // namespace

int main() {
    Cells();
    Order();
    Raised();
    if (!failures) std::printf("shadow order: all checks passed\n");
    return failures ? 1 : 0;
}
