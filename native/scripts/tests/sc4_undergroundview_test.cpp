// The underground (pipe) view: cSC4ComplexViewOccupantFilter, cSC4WaterOccupantFilter, cSC4UndergroundCustomView, the
// pipe's piece tables (StaticInit's distance tables) and CreateUndergroundModel for the pipe pieces.
#include <cstdio>
#include <list>
#include <map>
#include <vector>

#include "gz/cIGZMessage2.h"
#include "sc4/ComplexViewOccupantFilter.h"
#include "sc4/DBSegment.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/OccupantManager.h"
#include "sc4/PipeOccupant.h"
#include "sc4/PlaceableObject.h"
#include "sc4/UndergroundCustomView.h"

using namespace sc4;

namespace {
int g_failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);    \
            ++g_failures;                                                 \
        }                                                                 \
    } while (0)

constexpr std::uint32_t kRoadFlag = 0x0001, kPipeFlag = 0x0010, kSubwayFlag = 0x0080;

cSC4NetworkOccupant* MakePiece(std::uint32_t flags) {
    auto* piece = new cSC4NetworkOccupant();
    piece->AddRef();
    piece->SetNetworkFlag(flags);
    return piece;
}

struct LotHost final : IComplexViewFilterHost {
    int state = -1;
    int LotStateAt(int, int) override { return state; }
};

void TestComplexFilter() {
    LotHost lots;
    SetComplexViewFilterHost(&lots);
    cSC4NetworkOccupant* road = MakePiece(kRoadFlag);
    cSC4NetworkOccupant* pipe = MakePiece(kPipeFlag);
    cSC4NetworkOccupant* subway = MakePiece(kSubwayFlag);

    // The pipe view (SetDataView, underground mode 1): every type, every network but subways.
    cSC4ComplexViewOccupantFilter pipeView;
    pipeView.AddRef();
    pipeView.SetIncludeUnlistedTypes(true);
    pipeView.SetIncludeUnlistedNetworks(true);
    pipeView.NetworkTypes().push_back(7);
    CHECK(pipeView.IsOccupantIncluded(road));
    CHECK(pipeView.IsOccupantIncluded(pipe));
    CHECK(!pipeView.IsOccupantIncluded(subway));

    // The normal view's list (mode 0): pipes and subways out.
    cSC4ComplexViewOccupantFilter surface;
    surface.AddRef();
    surface.SetIncludeUnlistedTypes(true);
    surface.SetIncludeUnlistedNetworks(true);
    surface.NetworkTypes().push_back(4);
    surface.NetworkTypes().push_back(7);
    CHECK(surface.IsOccupantIncluded(road));
    CHECK(!surface.IsOccupantIncluded(pipe));

    // A listed type with the default off: only that type.
    cSC4ComplexViewOccupantFilter listed;
    listed.AddRef();
    listed.OccupantTypes().push_back(0xc772bf98);
    listed.SetIncludeUnlistedNetworks(true);
    CHECK(listed.IsOccupantIncluded(road));
    listed.OccupantTypes().clear();
    CHECK(!listed.IsOccupantIncluded(road));

    // The water filter forces the surface pieces back in (a filter that drops every network piece).
    cSC4ComplexViewOccupantFilter forced;
    forced.AddRef();
    forced.SetIncludeUnlistedTypes(true);
    forced.NetworkTypes().push_back(0);   // the road listed, unlisted networks off: the road would be dropped...
    forced.SetIncludeUnlistedNetworks(true);
    CHECK(!forced.IsOccupantIncluded(road));
    auto* water = new cSC4WaterOccupantFilter();
    water->AddRef();
    forced.SetForceIncludePipeOccupants(water);
    CHECK(forced.IsOccupantIncluded(road));   // ...the water filter keeps every surface piece
    CHECK(!water->IsOccupantIncluded(pipe));  // a pipe is no surface piece and has no water property
    forced.SetForceIncludePipeOccupants(nullptr);
    water->Release();

    // A lot texture whose lot is not built answers the plain-lots flag; a built one goes by its type.
    cSC4LotBaseTextureOccupant texture;
    texture.AddRef();
    cSC4ComplexViewOccupantFilter plain;
    plain.AddRef();
    lots.state = -1;
    CHECK(plain.IsOccupantIncluded(&texture));   // default: plain lots kept
    plain.SetIncludePlainLots(false);
    CHECK(!plain.IsOccupantIncluded(&texture));
    lots.state = 1;                               // a lot not built yet (state < 2) is still plain
    plain.SetIncludeUnlistedTypes(true);
    CHECK(!plain.IsOccupantIncluded(&texture));
    plain.SetIncludeUnlistedTypes(false);
    lots.state = 2;
    CHECK(!plain.IsOccupantIncluded(&texture));  // built: no listed type, default off
    plain.SetIncludeUnlistedTypes(true);
    CHECK(plain.IsOccupantIncluded(&texture));
    SetComplexViewFilterHost(nullptr);
    road->Release();
    pipe->Release();
    subway->Release();
}

