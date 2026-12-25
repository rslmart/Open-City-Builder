// What a texture's driver number decides, once textures are released and their numbers given out again (render/scene/DrawOrder.h):
// the sort value of a ground texture's record that let its texture go. As the game runs, and with
// SC4_STABLEORDER, where nothing may depend on the numbers: that is how pictures of two runs are compared.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "render/scene/StaticDrawing.h"
#include "sc4/CellTextureModel.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d (%s): %s\n", __LINE__, g_mode, #c); ++failures; } } while (0)

namespace {
const char* g_mode = "by number";
constexpr std::uint8_t kGrass = 1, kStone = 2, kSand = 3;   // contents

void Load(std::uint32_t number, std::uint8_t content) {   // a texture of this content got the number
    const std::vector<std::uint8_t> pixels(64, content);
    scene::NumberByContent(number, pixels.data(), pixels.size());
}
std::uint32_t Key(std::uint32_t sortValue) {
    const float projection[4] = {0.001f, 0.001f, 0.001f, 0.5f};
    return scene::DepthKey({{16.0f, 0.0f, 16.0f}, {32.0f, 4.0f, 32.0f}}, projection, sortValue);
}

struct Host final : sc4::ICellTextureModelHost {
    std::uint32_t number = 0;
    sc4::CellTextureBinding binding{&number, 1, false};
    bool LockedLotAltitude(int, int, float&) override { return false; }
    void CellCornerAltitudes(int, int, float out[4]) override { out[0] = out[1] = out[2] = out[3] = 0.0f; }
    void DrawTerrainQuad(SC4DrawContext&, int, int, const float[8], float, bool) override {}
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t) override { return &binding; }
};

void Checks(bool byContent) {
    constexpr std::uint32_t kId = 0x25010000;
    {   // the drawing's record forgets the texture of another zoom, whose number then goes to another one
        Load(5, kGrass);
        const std::uint32_t own = Key(5);
        scene::StaticDrawing drawing;
        drawing.link.BeginEpoch(1);
        auto* cells = new scene::StaticCells;
        scene::GroundCell cell;
        cell.present = true;
        cell.specification[0] = kId;
        cell.zoom = 4;
        cell.texture = cell.sortValue = 5;
        cells->cells.emplace_back(0, cell);
        drawing.link.Remove(drawing.link.Insert(cells, 1));
        drawing.link.Publish();
        CHECK(drawing.Acquire());
        drawing.Finish();
        std::size_t at = 0;
        CHECK(drawing.KeepZoom(4, at, [] { return true; }) && drawing.Cell(0)->sortValue == 5);
        CHECK(drawing.KeepZoom(2, at, [] { return true; }) && !drawing.Names(5));
        Load(5, kSand);
        CHECK(Key(5) != own || !byContent);
        CHECK(Key(drawing.Cell(0)->sortValue) == (byContent ? own : Key(kId)));
        drawing.Drop();
        drawing.link.FreeReturned([](scene::StaticResource* r) { delete static_cast<scene::StaticCells*>(r); });
    }
    {   // the city's model, whose texture its record took: a view that shows it anew asks for a record again (cStaticScene::Anew)
        Host host;
        sc4::SetCellTextureModelHost(&host);
        host.number = 21;
        Load(21, kGrass);
        const std::uint32_t own = Key(21);
        sc4::LotBaseTextureSpecification spec;
        spec.textureId = kId;
        sc4::cSC4CellTextureModel model;
        model.Init(spec);
        model.UpdateTextures(1, spec);
        std::uint32_t told = 0;
        scene::GroundCell cell;
        CHECK(model.ReadRecord(false, told, false, cell) && cell.texture == 21 && cell.sortValue == 21 && host.binding.uses == 0);
        Load(21, kSand);
        scene::GroundCell again;
        CHECK(model.ReadRecord(false, told, false, again) && again.texture == 0);
        CHECK(Key(again.sortValue) == (byContent ? own : Key(kId)));
        // It left the static view with the number it was drawn with, and came back.
        model.DrawnFromRecord(cell);
        std::uint32_t sort = 0;
        model.GetSortValue(sort);
        CHECK(sort == 21);
        CHECK(model.ReadRecord(false, told, false, again) && again.texture == 0 && again.sortValue != 21);
        sc4::SetCellTextureModelHost(nullptr);
    }
}
}  // namespace

int Again(char** argv, const char* on) {   // the modes are read from the environment at the start
    unsetenv("SC4_STABLEORDER");
    setenv(on, "1", 1);
    execv(argv[0], argv);
    std::perror("execv");
    return 1;
}

int main(int, char** argv) {
    if (std::getenv("SC4_SCENECHECK")) {   // freed numbers are not given out again, and the lists are compared with the original walk's
        g_mode = "scene check";
        CHECK(scene::SortValueWithout(5, 0x25010000) == 5);
        std::printf("%s\n", failures ? "FAILED" : "texture order: all checks passed");
        return failures ? 1 : 0;
    }
    const bool byContent = scene::contentNumbers != nullptr;
    if (byContent) g_mode = "by content";
    Checks(byContent);
    if (failures) return std::printf("FAILED\n"), 1;
    return Again(argv, byContent ? "SC4_SCENECHECK" : "SC4_STABLEORDER");
}
