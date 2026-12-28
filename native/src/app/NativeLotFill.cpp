#include "app/NativeLotFill.h"

#include <cstdio>
#include <optional>

#include "app/NativeAnimationTicks.h"
#include "app/NativeBoot.h"
#include "app/NativeBuildingDevelopment.h"
#include "app/NativeCity.h"
#include "app/NativeFlora.h"
#include "app/NativeModelMaker.h"
#include "app/NativeMods.h"
#include "app/NativePower.h"
#include "app/NativeZoneDeveloperHost.h"
#include "gz/cIGZMessage2.h"
#include "platform/PerfLog.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/App.h"
#include "sc4/BuildingOccupant.h"
#include "sc4/CommonIIDs.h"
#include "sc4/FloraOccupant.h"
#include "sc4/FloraSimulator.h"
#include "sc4/Lot.h"
#include "sc4/PowerSimulator.h"
#include "sc4/ServiceLocator.h"
#include "sc4/cSC4City.h"
#include "sc4/cSC4ZoneManager.h"
#include "sc4/cSTETerrain.h"

namespace native {
namespace {

using namespace sc4;
using lotfill::Ground;

constexpr std::uint32_t kMsgCityInitDone = 0x26d31ec1, kMsgCityShutdown = 0x26d31ec2;
constexpr std::uint32_t kTickPriority = 0xc0;
constexpr double kTickMs = 1.0;   // behind it a tick begins nothing more; the last thing it began comes on top
constexpr int kGrown = 2;         // a new tree is a sapling (0)

template <class T> T* Plain(CityComponent which, std::uint32_t iid) {   // the city keeps it
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(which) : nullptr;
    void* raw = nullptr;
    return object && object->QueryInterface(iid, &raw) ? static_cast<T*>(raw) : nullptr;
}
template <class T> T* Counted(CityComponent which, std::uint32_t iid) {
    T* object = Plain<T>(which, iid);
    if (object) object->Release();
    return object;
}

// The running city as the rule's map.
struct CityReader {
    cSTETerrain* terrain = static_cast<cSTETerrain*>(Counted<cIGZSerializable>(CityComponent::Terrain, 0xab953253));
    cSC4ZoneManager* zones = static_cast<cSC4ZoneManager*>(Counted<cIGZSerializable>(CityComponent::ZoneManager, 0xe4fda3d4));
    cISC4OccupantManager* occupants = Counted<cISC4OccupantManager>(CityComponent::OccupantManager, kGZIID_cISC4OccupantManager);