struct ViewHost final : IUndergroundCustomViewHost {
    std::map<std::pair<int, int>, std::vector<cISC4Occupant*>> cells;
    bool later = false;
    bool LooksLater() override { return later; }
    void NetworkPieces(std::list<cISC4Occupant*>& out) override {
        for (const auto& [cell, occupants] : cells) CellOccupants(cell.first, cell.second, out);
    }
    int CityCellCountX() override { return 2; }
    int CityCellCountZ() override { return 2; }
    void CellOccupants(int x, int z, std::list<cISC4Occupant*>& out) override {
        for (cISC4Occupant* occupant : cells[{x, z}]) {
            occupant->AddRef();
            out.push_back(occupant);
        }
    }
    cIGZMessageServer2* MessageServer() override { return nullptr; }
};

void TestUndergroundCustomView() {
    ViewHost host;
    SetUndergroundCustomViewHost(&host);
    cSC4NetworkOccupant* road = MakePiece(kRoadFlag | 0x10000000);   // usable
    cSC4NetworkOccupant* building = MakePiece(kRoadFlag);            // still under construction
    cSC4NetworkOccupant* node = MakePiece(kRoadFlag | 0x200000);     // a lot connection node: left alone
    cSC4NetworkOccupant* pipe = MakePiece(kPipeFlag);                // not a surface piece
    host.cells[{0, 0}] = {road, pipe};
    host.cells[{1, 1}] = {building, node};
    cISC4CustomView* view = CreateCustomView(kGZCLSID_cSC4PipeCustomView);
    CHECK(view != nullptr);
    CHECK(CreateCustomView(0x12345678) == nullptr);
    if (view) {
        CHECK(view->InitCustomView());
        CHECK(road->HasNetworkFlag(0x4000));
        CHECK(road->Corner(0).color[3] == 0x40);        // SetTranslucency(true, 0x40) after the flag's 0x80
        CHECK(building->HasNetworkFlag(0x4000));
        CHECK(!node->HasNetworkFlag(0x4000));
        CHECK(!pipe->HasNetworkFlag(0x4000));
        CHECK(static_cast<cSC4UndergroundCustomView*>(view)->TranslucentCount() == 2);
        CHECK(view->ShutdownCustomView());
        CHECK(!road->HasNetworkFlag(0x4000));            // usable: opaque again
        CHECK(road->Corner(0).color[3] == 0xff);
        CHECK(building->HasNetworkFlag(0x4000));         // under construction: stays translucent
        CHECK(static_cast<cSC4UndergroundCustomView*>(view)->TranslucentCount() == 0);
        view->Release();
    }
    SetUndergroundCustomViewHost(nullptr);
    for (cSC4NetworkOccupant* piece : {road, building, node, pipe}) piece->Release();
}

// Counts the messages each occupant posts.
struct CountingServer final : cIGZMessageServer2 {
    std::map<void*, int> changed;
    int other = 0;
    bool MessageSend(cIGZMessage2* message) override { return MessagePost(message, false); }
    bool MessagePost(cIGZMessage2* message, bool) override {
        if (message->GetType() == kMessageOccupantChanged) ++changed[static_cast<cIGZMessage2Standard*>(message)->GetVoid1()];
        else ++other;
        return true;
    }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t) override { return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
};

