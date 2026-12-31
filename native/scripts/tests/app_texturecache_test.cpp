// The driver textures of the models, the networks and the lots (app/TextureCache.h): one goes when its last user is gone, one in use
// stays, and it is made anew when it is asked for again. The lot cells are the real ones (sc4/CellTextureModel.h).
#include <cstdint>
#include <cstdio>
#include <set>
#include <vector>

#include "app/TextureCache.h"
#include "render/gd/GDriverBase.h"
#include "sc4/DrawContext.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Driver final : gd::cGDriverBase {
    std::set<std::uint32_t> live;
    std::uint32_t last = 0;
    std::uint32_t Make() { live.insert(++last); return last; }
    void DeleteTextures(int count, const std::uint32_t* ids) override {
        for (int i = 0; i < count; ++i) CHECK(live.erase(ids[i]) == 1);   // once each
    }
    void SetTexture(std::uint32_t id, std::uint32_t) override { CHECK(id == 0 || live.count(id) == 1); }   // never a deleted one
};

using Textures = native::TextureCache<std::uint32_t, native::TextureBinding>;
using LotTextures = native::TextureCache<std::uint32_t, native::LotTexture>;

native::TextureBinding& Ask(Textures& textures, Driver& driver, std::uint32_t key) {
    return textures.Get(key, [&](native::TextureBinding& slot) { slot.id = driver.Make(); });
}

struct Cells final : sc4::ICellTextureModelHost {
    Driver& driver;
    LotTextures textures;
    explicit Cells(Driver& d) : driver(d) { sc4::SetCellTextureModelHost(this); }
    ~Cells() override { sc4::SetCellTextureModelHost(nullptr); }
    bool LockedLotAltitude(int, int, float&) override { return false; }
    void CellCornerAltitudes(int, int, float out[4]) override { out[0] = out[1] = out[2] = out[3] = 0.0f; }
    void DrawTerrainQuad(SC4DrawContext&, int, int, const float[8], float, bool) override {}
    const sc4::CellTextureBinding* TextureBinding(std::uint32_t instance) override {
        return &textures.Get(instance, [&](native::LotTexture& slot) {
            slot.ids = {driver.Make(), driver.Make()};
            slot.binding.frames = slot.ids.data();
            slot.binding.frameCount = 2;
        }).binding;
    }
};

void Draw(sc4::cSC4CellTextureModel& cell, Driver& driver, int zoom) {
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();
    context.SetZoomAndRotation(zoom, 0);
    cell.Draw(&context, false);
}

}  // namespace

int main() {
    {   // a model's texture and its lit twin: with the last holder; in play one pass later than the first that finds it unused
        Driver driver;
        Textures textures;
        native::TextureBinding& wall = Ask(textures, driver, 1);
        wall.holders = 2;
        wall.lit = &Ask(textures, driver, 1 + 0x8000);
        ++wall.lit->holders;
        for (int pass = 0; pass < 3; ++pass) textures.Release(driver, 4, false);
        textures.Release(driver, -1, true);   // still held when the city is closed: it stays
        CHECK((driver.live == std::set<std::uint32_t>{1, 2}));
        wall.holders = 0;
        textures.Release(driver, 4, false);
        CHECK(driver.live.size() == 2);
        textures.Release(driver, 4, false);   // the twin was held until now
        textures.Release(driver, 4, false);
        CHECK(driver.live.empty());
        CHECK(Ask(textures, driver, 1).id == 3);   // the second city's
        textures.Release(driver, -1, true);
        CHECK(driver.live.empty());
    }
    {   // a network's: the pieces keep nothing, so it stays while the view has the zoom; one whose number was given away stays
        Driver driver;
        Textures textures;
        Ask(textures, driver, 7).use.zoom = 3;
        Ask(textures, driver, 8).use.kept = true;
        for (int pass = 0; pass < 3; ++pass) textures.Release(driver, 3, false);
        textures.Release(driver, 4, false);
        CHECK(driver.live.size() == 2);
        textures.Release(driver, 4, false);
        CHECK((driver.live == std::set<std::uint32_t>{2}));
        textures.Release(driver, -1, true);
        CHECK((driver.live == std::set<std::uint32_t>{2}));
    }
    {   // a lot's, every frame of it: with the last cell that shows it
        Driver driver;
        Cells host(driver);
        sc4::LotBaseTextureSpecification spec;
        spec.textureId = 0x2500;
        spec.alpha = spec.combineMode = 0xff;
        auto* one = new sc4::cSC4CellTextureModel;
        auto* other = new sc4::cSC4CellTextureModel;
        for (auto* cell : {one, other}) {
            cell->AddRef();
            cell->Init(spec);
            Draw(*cell, driver, 4);
        }
        CHECK((driver.live == std::set<std::uint32_t>{1, 2}));
        Draw(*one, driver, 3);   // another zoom: its own texture; the other cell still has the first
        for (int pass = 0; pass < 3; ++pass) host.textures.Release(driver, 3, false);
        CHECK(driver.live.size() == 4);
        Draw(*other, driver, 4);
        Draw(*other, driver, 3);
        for (int pass = 0; pass < 2; ++pass) host.textures.Release(driver, 3, false);
        CHECK((driver.live == std::set<std::uint32_t>{3, 4}));
        one->Release();
        host.textures.Release(driver, -1, true);
        CHECK((driver.live == std::set<std::uint32_t>{3, 4}));
        other->Release();
        host.textures.Release(driver, -1, true);   // the city is closed
        CHECK(driver.live.empty());
        sc4::cSC4CellTextureModel next;   // the second city
        next.Init(spec);
        Draw(next, driver, 3);
        CHECK((driver.live == std::set<std::uint32_t>{5, 6}));
    }
    if (failures == 0) std::printf("app_texturecache: all checks passed\n");
    return failures ? 1 : 0;
}