    void operator()(lotfill::Map& map, const LotFillCells& cells) const {   // a block
        map.seaLevel = terrain->GetSeaLevel();
        for (int z = cells.z0; z <= cells.z1 + 1; ++z)
            for (int x = cells.x0; x <= cells.x1 + 1; ++x) map.heights[std::size_t(z) * (map.width + 1) + x] = terrain->GetAltitudeAtVertex(x, z);
        bool all = true;
        for (int z = cells.z0; z <= cells.z1; ++z)
            for (int x = cells.x0; x <= cells.x1; ++x) {
                const lotfill::Cell& cell = map.cells[std::size_t(z) * map.width + x] = CellAt(x, z);
                all = all && cell.ground != Ground::Open && cell.ground != Ground::Water;
            }
        if (all) return;
        const int block[2] = {cells.x0 / LotFillFollower::kBlock + 0x40, cells.z0 / LotFillFollower::kBlock + 0x40};
        OccupantList found;
        occupants->GetOccupantsByOccupantManagerCells(found, block, block, static_cast<cISC4OccupantFilter*>(nullptr), 0xffffffffu);
        for (cISC4Occupant* occupant : found)
            ReadOccupant(map, cells, *occupant, [](cISC4Occupant* one, int& x, int& z) { return NativePowerHost()->WireCell(one, x, z); });
        occupants->ReleaseOccupantList(found);
    }

private:
    lotfill::Cell CellAt(int x, int z) const {   // but for what ReadOccupant tells
        lotfill::Cell cell;
        if (const cSC4Lot* lot = NativeLotAtCell(x, z, false)) {
            cell.ground = Ground::Taken;
            if (lot->GetState() < kLotStateUnderConstruction || lot->GetState() > kLotStateAbandoned) return cell;   // no building stands on it
            cell.ground = Ground::Lot;
            if (const BuildingProfile* building = NativeBuildingProfile(lot->GetBuildingType(false)))
                cell.kind = lotfill::KindOfBuilding(building->purpose, building->wealth);
        } else if (zones->GetZoneType(x, z) != 0) {
            cell.ground = Ground::Taken;
        } else if (terrain->CellHasWater(std::uint32_t(x), std::uint32_t(z))) {
            cell.ground = Ground::Water;
        }
        return cell;
    }
};

// Has no lock: it runs only with the city held. With the mod "simthread" the tick and most messages come on the simulation thread, so the
// models it makes in a step's tick are in that step's picture; opening, closing and a save by hand can come on the main thread.
class LotFillTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        const double start = platform::PerfNowMs();
        switch (message->GetType()) {
            case kAnimationTickMessage:
                if (cSC4App* app = BootApplication(); pieces_.Allowed(app ? app->GetPreferences() : nullptr, CityModelMaker()) &&
                                                      follower_->Step(pieces_, CityModelMaker(), CityReader(), [start] { return TimeIsUp(start); }))
                    Show(start);
                longestTick_ = std::max(longestTick_, platform::PerfNowMs() - start);
                break;
            case kMsgCityInitDone: Open(); break;
            case kMsgCityShutdown: Close(); break;   // sent before the city's managers go
            case kMsgCameraZoomRotationChanged:
            case kMessagePropViewFilterChanged:
                pieces_.Heard(message->GetType(), CityModelMaker());
                longestHide_ = std::max(longestHide_, platform::PerfNowMs() - start);
                break;
            default: if (follower_) follower_->Hear(*static_cast<cIGZMessage2Standard*>(message));
        }
        return true;
    }
    void Command(const std::string& word, const std::string& file) {   // "on": the next ticks make them again
        if (!follower_) return void(std::printf("lotfill: no city is filled\n"));
        if (word == "off" || word == "on") off_ = word == "off";
        if (off_) pieces_.Hide(CityModelMaker());
        if (word == "dump") Dump(file);
        struct { int pieces = 0, cells = 0; } sums[2];   // strips and edge pieces with at least one filled cell
        for (const lotfill::Piece& piece : lotfill::Fill(follower_->Map())) {
            const auto cells = std::count_if(piece.cells.begin(), piece.cells.end(), [](const lotfill::FillCell& cell) { return cell.filled; });
            sums[piece.edge].pieces += cells != 0, sums[piece.edge].cells += int(cells);
        }
        const LotFillPieces::Counts count = pieces_.Count();
        std::printf("lotfill: %s%s, strips %d (%d cells filled), edge pieces %d (%d), shown: occupants %zu, lawns %zu, models %zu; cells waiting %zu; "
                    "longest tick %.2f ms, longest taking away %.2f ms\n",
                    off_ ? "off" : "on", follower_->Busy() ? ", still at work" : "", sums[0].pieces, sums[0].cells, sums[1].pieces, sums[1].cells,
                    count.occupants, count.lawns, count.models, pieces_.Waiting(), longestTick_, longestHide_);
    }

private:
    static constexpr std::uint32_t kViewMessages[] = {kMsgCityShutdown, kMsgCameraZoomRotationChanged, kMessagePropViewFilterChanged};
    template <class Call>
    static void EachMessage(Call&& call) {
        for (std::uint32_t type : kViewMessages) call(type);
        for (std::uint32_t type : LotFillFollower::kMessages) call(type);
    }
    void Dump(const std::string& name) {   // what is still to be done is done first
        follower_->Step(pieces_, CityModelMaker(), CityReader(), [] { return false; });
        std::FILE* file = std::fopen(name.c_str(), "w");
        if (!file) return void(std::printf("lotfill: cannot write %s\n", name.c_str()));
        for (const auto& [at, place] : pieces_.places) {
            const lotfill::FillCell& cell = place.plan;
            std::fprintf(file, "%d %d lawn %08x %d ground %.2f %.2f %.2f %.2f", cell.x, cell.z, cell.lawn, cell.alpha, cell.corners[0], cell.corners[1], cell.corners[2], cell.corners[3]);
            for (const lotfill::Object& object : cell.objects) std::fprintf(file, " | %08x %d %d turn %d", object.id, object.x, object.z, object.turn);
            std::fprintf(file, "\n");
        }
        std::fclose(file);
    }