// The view's switch, both ways: the model maker builds a piece's model again for each changed message, so a piece posts one. The piece
// ends as the original's three steps leave it.
void TestSwitchWork() {
    CountingServer server;
    ViewHost host;
    SetUndergroundCustomViewHost(&host);
    std::vector<cSC4NetworkOccupant*> pieces;
    for (int i = 0; i < 8; ++i) {
        pieces.push_back(MakePiece(kRoadFlag | 0x10000000));
        host.cells[{i & 1, (i >> 1) & 1}].push_back(pieces.back());
    }
    cSC4NetworkOccupant* original = MakePiece(kRoadFlag | 0x10000000);
    original->SetNetworkFlag(0x4000);
    original->SetTranslucency(true, 0x40);
    SetDBSegmentMessageServer(&server);
    cISC4CustomView* view = CreateCustomView(kGZCLSID_cSC4PipeCustomView);
    view->InitCustomView();
    CHECK(server.changed.size() == pieces.size() && server.other == 0);
    for (const auto& [occupant, count] : server.changed) CHECK(count == 1);
    for (cSC4NetworkOccupant* piece : pieces) {
        CHECK(piece->GetNetworkFlag() == original->GetNetworkFlag());
        CHECK(piece->ModelDrawAttributes().flags == original->ModelDrawAttributes().flags);
        CHECK(piece->ModelDrawAttributes().shade[3] == original->ModelDrawAttributes().shade[3]);
        for (int corner = 0; corner < 4; ++corner) CHECK(piece->Corner(corner).color[3] == 0x40);
    }
    // On to the subway view: the pieces stay as they are, without a message; one that left the city's cells goes back, one that turned
    // to the flag's own alpha (put in while the view was up) gets the view's. A view of another kind goes on from nothing.
    server.changed.clear();
    cSC4NetworkOccupant* gone = pieces[0];
    host.cells[{0, 0}].erase(host.cells[{0, 0}].begin());
    pieces[1]->SetNetworkFlag(0x4000);
    server.changed.clear();
    cISC4CustomView* subways = CreateCustomView(kGZCLSID_cSC4SubwayCustomView);
    CHECK(!subways->ContinueFrom(nullptr));
    CHECK(subways->ContinueFrom(view));
    CHECK(server.changed.size() == 2 && !gone->HasNetworkFlag(0x4000) && gone->Corner(0).color[3] == 0xff);
    for (cSC4NetworkOccupant* piece : pieces) CHECK(piece == gone || (piece->HasNetworkFlag(0x4000) && piece->Corner(0).color[3] == 0x40));
    CHECK(static_cast<cSC4UndergroundCustomView*>(view)->TranslucentCount() == 0);
    view->Release();
    view = subways;
    pieces.erase(pieces.begin());
    gone->Release();
    server.changed.clear();
    view->ShutdownCustomView();
    CHECK(server.changed.size() == pieces.size() && server.other == 0);
    for (const auto& [occupant, count] : server.changed) CHECK(count == 1);
    for (cSC4NetworkOccupant* piece : pieces) CHECK(!piece->HasNetworkFlag(0x4000) && piece->Corner(0).color[3] == 0xff);
    view->Release();
    // Where the model maker's walk builds the models: nobody is told, the models' marks go, and what a save writes is the same at once.
    host.later = true;
    server.changed.clear();
    pieces[2]->ClearNetworkFlag(0x10000000);   // not finished
    server.other = 0;
    const auto marked = [&pieces] {
        for (cSC4NetworkOccupant* piece : pieces) {
            CHECK(piece->GetPlaceableObject()->GetRotationsCreatedFor() == 0);
            piece->GetPlaceableObject()->SetRotationsCreatedFor(0xf);
        }
    };
    for (cSC4NetworkOccupant* piece : pieces) {
        piece->SetPlaceableObject(new cSC43DPlaceableObject());
        piece->GetPlaceableObject()->SetRotationsCreatedFor(0xf);
    }
    view = CreateCustomView(kGZCLSID_cSC4PipeCustomView);
    view->InitCustomView();
    marked();
    for (cSC4NetworkOccupant* piece : pieces) {
        CHECK((piece->GetNetworkFlag() | 0x10000000) == original->GetNetworkFlag() && piece->ModelDrawAttributes().flags == original->ModelDrawAttributes().flags);
        CHECK(piece->ModelDrawAttributes().shade[3] == original->ModelDrawAttributes().shade[3] && piece->Corner(3).color[3] == 0x40);
    }
    subways = CreateCustomView(kGZCLSID_cSC4SubwayCustomView);
    CHECK(subways->ContinueFrom(view));
    for (cSC4NetworkOccupant* piece : pieces) CHECK(piece->GetPlaceableObject()->GetRotationsCreatedFor() == 0xf && piece->Corner(0).color[3] == 0x40);   // as they are
    view->Release();
    subways->ShutdownCustomView();
    subways->Release();
    marked();
    for (cSC4NetworkOccupant* piece : pieces) {
        const bool finished = piece != pieces[2];
        CHECK(piece->HasNetworkFlag(0x4000) == !finished && piece->Corner(0).color[3] == (finished ? 0xff : 0x80) && (piece->ModelDrawAttributes().flags & 2u) == (finished ? 0u : 2u));
    }
    CHECK(server.changed.empty() && server.other == 0);
    SetDBSegmentMessageServer(nullptr);
    SetUndergroundCustomViewHost(nullptr);
    original->Release();
    for (cSC4NetworkOccupant* piece : pieces) piece->Release();
}

