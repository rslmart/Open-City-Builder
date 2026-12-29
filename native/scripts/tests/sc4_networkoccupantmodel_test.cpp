// The kept draws of a network piece (sc4/NetworkOccupantModel.h) and of a model with arrays of its own, as the pre-built pieces'
// (app/NativePreBuiltModel.cpp): the calls played from a tape are the live draw's, and every input moves the state.
#include <cstdio>
#include <map>

#include "kept_draw.h"
#include "sc4/NetworkOccupantModel.h"
#include "sc4/ViewUtilities.h"

using namespace sc4;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {

struct Host final : INetworkModelHost {
    std::map<std::uint32_t, std::uint32_t> textures;
    bool shown = false;
    float level = 0.0f;
    std::uint32_t NetworkTexture(std::uint32_t instance) override { const auto it = textures.find(instance); return it == textures.end() ? 0 : it->second; }
    std::uint32_t lane = 0, laneOf = 0, laneOnly = 0;   // the picture with a turning lane, what it was asked for, the only one there is (0: all)
    unsigned closes = 0;
    std::uint32_t TurningLaneTexture(std::uint32_t instance, unsigned sides) override { laneOf = instance, closes = sides; return laneOnly && laneOnly != instance ? 0 : lane; }
    bool WaterShown() override { return shown; }
    float WaterLevel(float, float) override { return level; }
    INetworkOccupantLighting* lighting = nullptr;
    INetworkOccupantLighting* Lighting() override { return lighting; }
};

struct PieceHost final : INetworkOccupantHost {
    void PostMessage(std::uint32_t, cISC4Occupant*, std::uint32_t) override {}
    void RegisterWithNetworkManager(cISC4Occupant*) override {}
    bool IntersectionPieceId(std::uint32_t) override { return false; }
    void ReadPersistRef(cIGZIStream&, std::uint32_t, cIGZUnknown*&) override {}
    void WritePersistRef(cIGZOStream&, cIGZUnknown*) override {}
    bool circles = false;
    bool TrafficCircles() override { return circles; }
    bool variants = false;
    bool RoadVariants() override { return variants; }
};

struct Lighting final : INetworkOccupantLighting {
    std::uint8_t grey = 90;
    void TerrainLighting(const float*, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = grey; }
    void SurfaceLighting(const float*, const float*, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override { r = g = b = grey; }
};

// A light that turns with the view: ground above 1 m is as a slope, the ground at 1 m is as bright from every side.
struct ViewLighting final : INetworkOccupantLighting {
    int view = 0, asked = 0;
    std::uint32_t turns = 1;
    std::uint32_t Turns() override { return turns; }
    void Turn(int to) { view = to, ++turns; }
    void TerrainLighting(const float* at, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        ++asked;
        r = g = b = static_cast<std::uint8_t>(at[1] > 1.0f ? 100 + 10 * view + static_cast<int>(at[1]) : 90);
    }
    void SurfaceLighting(const float*, const float*, std::uint8_t& r, std::uint8_t& g, std::uint8_t& b) override {
        r = g = b = static_cast<std::uint8_t>(200 + view);
    }
};

struct InstanceHost final : s3d::IModelInstanceHost {
    void RenderModelInstance(SC4DrawContext* context, s3d::cIS3DModelInstance* instance, s3d::cS3DMeshAndMaterial* meshes, const s3d::SC4DrawAttributes* attributes,
                             bool highlight) override { context->RenderModelInstance(instance, meshes, attributes, highlight); }
    bool ModelPick(cSC4PickContext*, s3d::cIS3DModelInstance*, s3d::cS3DMeshAndMaterial*) override { return false; }
    void TransformBoundingBox(const cS3DTransform& transform, cS3DBoundingBox& box) override { SC4ViewUtilities::TransformBoundingBox(transform, box); }
};

struct OwnModel final : s3d::cS3DModelInstance, IKeptDraw {
    SC4TileCorner vertices[3] = {{0, 0, 0, {9, 9, 9, 255}, 0, 0}, {4, 0, 0, {8, 8, 8, 255}, 1, 0}, {0, 5, 0, {7, 7, 7, 255}, 0, 1}};
    SC4MeshVertexGroup group;
    std::uint16_t indices[3] = {2, 1, 0};
    const std::uint16_t* index = indices;
    SC4MeshDrawRecord draw{};
    SC4MeshDrawList draws;
    std::uint32_t texture = 77;
    const void* binding = &texture;
    OwnModel() {
        group.format = 10;
        group.count = 3;
        group.data = vertices;
        draw.count = 3;
        draws.begin = &draw;
        draws.end = &draw + 1;
        SC4Mesh mesh;
        mesh.vertices = &group;
        mesh.indexGroup = &index;
        mesh.draws = &draws;
        Meshes().resize(1);
        Materials().resize(1);
        std::memcpy(Meshes()[0].data(), &mesh, sizeof mesh);
        s3d::cS3DMaterial material;
        material.flags = 0x20 | 0x100 | 0x2;
        material.layerCount = 1;
        material.layers[0].texture = reinterpret_cast<std::uint64_t>(&binding);
        std::memcpy(Materials()[0].data(), &material, sizeof material);
    }
    bool AddDrawState(const SC4DrawContext& context, DrawState& state) override {
        state.AddRecords(*this, this, context);
        return true;
    }
};

}  // namespace

int main() {
    PieceHost pieceHost;
    SetNetworkOccupantHost(&pieceHost);
    Host host;
    host.textures = {{0x101, 11}, {0x111, 12}, {0x201, 13}, {0x301, 14}, {0xbe35eb1, 15}, {0x102, 21}, {0x202, 23}, {0x302, 24}, {0xbe35eb2, 25}};
    SetNetworkModelHost(&host);
    int zoom = 1;
    SC4DrawContext context;
    const auto view = [&](int z) { zoom = z; context.SetZoomAndRotation(z, 0); };
    view(1);

    auto* piece = new cSC4NetworkOccupant();
    piece->AddRef();
    const float corners[4][3] = {{16, 1, 32}, {32, 2, 32}, {32, 3, 48}, {16, 4, 48}};
    CHECK(piece->Init(corners));
    auto* model = new cSC4NetworkOccupantModel(*piece);
    model->AddRef();
    sc4test::OneModel shown(*model);
    piece->SetPlaceableObject(&shown);
    // Moves the state, and what is drawn then is what is kept then.
    const auto keeps = [&] {
        const std::string live = sc4test::Calls(*model, zoom, false);
        return !live.empty() && live == sc4test::Calls(*model, zoom, true);
    };
    const auto moves = [&](auto&& change) { return sc4test::Moves(*model, context, change) && keeps(); };
    const auto tells = [&](auto&& change) { return sc4test::Tells(*model, *model, context, change) && keeps(); };
    CHECK(tells([&] { piece->SetQuadDraw(0x100, 0x81); }));
    CHECK(tells([&] { piece->SetVariation(1); }));
    CHECK(tells([&] { piece->SetUnderTexture(0x200); }));
    CHECK(tells([&] { piece->SetVertexHeights((float[]){5.0f, 6.0f, 7.0f, 8.0f}); }));
    CHECK(tells([&] { piece->SetNetworkFlag(0x1000000); }));   // the other diagonal
    CHECK(tells([&] { piece->ClearNetworkFlag(kNetworkFlagQuadDrawB); }));
    CHECK(tells([&] { piece->SetNetworkFlag(0x80000); }));   // no edges that blend
    Lighting lighting;
    CHECK(tells([&] { piece->UpdateLighting(lighting); }));
    CHECK(moves([&] { view(2); }));
    CHECK(moves([&] { host.textures[0x102] = 31; }));
    CHECK(!moves([&] { piece->SetUsable(true); }));   // nothing its draw reads

    // a traffic circle (mod "realistic"): the dome is drawn over a marked piece that can be one, with the mod on
    piece->SetNetworkFlag(1);
    piece->SetEdgeTypesFlag(0, 0x02020202);
    pieceHost.circles = true;
    const std::string flat = sc4test::Calls(*model, zoom, false);
    CHECK(tells([&] { piece->SetTrafficCircleMark(true); }) && sc4test::Calls(*model, zoom, false).size() > flat.size());
    CHECK(tells([&] { piece->SetNetworkFlag(kNetworkFlagImmovable); }) && sc4test::Calls(*model, zoom, false) == flat);   // a fixed piece is none
    CHECK(tells([&] { piece->ClearNetworkFlag(kNetworkFlagImmovable); }));
    CHECK(moves([&] { pieceHost.circles = false; }) && sc4test::Calls(*model, zoom, false) == flat);   // the mod off
    pieceHost.circles = true;
    CHECK(tells([&] { piece->SetTrafficCircleMark(false); }) && sc4test::Calls(*model, zoom, false) == flat);
    // a road with a turning lane (mod "roadstyles"): its picture in place of the piece's, the closed sides turned as the picture is
    const std::uint32_t id = piece->PieceId();
    const std::uint8_t turned = piece->GetRotationAndFlip();
    piece->ClearNetworkFlag(0x80000);   // no tunnel
    pieceHost.variants = true;
    host.lane = 41;
    piece->SetQuadDraw(id, turned);
    const std::string ordinary = sc4test::Calls(*model, zoom, false);
    CHECK(tells([&] { piece->SetRoadVariantMark(0x10 | kRoadVariantTurningLane); }) && sc4test::Calls(*model, zoom, false) != ordinary);
    CHECK(host.laneOf == id + 0x10u * piece->GetVariation() + static_cast<std::uint32_t>(zoom));
    CHECK(piece->GetVariation() != 0);
    const std::string painted = sc4test::Calls(*model, zoom, false);
    host.laneOnly = id + static_cast<std::uint32_t>(zoom);   // beside most zones: a variation without a picture of its own
    CHECK(sc4test::Calls(*model, zoom, false) == painted && host.laneOf == host.laneOnly);
    host.laneOnly = 0;
    const auto closes = [&](std::uint8_t rotation, int side) {   // in the picture: 1 left, 2 top, 4 right, 8 bottom
        piece->SetRoadVariantMark(static_cast<std::uint8_t>(0x10 << side | kRoadVariantTurningLane));
        piece->SetQuadDraw(id, rotation);
        sc4test::Calls(*model, zoom, false);
        return host.closes;
    };
    CHECK(closes(0, 0) == 1 && closes(0, 1) == 2 && closes(0, 2) == 4 && closes(0, 3) == 8);
    CHECK(closes(2, 0) == 4 && closes(2, 1) == 8 && closes(0x80, 0) == 4 && closes(0x80, 1) == 2);
    CHECK(closes(1, 0) == closes(3, 2) && closes(1, 0) != closes(1, 2) && (closes(1, 0) & 10));   // a quarter turn: top or bottom
    piece->SetQuadDraw(id, turned);
    CHECK(moves([&] { host.lane = 0; }) && sc4test::Calls(*model, zoom, false) == ordinary);   // no such picture: a crossing
    host.lane = 41;
    CHECK(moves([&] { pieceHost.variants = false; }) && sc4test::Calls(*model, zoom, false) == ordinary);   // the mod off
    pieceHost.variants = true;
    piece->SetNetworkFlag(2);   // rails cross it
    CHECK(sc4test::Calls(*model, zoom, false) == ordinary);
    piece->ClearNetworkFlag(2);
    piece->SetRoadVariantMark(0);
    piece->SetNetworkFlag(0x80000);
    piece->ClearNetworkFlag(1);
    piece->SetEdgeTypesFlag(0, 0);

    // a one-way road: the arrow over it, and the second pass of a highlighted piece
    piece->SetEdgeTypesFlag(10, 0x20002);
    CHECK(tells([&] { piece->SetOneWayDirections(0x11); }));
    CHECK(tells([&] { piece->SetOneWayDirections(0x22); }));
    CHECK(!moves([] {}));   // the arrow's draw puts the piece's coordinates back
    piece->SetHighlight(1, false);
    const std::string arrow = sc4test::Calls(*model, zoom, false), highlighted = sc4test::Calls(*model, zoom, false, true);
    CHECK(!moves([] {}) && highlighted.size() > arrow.size() && highlighted == sc4test::Calls(*model, zoom, true, true));
    // with other coordinates than its rotation's the first draw is not the second: nothing is kept until it is over
    piece->SetRotationAndFlip(0x02);
    CHECK(sc4test::KeptState(*model, context) == 0);
    sc4test::Calls(*model, zoom, false);
    CHECK(sc4test::KeptState(*model, context) != 0 && !moves([] {}));

    // the parts of a bridge or a crossing over water
    const float at[3][3] = {{16, 3, 32}, {20, 3, 32}, {16, 3, 40}}, uv[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    const std::uint32_t order[3] = {0, 1, 2};
    CHECK(tells([&] { piece->AddPart(at, uv, order, 0x300); }));
    host.level = 9.0f;
    CHECK(moves([&] { host.shown = true; }));   // under the water
    CHECK(moves([&] { host.level = 2.0f; }));
    // the tape holds the values: the piece may change, or go, before it is played
    const std::string before = sc4test::Calls(*model, zoom, false);
    CHECK(before == sc4test::Calls(*model, zoom, true, false, [&] { piece->SetVertexHeights((float[]){0.0f, 0.0f, 0.0f, 0.0f}); }));
    CHECK(before != sc4test::Calls(*model, zoom, false));
    piece->SetPlaceableObject(nullptr);
    model->SetOwner(nullptr);   // as RemoveAll, with the renderer still holding the model: the piece lasts as long
    piece->AddRef();
    CHECK(piece->Release() == 2);
    model->Release();
    piece->Release();

    // The light of a piece is that of the view it is drawn or written down for.
    {
        ViewLighting sun;
        host.lighting = &sun;
        const auto make = [](const float (&at)[4][3]) {
            auto* made = new cSC4NetworkOccupant();
            made->AddRef();
            made->Init(at);
            made->SetQuadDraw(0x100, 0);
            return made;
        };
        const float level[4][3] = {{16, 1, 32}, {32, 1, 32}, {32, 1, 48}, {16, 1, 48}};
        auto *slope = make(corners), *flat = make(level), *reference = make(corners);
        auto *sloped = new cSC4NetworkOccupantModel(*slope), *open = new cSC4NetworkOccupantModel(*flat);
        sloped->AddRef();
        open->AddRef();
        const auto lit = [&] {   // as UpdateLighting lights such a piece in this view
            const int asked = sun.asked;
            reference->UpdateLighting(sun);
            sun.asked = asked;
            return std::memcmp(&slope->Corner(0), &reference->Corner(0), 4 * sizeof(SC4TileCorner)) == 0;
        };
        sc4test::Calls(*sloped, zoom, false);
        CHECK(lit() && slope->HasNetworkFlag(kNetworkFlagLightingDone));
        const int asked = sun.asked;
        sc4test::Calls(*sloped, zoom, false);
        CHECK(sc4test::KeptState(*sloped, context) != 0 && sun.asked == asked);   // the same view: nothing to do
        CHECK(sc4test::Moves(*sloped, context, [&] { sun.Turn(1); }) && lit());   // a record made after a turn
        sun.Turn(0), sun.Turn(1);   // away and back, not drawn meanwhile: due again (a hill beside it may be another)
        const int unlit = sun.asked;
        sc4test::Calls(*sloped, zoom, false);
        CHECK(sun.asked > unlit);
        sun.Turn(2);
        sc4test::Calls(*sloped, zoom, false);   // a draw after a turn
        CHECK(lit());
        CHECK(sc4test::Calls(*sloped, zoom, false) == sc4test::Calls(*sloped, zoom, true));
        const float over[3][3] = {{16, 3, 32}, {20, 3, 32}, {16, 3, 40}}, on[3][2] = {{0, 0}, {1, 0}, {0, 1}};
        const std::uint32_t each[3] = {0, 1, 2};
        slope->AddPart(over, on, each, 0x300);
        CHECK(!slope->HasNetworkFlag(kNetworkFlagLightingDone));
        sc4test::Calls(*sloped, zoom, false);
        CHECK(slope->AddOnParts()[0].corner[0].color[0] == 202 && slope->HasNetworkFlag(kNetworkFlagLightingDone));
        SC4TileCorner before[4];
        sc4test::Calls(*open, zoom, false);
        std::memcpy(before, &flat->Corner(0), sizeof before);
        sun.Turn(3);
        sc4test::Calls(*open, zoom, false);
        CHECK(std::memcmp(before, &flat->Corner(0), sizeof before) == 0);
        host.lighting = nullptr;
        sloped->Release();
        open->Release();
        slope->Release();
        flat->Release();
        reference->Release();
    }

    InstanceHost instanceHost;
    s3d::SetModelInstanceHost(&instanceHost);
    auto* own = new OwnModel();
    own->AddRef();
    const auto same = [&] { const std::string live = sc4test::Calls(*own, zoom, false); return !live.empty() && live == sc4test::Calls(*own, zoom, true); };
    CHECK(same());
    CHECK(sc4test::Tells(*own, *own, context, [&] {
        cS3DTransform transform;
        transform.translation[1] = 12.0f;
        transform.flags = nS3D::kTransformTranslation;
        own->SetTransform(transform);
    }) && same());
    CHECK(sc4test::Tells(*own, *own, context, [&] {   // a translucent piece
        s3d::SC4DrawAttributes attributes = own->GetDrawAttributes();
        attributes.flags |= 2u;
        attributes.shade[3] = 0.5f;
        own->SetDrawAttributes(attributes);
    }) && same());
    CHECK(sc4test::Moves(*own, context, [&] { own->texture = 78; }) && same());
    const std::string drawn = sc4test::Calls(*own, zoom, false);
    CHECK(drawn == sc4test::Calls(*own, zoom, true, false, [&] { own->vertices[0].x = 99.0f; }));
    own->Release();
    s3d::SetModelInstanceHost(nullptr);
    SetNetworkModelHost(nullptr);
    SetNetworkOccupantHost(nullptr);
    if (failures == 0) std::printf("network piece model: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