    void Open() {
        Close();
        cSC4City* city = HostCity();
        if (!city || !BuiltinModOn("lotfill")) return;
        const CityReader reader;
        if (!reader.terrain || !reader.zones || !reader.occupants) return;
        follower_.emplace(city->CellCountX(), city->CellCountZ());
        EachMessage([this](std::uint32_t type) { SL::spMS2->AddNotification(this, type); });
        AnimationTickServerView()->AddNotification(this, kTickPriority);   // the city's own tick manager: gone with it
    }
    void Close() {
        if (!follower_) return;
        AnimationTickServerView()->RemoveNotification(this, kTickPriority);
        EachMessage([this](std::uint32_t type) { SL::spMS2->RemoveNotification(this, type); });
        off_ = false;
        follower_.reset();
        pieces_.Clear(CityModelMaker());
        longestTick_ = longestHide_ = 0;
    }
    static bool TimeIsUp(double start) { return platform::PerfNowMs() - start >= kTickMs; }
    void Show(double start) {
        cSC4ModelMaker* maker = CityModelMaker();
        IModelMakerHost* host = ModelMakerHost();
        float x = 0, z = 0, view[4] = {};
        if (off_ || !maker || !host || InDataView(*host) || !host->ViewGroundRectangle(x, z, view)) return;
        const auto cell = [](float at) { return static_cast<int>(std::floor(at / 16.0f)); };
        pieces_.Show(*maker, host->ViewZoom(), host->ViewRotation(), {cell(view[0]), cell(view[1]), cell(view[2]), cell(view[3])}, Make,
                     [start] { return TimeIsUp(start); });
    }
    // The plain view's filter is the default one or, as a city opens, the realistic one, which is a kind of it; a data view has one of its own
    // (cSC4WinMapView's SetDataView).
    static bool InDataView(IModelMakerHost& host) {
        cISC4OccupantFilter* filter = host.CurrentViewFilter();
        const bool plain = !filter || dynamic_cast<cSC4DefaultOccupantFilter*>(filter);
        if (filter) filter->Release();
        return !plain;
    }
    // The occupants are not told that they are in the city (Init, SetVisibility): both send messages that the simulators hear.
    static cISC4Occupant* Make(const lotfill::Object& object, int cellX, int cellZ) {
        cISC4Occupant* occupant = nullptr;
        if (object.flora) {   // made here: the flora simulator's call draws the turn from its generator
            cSC4FloraSimulator* flora = CityFloraSimulator();
            cSC4StaticFloraData* data = flora ? flora->GetStaticFloraData(object.id) : nullptr;
            if (!data) return nullptr;
            auto* tree = new cSC4FloraOccupant();
            tree->AddRef();
            tree->SetFloraType(object.id);
            tree->SetOrientation(object.turn);
            tree->SetStaticFloraData(data);
            tree->SetState(kGrown);
            occupant = tree->AsOccupant();
        } else {   // CreateProp draws no random number and keeps no list
            auto* props = Plain<cSC4PropManager>(CityComponent::PropManager, kGZIID_PlainObject);
            cSC4PropOccupant* prop = nullptr;
            if (!props || !props->CreateProp(object.id, prop) || !prop) return nullptr;
            prop->SetOrientation(object.turn);
            occupant = prop;
        }
        auto* terrain = static_cast<cSTETerrain*>(Counted<cIGZSerializable>(CityComponent::Terrain, 0xab953253));
        float position[3] = {16.0f * cellX + object.x / 10.0f, 0.0f, 16.0f * cellZ + object.z / 10.0f};
        if (terrain) position[1] = terrain->GetAltitude(position[0], position[2]);
        occupant->SetPosition(position);
        occupant->SetFlag(kOccupantFlagVisible);
        return occupant;
    }

    std::optional<LotFillFollower> follower_;   // while a city is open
    LotFillPieces pieces_;
    double longestTick_ = 0, longestHide_ = 0;   // ms, since the city opened
    bool off_ = false;
};
LotFillTarget& Target() {   // kept to the end: the process ends without the city's managers
    static auto* target = new LotFillTarget;
    return *target;
}

}  // namespace

void InstallLotFill() {
    if (SL::spMS2) SL::spMS2->AddNotification(&Target(), kMsgCityInitDone);   // the mod's switch counts when a city opens
}

void LotFillCommand(const std::string& word, const std::string& file) { Target().Command(word, file); }

}  // namespace native