// The model maker asks for one city cell at a time through the view's filter: the filter (three property look-ups for a building it
// leaves out) is asked about the occupants on that cell, not about all of the 64 m square, and the list is the one the original's order gives.
void TestFilterWork() {
    struct Building final : cSC4Occupant {
        Building(float x, float z) : x_(x), z_(z) { type_ = 0x278128a0; }
        void GetBoundingBox(float* lo, float* hi) override {
            lo[0] = x_ + 1; lo[1] = 0; lo[2] = z_ + 1;
            hi[0] = x_ + 15; hi[1] = 10; hi[2] = z_ + 15;
        }
        float x_, z_;
    };
    struct Water final : cSC4OccupantFilter {   // stands in for the water filter: every second building
        int asked = 0;
        bool IsOccupantIncluded(cISC4Occupant* occupant) override {
            ++asked;
            return (static_cast<int>(static_cast<Building*>(occupant)->x_ / 16) & 1) == 0;
        }
    };
    struct OriginalOrder final : cSC4OccupantFilter {   // the same filter, asked before the box
        cISC4OccupantFilter* inner = nullptr;
        bool IsOccupantIncluded(cISC4Occupant* occupant) override { return inner->IsOccupantIncluded(occupant); }
    };
    auto* manager = new cSC4OccupantManager();
    manager->AddRef();
    CHECK(manager->SetCitySize(1024, 1024));
    CHECK(manager->Init());
    std::vector<Building*> buildings;
    for (int i = 0; i < 16; ++i) {
        auto* building = new Building(static_cast<float>(i % 4) * 16, static_cast<float>(i / 4) * 16);
        building->AddRef();
        building->Init();
        manager->InsertOccupant(building, 0);
        buildings.push_back(building);
    }
    Water water;
    water.AddRef();
    cSC4ComplexViewOccupantFilter filter;   // a view that lists no building
    filter.AddRef();
    filter.OccupantTypes().push_back(0xc772bf98);
    filter.SetForceIncludePipeOccupants(&water);
    OriginalOrder before;
    before.AddRef();
    before.inner = &filter;
    const auto ask = [&](cISC4OccupantFilter* by, const int* low, const int* high) {
        OccupantList list;
        manager->GetOccupantsByStandardCityCells(list, low, high, by, 0xffffffff);
        std::vector<cISC4Occupant*> found(list.begin(), list.end());
        manager->ReleaseOccupantList(list);
        return found;
    };
    for (int x = 0; x < 4; ++x) {
        const int cell[2] = {x, 2};
        water.asked = 0;
        const auto found = ask(&filter, cell, cell);
        CHECK(water.asked == 1);
        CHECK(found.size() == ((x & 1) == 0 ? 1u : 0u));
        water.asked = 0;
        CHECK(ask(&before, cell, cell) == found);
        CHECK(water.asked == 16);
    }
    CHECK(ask(&filter, nullptr, nullptr).size() == 8);
    CHECK(ask(&filter, nullptr, nullptr) == ask(&before, nullptr, nullptr));
    filter.SetForceIncludePipeOccupants(nullptr);
    manager->Shutdown();
    manager->Release();
    for (Building* building : buildings) building->Release();
}

