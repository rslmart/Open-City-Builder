#include "app/NativeLotFill.h"

#include <cstdio>
#include <memory>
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
constexpr int kBlock = 4;         // city cells: a cell of the occupant manager (64 m)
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

    void Read(lotfill::Map& map, int blockX, int blockZ) const {
        const int x0 = blockX * kBlock, z0 = blockZ * kBlock, x1 = std::min(x0 + kBlock, map.width), z1 = std::min(z0 + kBlock, map.depth);
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x) map.heights[std::size_t(z) * (map.width + 1) + x] = terrain->GetAltitudeAtVertex(x, z);
        bool all = true;
        for (int z = z0; z < z1; ++z)
            for (int x = x0; x < x1; ++x) {
                const lotfill::Cell cell = CellAt(x, z);
                all = all && cell.ground != Ground::Open && cell.ground != Ground::Water;
                lotfill::Cell& at = map.cells[std::size_t(z) * map.width + x];   // what reaches in from the blocks before is there already
                if (cell.ground == Ground::Water ? at.ground == Ground::Open : cell.ground != Ground::Open) at = cell;
            }
        if (all) return;
        const int block[2] = {blockX + 0x40, blockZ + 0x40};
        OccupantList found;
        occupants->GetOccupantsByOccupantManagerCells(found, block, block, static_cast<cISC4OccupantFilter*>(nullptr), 0xffffffffu);
        for (cISC4Occupant* occupant : found)
            ReadOccupant(map, *occupant, [](cISC4Occupant* one, int& x, int& z) { return NativePowerHost()->WireCell(one, x, z); });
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
                if (cSC4App* app = BootApplication(); pieces_.Allowed(app ? app->GetPreferences() : nullptr, CityModelMaker()))
                    reading_ ? Read(start) : Show(start);
                longestTick_ = std::max(longestTick_, platform::PerfNowMs() - start);
                break;
            case kMsgCityInitDone: Open(); break;
            case kMsgCityShutdown: Close(); break;   // sent before the city's managers go
            default:
                pieces_.Heard(message->GetType(), CityModelMaker());
                longestHide_ = std::max(longestHide_, platform::PerfNowMs() - start);
        }
        return true;
    }
    void Command(const std::string& word) {   // "on": the next ticks make them again
        if (word == "off" || word == "on") off_ = word == "off";
        if (off_) pieces_.Hide(CityModelMaker());
        const LotFillPieces::Counts count = pieces_.Count();
        std::printf("lotfill: %s%s, strips %d (%d cells filled), edge pieces %d (%d), shown: occupants %zu, lawns %zu, models %zu; cells waiting %zu; "
                    "longest tick %.2f ms, longest taking away %.2f ms\n",
                    off_ ? "off" : "on", reading_ ? ", still reading the city" : "", strips_.pieces, strips_.cells, edges_.pieces, edges_.cells,
                    count.occupants, count.lawns, count.models, pieces_.Waiting(), longestTick_, longestHide_);
    }

private:
    struct Reading {
        lotfill::Map map;
        int block = 0;
        std::optional<lotfill::Filling> filling;
    };
    struct Filled { int pieces = 0, cells = 0; };   // with at least one filled cell

    void Open() {
        Close();
        cSC4City* city = HostCity();
        if (!city || !BuiltinModOn("lotfill")) return;
        const CityReader reader;
        if (!reader.terrain || !reader.zones || !reader.occupants) return;
        reading_ = std::make_unique<Reading>();
        lotfill::Map& map = reading_->map;
        map.width = city->CellCountX(), map.depth = city->CellCountZ();
        map.seaLevel = reader.terrain->GetSeaLevel();
        map.cells.resize(std::size_t(map.width) * map.depth);
        map.heights.resize(std::size_t(map.width + 1) * (map.depth + 1));
        AnimationTickServerView()->AddNotification(this, kTickPriority);   // the city's own tick manager: gone with it
        ticking_ = true;
    }
    void Close() {
        if (ticking_) AnimationTickServerView()->RemoveNotification(this, kTickPriority);
        ticking_ = off_ = false;
        reading_.reset();
        pieces_.Clear(CityModelMaker());
        strips_ = edges_ = {};
        longestTick_ = longestHide_ = 0;
    }
    static bool TimeIsUp(double start) { return platform::PerfNowMs() - start >= kTickMs; }
    void Read(double start) {   // the whole city first: a strip can be long, and the rule looks around each cell
        lotfill::Map& map = reading_->map;
        const int blocksX = (map.width + kBlock - 1) / kBlock, blocks = blocksX * ((map.depth + kBlock - 1) / kBlock);
        for (const CityReader reader; reading_->block < blocks; ++reading_->block) {
            if (TimeIsUp(start)) return;
            reader.Read(map, reading_->block % blocksX, reading_->block / blocksX);
        }
        if (!reading_->filling) reading_->filling.emplace(map);
        for (lotfill::Piece piece; !TimeIsUp(start);) {
            if (!reading_->filling->Next(piece)) return reading_.reset();
            Filled& sum = piece.edge ? edges_ : strips_;
            const int before = sum.cells;
            for (lotfill::FillCell& cell : piece.cells) {
                sum.cells += cell.filled;
                if (cell.lawn || !cell.objects.empty()) pieces_.places.push_back({std::move(cell)});
            }
            sum.pieces += sum.cells != before;
        }
    }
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

    std::unique_ptr<Reading> reading_;   // until every piece is known
    LotFillPieces pieces_;
    Filled strips_, edges_;
    double longestTick_ = 0, longestHide_ = 0;   // ms, since the city opened
    bool ticking_ = false, off_ = false;
};
LotFillTarget& Target() {   // kept to the end: the process ends without the city's managers
    static auto* target = new LotFillTarget;
    return *target;
}

}  // namespace

void InstallLotFill() {
    if (!SL::spMS2) return;
    for (std::uint32_t type : {kMsgCityInitDone, kMsgCityShutdown, kMsgCameraZoomRotationChanged, kMessagePropViewFilterChanged})
        SL::spMS2->AddNotification(&Target(), type);
}

void LotFillCommand(const std::string& word) { Target().Command(word); }

}  // namespace native
