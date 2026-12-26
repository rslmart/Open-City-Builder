// The light of a network piece after a turn of the view: its mark (flag 0x8000 cleared) is answered by the next draw.
#include <cstdio>

#include "render/gd/GDriverBase.h"
#include "sc4/DrawContext.h"
#include "sc4/NetworkOccupantModel.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Sun final : INetworkOccupantLighting {
    std::uint8_t grey = 90;
    int asked = 0;
    void TerrainLighting(const float*, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { ++asked; r = g = b = grey; }
    void SurfaceLighting(const float*, const float*, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = grey; }
};

struct Host final : INetworkModelHost {
    Sun sun;
    std::uint32_t NetworkTexture(std::uint32_t) override { return 0; }
    INetworkOccupantLighting* Lighting() override { return &sun; }
};

}  // namespace

int main() {
    Host host;
    SetNetworkModelHost(&host);
    gd::cGDriverBase driver;
    SC4DrawContext context;
    context.SetDriver(&driver);
    context.Init();

    auto* piece = new cSC4NetworkOccupant();
    piece->AddRef();
    const float corners[4][3] = {{16, 1, 32}, {32, 2, 32}, {32, 3, 48}, {16, 4, 48}};
    CHECK(piece->Init(corners));
    auto* model = new cSC4NetworkOccupantModel(*piece);
    model->AddRef();

    piece->UpdateLighting(host.sun);   // as the model maker lights a piece when it makes its model

    model->Draw(&context, false);
    CHECK(piece->Corner(0).color[0] == 90 && piece->HasNetworkFlag(kNetworkFlagLightingDone));
    host.sun.grey = 200;   // the view turns: the light is another, and the network manager marks every piece
    piece->MarkLightingUpdateNeeded();
    model->Draw(&context, false);
    CHECK(piece->Corner(0).color[0] == 200);
    const int asked = host.sun.asked;
    model->Draw(&context, false);
    CHECK(host.sun.asked == asked);   // once

    model->Release();
    piece->Release();
    SetNetworkModelHost(nullptr);
    if (failures) return 1;
    std::printf("sc4_networkoccupantmodel: all checks passed\n");
    return 0;
}