// The network manager's walk for a changed water view goes over the pieces with a flag: the same ones, in the same order, as its callback
// picks out of all network pieces, and whatever else has their type.
void TestNetworkFlagFilter() {
    struct Other final : cSC4Occupant {
        explicit Other(std::uint32_t type) { type_ = type; }
        void GetBoundingBox(float* lo, float* hi) override { for (int i = 0; i < 3; ++i) lo[i] = 100, hi[i] = 110; }
    };
    auto* manager = new cSC4OccupantManager();
    manager->AddRef();
    CHECK(manager->SetCitySize(1024, 1024));
    CHECK(manager->Init());
    std::vector<cSC4Occupant*> occupants;
    for (int i = 0; i < 60; ++i) {
        const float x = static_cast<float>(i * 37 % 64) * 16, z = static_cast<float>(i * 11 % 64) * 16, wide = i % 7 == 0 ? 80.0f : 16.0f;   // some lie on several cells
        const float corners[4][3] = {{x, 0, z}, {x, 0, z + 16}, {x + wide, 0, z + 16}, {x + wide, 0, z}};
        cSC4NetworkOccupant* piece = MakePiece(i % 3 == 0 ? kRoadFlag | 0x40000u : kRoadFlag);
        piece->Init(corners);
        occupants.push_back(piece);
    }
    for (std::uint32_t type : {0xc772bf98u, 0xa823821eu}) {
        occupants.push_back(new Other(type));
        occupants.back()->AddRef();
    }
    for (cSC4Occupant* occupant : occupants) CHECK(manager->InsertOccupant(occupant, 0));
    std::vector<cISC4Occupant*> all, some;
    manager->IterateOccupants([](cISC4Occupant* occupant, void* out) {
        const cSC4NetworkOccupant* piece = occupant->AsNetworkOccupant();
        if (!piece || piece->HasNetworkFlag(0x40000)) static_cast<std::vector<cISC4Occupant*>*>(out)->push_back(occupant);
        return true;
    }, &all, nullptr, nullptr, 0xc772bf98u);
    cSC4NetworkFlagFilter filter(0xc772bf98u, 0x40000);
    filter.AddRef();
    manager->IterateOccupants([](cISC4Occupant* occupant, void* out) { static_cast<std::vector<cISC4Occupant*>*>(out)->push_back(occupant); return true; }, &some, nullptr, nullptr, &filter);
    CHECK(all.size() == 21 && some == all);
    manager->Shutdown();
    manager->Release();
    for (cSC4Occupant* occupant : occupants) occupant->Release();
}

void TestPipeTables() {
    cSC4PipeOccupant::StaticInit();
    const float* piece = cSC4PipeOccupant::sDiagonalPieceEdgeDistancePercentages;
    const float* cap = cSC4PipeOccupant::sDiagonalCapEdgeDistancePercentages;
    CHECK(piece[0] == 1.0f);
    CHECK(cap[4] == 1.0f);
    for (int u = 1; u < 5; ++u) {
        CHECK(piece[u] > 0.0f && piece[u] < 1.0f);
        CHECK(piece[u] == cap[4 - u]);
    }
    const tCustomGeometryInfo& info = cSC4PipeOccupant::sCustomGeometryInfo;
    CHECK(info.counts[0] == 12 && info.counts[1] == 6 && info.countB0 == 21 && info.percentageCount == 5);
    CHECK(info.textureRecords[0].instance == 0x095a8d70);   // the wall texture
    CHECK(info.textureRecords[1].instance == 0xe95a8d8d);   // the trench texture
    CHECK(info.pieceArrays[1] == nullptr && info.pieceArrays[2] == nullptr);   // pipes have no zipper pieces
}

struct PieceHost final : IUndergroundOccupantHost {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> bindings;
    struct Binding final : IUndergroundTextureBinding {
        std::uint32_t id;
        explicit Binding(std::uint32_t i) : id(i) {}
        const std::uint32_t* TextureIds() override { return &id; }
        void Release() override { delete this; }
    };
    void InitNetworkOccupantStatics() override {}
    IUndergroundTextureBinding* CreateTextureBinding(std::uint32_t group, std::uint32_t instance) override {
        bindings.emplace_back(group, instance);
        return instance ? new Binding(instance) : nullptr;
    }
    void PositionToCell(float x, float z, int& cellX, int& cellZ) override {
        cellX = static_cast<int>(x / 16.0f);
        cellZ = static_cast<int>(z / 16.0f);
    }
    bool IsCellInCity(int, int) override { return true; }
    void PrepareRenderer() override {}
    void ChangeModelInRenderer(cSC4UndergroundOccupant*, s3d::cIS3DModelInstance*, int) override {}
    s3d::cIS3DModelInstance* CreateCustomModel(std::uint32_t instance) override {
        customAsked = instance;
        return nullptr;
    }
    cSC4UndergroundOccupant* FindUndergroundOccupant(int, int, std::uint32_t) override { return nullptr; }
    bool FindUndergroundConnectionOccupant(int, int, std::uint32_t, IUndergroundConnectionOccupant*& out) override {
        out = nullptr;
        return false;
    }
    IUndergroundModelMeshes* ModelMeshes(s3d::cIS3DModelInstance*) override { return nullptr; }
    std::uint32_t customAsked = 0;
};

void TestCreateUndergroundModel() {
    PieceHost host;
    SetUndergroundOccupantHost(&host);
    const float corners[4][3] = {{32, 0, 32}, {32, 0, 48}, {48, 0, 48}, {48, 0, 32}};
    auto* pipe = new cSC4PipeOccupant();
    pipe->AddRef();
    pipe->Init(corners);
    // The straight piece: piece textures from records 2, 3, 4 (group 0x1abe787d), then the wall and trench again.
    pipe->SetQuadDraw(0x4b00, 0);
    host.bindings.clear();
    pipe->CreateUndergroundModel(0, false, false);
    CHECK(!pipe->PieceGeometry().empty());
    CHECK(pipe->PieceGeometry2().empty());
    CHECK(pipe->PieceTextureAt(0) && pipe->PieceTextureAt(0)->TextureIds()[0] == 0x8a1b1d4a);
    CHECK(pipe->PieceTextureAt(2) && pipe->PieceTextureAt(2)->TextureIds()[0] == 0xea38125b);
    CHECK(pipe->TrenchTexture() && pipe->TrenchTexture()->TextureIds()[0] == 0xe95a8d8d);
    CHECK(pipe->PieceTexture() && pipe->PieceTexture()->TextureIds()[0] == 0x095a8d70);
    bool zoomGroup = false;
    for (const auto& [group, instance] : host.bindings)
        if (group == kTextureBindingGroupZoom && instance == 0x8a1b1d4a) zoomGroup = true;
    CHECK(zoomGroup);
    CHECK(host.customAsked == 0);
    CHECK(pipe->ModelDirty());
    // The straight cap: cap top and cap end.
    pipe->SetQuadDraw(0x300, 0);
    pipe->CreateUndergroundModel(1, false, false);
    CHECK(!pipe->PieceGeometry().empty());
    CHECK(!pipe->PieceGeometry2().empty());
    // The diagonal piece: one half; the double diagonal (0x14e00): two halves.
    pipe->SetQuadDraw(0xa00, 0);
    pipe->CreateUndergroundModel(2, false, false);
    CHECK(!pipe->PieceGeometry().empty());
    CHECK(pipe->PieceGeometry2().empty());
    CHECK(pipe->PieceTextureAt(0) && pipe->PieceTextureAt(0)->TextureIds()[0] == 0xea1b27f1);
    pipe->SetQuadDraw(0x14e00, 0);
    pipe->CreateUndergroundModel(3, false, false);
    CHECK(!pipe->PieceGeometry().empty());
    CHECK(!pipe->PieceGeometry2().empty());
    CHECK(pipe->GetRotation() == 3);   // the second half's turn is undone
    // A piece the tables do not cover asks for its custom model (offset 0x6000000 | piece).
    pipe->SetQuadDraw(0x1234, 0);
    pipe->CreateUndergroundModel(0, false, false);
    CHECK(pipe->PieceGeometry().empty());
    CHECK(host.customAsked == (0x6000000u | 0x1234u));
    pipe->Release();
    SetUndergroundOccupantHost(nullptr);
}
}  // namespace

int main() {
    TestComplexFilter();
    TestUndergroundCustomView();
    TestSwitchWork();
    TestFilterWork();
    TestNetworkFlagFilter();
    TestPipeTables();
    TestCreateUndergroundModel();
    if (g_failures) {
        std::printf("FAILED %d\n", g_failures);
        return 1;
    }
    std::printf("sc4_undergroundview: all checks passed\n");
    return 0;
}
