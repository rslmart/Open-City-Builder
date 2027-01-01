// cSC4TrafficAutomataManager — see TrafficAutomataManager.h for the layout, the tables, the seams and the quirks.
// Every function follows the decompilation at the address in its comment; the ones that still depend on an unrecovered
// neighbour are listed under PARTIAL in notes/ledger_pending/cSC4TrafficAutomataManager.txt.
#include "sc4/TrafficAutomataManager.h"
#include "sc4/NetworkTool.h"
#include "platform/Unwired.h"
#include "sc4/PathFinder.h"
#include "sc4/TrafficAutomaton.h"

#include <chrono>
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace sc4 {

namespace {

// The float->int "round half away from zero" idiom of the original: n = floor(v - 0.5), n + 1 when v is integral.
int FloorIdiomImpl(float value) {
    const float biased = value - 0.5f + 12582912.0f;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &biased, sizeof bits);
    const int low = static_cast<int>(bits) - 0x4b400000;
    const float roundTrip = static_cast<float>(low + 1);
    if (value != roundTrip || std::isnan(value) || std::isnan(roundTrip)) return low;
    return low + 1;
}

// The groups MaybeSpawnAutomaton (i386 0x000cfa2a) sizes a train for.
bool IsTrainSpawnGroup(std::uint32_t group) {
    switch (group) {
        case 0x4005: case 0x4201: case 0x4203: case 0x4215: case 0x4216: case 0x4208: case 0x4217: case 0x422d: case 0x422c:
        case 0x422f: case 0x422e: case 0x4230: case 0x4233:
            return true;
        default:
            return false;
    }
}

// The binary tables (0x100a18b20 / 0x100a18b40): index layer - 4 and layer - 2.
const std::uint32_t kPathTypeTable[7] = {3, 3, 4, 3, 3, 6, 7};
const std::uint32_t kAutomataGroupTable[9] = {0x4200, 0x4204, 0x4215, 0x4216, 0x4217, 0x4200, 0x4102, 0x422c, 0x422e};
const std::uint32_t kVehicleLayerOrder[cSC4TrafficAutomataManager::kVehicleLayerCount] = {1, 2, 3, 5, 4, 7, 6, 8, 9, 10};

// 0x100a75280 -> 0x100b218d8, 0x100b21950, 0x100b21928, 0x100b21900, 0x100b21928, 0x100b218b0, 0x100b218b0, 0x100b21928,
// 0x100b21928. The port returns the matching AutomataTuning() curves by index below instead of caching pointers (the
// tuning object is a function-local static in this code base).

}  // namespace

// ---- construction / destruction ----------------------------------------------------------------------------------------
cSC4TrafficAutomataManager::cSC4TrafficAutomataManager(ITrafficAutomataManagerHost* host)
    : cSC4AutomataManager(), trafficHost_(host), effectManager_(this) {
    // 0x100111c01..0x100111c47: the four vtables are the base's, the layer list is empty, +0xb30 = null, +0xb38/+0xb3c =
    // -1, +0xb40 = 0 and the response vector is empty; the effect manager is constructed in place at +0xb60.
    currentCellX_ = -1;
    currentCellZ_ = -1;
    crimeLayerMultiplier_ = 0.0f;
}

cSC4TrafficAutomataManager::~cSC4TrafficAutomataManager() {
    // 0x100111c96: destroy the effect manager (its timer goes first), release the response occupants and the layer list.
    responses_.clear();
    layerUpdates_.clear();
    if (trafficSimulator_) {
        trafficSimulator_->Release();
        trafficSimulator_ = nullptr;
    }
}

// ---- lifecycle ---------------------------------------------------------------------------------------------------------
bool cSC4TrafficAutomataManager::Init() {
    // 0x100111db4
    if (Initialized()) return true;
    if (!cSC4AutomataManager::Init()) return false;
    currentCellX_ = -1;
    currentCellZ_ = -1;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (host) {
        trafficSimulator_ = host->TrafficSimulator();
        if (trafficSimulator_) trafficSimulator_->AddRef();
    }
    timer_.Start();
    return true;
}

bool cSC4TrafficAutomataManager::Shutdown() {
    // 0x100111e24
    if (Initialized()) {
        if (trafficSimulator_) {
            trafficSimulator_->Release();
            trafficSimulator_ = nullptr;
        }
        responses_.clear();
        effectManager_.Shutdown();
    }
    return cSC4AutomataManager::Shutdown();
}

// ---- occupant notifications ---------------------------------------------------------------------------------------------
bool cSC4TrafficAutomataManager::HandleNewBuilding(IAutomataBuildingOccupant* building) {
    // 0x10011206a: no traffic-specific behaviour.
    return cSC4AutomataManager::HandleNewBuilding(building);
}

bool cSC4TrafficAutomataManager::HandleRemoveOccupant(IAutomataOccupant* occupant) {
    // 0x100112074: drop every response entry that targets the occupant (each holds one reference), then the base work.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    cISC4Occupant* cityOccupant = occupant && host ? host->AsCityOccupant(occupant) : nullptr;
    if (cityOccupant) {
        for (auto it = responses_.begin(); it != responses_.end();) {
            if (it->occupant.get() == cityOccupant) {
                it = responses_.erase(it);
            } else {
                ++it;
            }
        }
    }
    return cSC4AutomataManager::HandleRemoveOccupant(occupant);
}

bool cSC4TrafficAutomataManager::HandleRemoveNetworkOccupant(IAutomataNetworkOccupant* rawOccupant) {
    // 0x100111ee2
    const bool result = cSC4AutomataManager::HandleRemoveNetworkOccupant(rawOccupant);
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkMapOccupant* occupant = rawOccupant && host ? host->AsTrafficNetworkOccupant(rawOccupant) : nullptr;
    if (!occupant) return result;   // the original's occupant is the network piece itself, never null
    SC4CellRect rect{};
    occupant->AsOccupant()->GetBoundingCityCells(rect);
    for (IAutomataAutomaton* automaton : Automata()) {
        ITrafficAutomataAutomaton* traffic = host ? host->AsTrafficAutomaton(automaton) : nullptr;
        if (!traffic) continue;
        if (traffic->GetNetworkOccupant() == occupant) {
            traffic->SetPathToOccupant(nullptr, 0, nullptr, false);
            traffic->HandleNetworkOccupantRemoved();
            continue;
        }
        // 0x100111f49: an onscreen automaton inside the removed occupant's cells that is "alive" (0x2000) and not a
        // special route (0x20000) loses its network occupant too.
        if (!traffic->CheckAutomataFlag(0x2000)) continue;
        if (traffic->CheckAutomataFlag(0x20000)) continue;
        float position[3] = {0.0f, 0.0f, 0.0f};
        traffic->GetPosition(position);
        const int cellX = FloorIdiomImpl(position[0] * 0.0625f);
        const int cellZ = FloorIdiomImpl(position[2] * 0.0625f);
        if (rect.x0 <= cellX && rect.z0 <= cellZ && cellX <= rect.x1 && cellZ <= rect.z1)
            traffic->HandleNetworkOccupantRemoved();
    }
    return result;
}

// ---- response list (dispatch requests) ---------------------------------------------------------------------------------
bool cSC4TrafficAutomataManager::DispatchResponseAutomata(std::uint32_t group, cISC4Occupant* occupant,
                                                          std::uint32_t count, bool forced, std::uint8_t pathType,
                                                          std::uint32_t flags) {
    // 0x100112114
    if (!occupant) return false;
    tResponseAutomataInfo info;
    info.group = group;
    info.occupant = occupant;
    info.count = count;
    info.forced = forced;
    info.pathType = pathType;
    info.flags = flags | 0x02000000u;
    info.timeLeft = 0.0f;
    info.retries = 0;
    responses_.push_back(info);
    return true;
}

bool cSC4TrafficAutomataManager::UpdateResponseList(float deltaMilliseconds) {
    // 0x10011220c (i386 0x000cd8dc): each entry whose timer ran out looks for the roads around its occupant (the traffic network
    // map's GetSurroundingRoads: within 1 cell for a forced entry, else between pathType and pathType + 2 cells) and sends one
    // automaton per remaining count from a random one of them: a forced entry spawns on the road (SpawnOccupantAutomaton), the
    // others drive from the road to the occupant (Dispatch). An entry that finds no road or still has count left waits 1000 ms
    // and is dropped on its sixth such try; a finished entry is dropped.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    for (auto it = responses_.begin(); it != responses_.end();) {
        tResponseAutomataInfo& entry = *it;
        const float previous = entry.timeLeft;
        entry.timeLeft = previous - deltaMilliseconds;
        if (previous - deltaMilliseconds > 0.0f) {
            ++it;
            continue;
        }
        int maxCells = static_cast<int>(entry.pathType) + 2;
        int minCells = static_cast<int>(entry.pathType);
        if (entry.forced) {
            maxCells = 1;
            minCells = 0;
        }
        std::vector<ITrafficNetworkMapOccupant*> targets;
        const bool found = network && entry.occupant &&
                           network->GetResponseOccupants(entry.occupant.get(), maxCells, minCells, 0xc49, targets);
        bool retire = false;
        if (found) {
            const std::uint32_t tries = entry.count;   // one try per count the entry held when the pass began
            for (std::uint32_t i = 0; i < tries; ++i) {
                if (targets.empty()) break;
                const std::uint32_t pick = Random().RandomUint32Uniform(static_cast<std::uint32_t>(targets.size()));
                ITrafficNetworkMapOccupant* target = targets[pick];
                IAutomataAutomaton* created = nullptr;
                if (entry.forced) {
                    created = SpawnOccupantAutomaton(target, entry.pathType, entry.group, entry.flags, false, 0);
                } else {
                    tAutomataLocation from;
                    from.kind = kLocationOccupant;
                    from.occupant = host ? host->AsAutomataOccupant(target->AsOccupant()) : nullptr;
                    tAutomataLocation to;
                    to.kind = kLocationOccupant;
                    to.occupant = host ? host->AsAutomataOccupant(entry.occupant.get()) : nullptr;
                    created = Dispatch(entry.group, from, to, entry.flags, 3, cGZPersistResourceKey{}, 0);
                }
                if (!created) continue;
                --entry.count;
                target->Release();
                targets.erase(targets.begin() + pick);
            }
            static const bool trace = std::getenv("SC4_DISPATCHDEBUG") != nullptr;
            if (trace)
                std::fprintf(stderr, "response: group 0x%x forced %d: %zu roads left, %u of %u sent\n", entry.group, entry.forced ? 1 : 0, targets.size(),
                             tries - entry.count, tries);
            for (ITrafficNetworkMapOccupant* target : targets) target->Release();
            retire = entry.count == 0;
        }
        if (!found || !retire) {   // 0x10011247e (i386 0x000cdb61): ++retries; keep while the new count is below 6
            ++entry.retries;
            retire = entry.retries >= 6;
        }
        if (retire) {
            it = responses_.erase(it);
        } else {
            entry.timeLeft = 1000.0f;   // 0x100112462
            ++it;
        }
    }
    return true;
}

// ---- dispatch ----------------------------------------------------------------------------------------------------------
IAutomataAutomaton* cSC4TrafficAutomataManager::Dispatch(std::uint32_t group, const tAutomataLocation& from,
                                                         const tAutomataLocation& to, std::uint32_t flags,
                                                         std::uint8_t type, const cGZPersistResourceKey& key,
                                                         std::uint8_t argument) {
    // 0x100112842 (i386 0x000cb9ae): pick the model, create the automaton, then route it (Dispatch(automaton) below).
    cGZPersistResourceKey modelKey = key;
    tExemplarData* exemplar = nullptr;
    if (modelKey.instance == 0) {
        tCellRect rect{};
        if (TranslateDispatchLocation(from, rect)) {   // no rect or no exemplar: create from the given key anyway
            exemplar = ChooseRandomExemplar(group, PopulateLayer::kLayerNone, rect.x0, rect.z0);
            if (exemplar) modelKey = exemplar->modelKey;
        }
    }
    IAutomataAutomaton* automaton = CreateAutomatonInternal(group, flags, modelKey, exemplar, argument);
    if (!automaton) return nullptr;
    AddAutomaton(automaton);
    const bool dispatched = Dispatch(automaton, from, to, flags, type);
    if (!dispatched) {
        automaton->Release();
        RemoveAutomaton(automaton, true);
        return nullptr;
    }
    if (IsActive()) { automaton->Release(); return automaton; }
    if (automaton->CheckAutomataFlag(0x80)) { automaton->Release(); return automaton; }
    automaton->SetVisible(false);
    automaton->Release();
    return automaton;
}

bool cSC4TrafficAutomataManager::Dispatch(IAutomataAutomaton* automaton, const tAutomataLocation& from,
                                          const tAutomataLocation& to, std::uint32_t flags, std::uint8_t type) {
    // i386 0x000ce2f6 (dispatch.md 4.2.1): route the automaton from `from` (or, when that does not convert, from its own
    // cell) to `to` with a fresh path finder of the traffic simulator, then place it on the first road of the route.
    // `type` is the route's minimum length (0 for a new automaton, 2 for a re-target).
    if (!automaton) return false;
    tCellRect start{};
    if (!TranslateDispatchLocation(from, start)) {
        float position[3] = {0.0f, 0.0f, 0.0f};
        automaton->GetPosition(position);
        const int cellX = FloorIdiomImpl(position[0] * 0.0625f);
        const int cellZ = FloorIdiomImpl(position[2] * 0.0625f);
        IAutomataManagerHost* host = AutomataManagerHost();
        if (!host || cellX < 0) return false;
        const int cells = host->CityCellCount();   // the original asks the city's width (0x174) and depth (0x178): square
        if (cells <= cellX || cellZ < 0 || cells <= cellZ) return false;
        start.x0 = start.x1 = cellX;
        start.z0 = start.z1 = cellZ;
    }
    tCellRect end{};
    if (!TranslateDispatchLocation(to, end)) return false;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficSimulatorApi* simulator = trafficSimulator_ ? trafficSimulator_ : (host ? host->TrafficSimulator() : nullptr);
    cISC4PathFinder* finder = simulator ? simulator->CreatePathFinder() : nullptr;
    if (!finder) return false;
    ITrafficAutomataAutomaton* traffic = host ? host->AsTrafficAutomaton(automaton) : nullptr;
    if (!IsTrafficAutomaton(automaton) || !traffic) return false;   // quirk: the path finder is not released here
    automaton->SetAutomataFlag(flags, true);
    finder->SetStartRect({start.x0, start.z0, start.x1, start.z1});
    finder->SetTravelTypeFlag(static_cast<std::uint16_t>(1u << (defaultPathType_ & 31)), true);
    finder->SetTrafficDensity(0);
    finder->SetFlag(1);
    finder->SetFlag(2);
    finder->SetFlag(0x10);
    finder->SetTripDestinationFilter(3);
    std::deque<RouteData>* route = traffic->RouteDeque();
    finder->SetRouteInfo(route);
    finder->SetEndRect({end.x0, end.z0, end.x1, end.z1});
    automaton->SetAutomataFlag(4, false);
    bool placed = false;
    const int found = finder->FindPath();
    static const bool trace = std::getenv("SC4_DISPATCHDEBUG") != nullptr;
    if (trace)
        std::fprintf(stderr, "dispatch route: %d,%d..%d,%d -> %d,%d..%d,%d: found %d, %zu cells, last %d,%d\n", start.x0, start.z0, start.x1,
                     start.z1, end.x0, end.z0, end.x1, end.z1, found, route ? route->size() : 0u,
                     route && !route->empty() ? route->back().x : -1, route && !route->empty() ? route->back().z : -1);
    if (found == 1 && route && type <= route->size() && traffic->BeginRoute(false)) {
        automaton->SetAutomataFlag(0x40, true);
        automaton->SetAutomataFlag(0x2000, false);
        automaton->SetAutomataFlag(0x100, false);
        automaton->SetAutomataFlag(0x200, false);
        automaton->SetAutomataFlag(0x20, false);
        traffic->ReturnToDefaultSpeed();
        cS3DVector3 target{};
        if (TranslateDispatchLocation(to, target)) {
            cISC4Occupant* source = from.kind == kLocationOccupant && from.occupant && host ? host->AsCityOccupant(from.occupant) : nullptr;
            traffic->HandleDispatched(target, source);
        }
        placed = true;
    }
    finder->Release();
    return placed;
}

// i386 0x000ced18: with flag 0x2000 or 0x20000 the base's random point; otherwise a random network occupant of the group's
// network kinds (0x80 for 0x4208 / 0x4217, 0x100 for the el train, 0x200 for the monorail, 2 for the other trains, 0xc49 for
// the road vehicles) between `minDistance` and the clamped `maxDistance` of the origin's lot (or cell): the out point is that
// occupant's cell centre at the occupant's altitude. The distances are world units, handed to the map as cells (/ 16).
// `velocity` is not read.
bool cSC4TrafficAutomataManager::GetRandomCreationPoint(std::uint32_t group, const cS3DVector3& origin,
                                                        float minDistance, float maxDistance, cS3DVector3& out,
                                                        std::uint32_t flags, const cS3DVector3* velocity) {
    if ((flags & 0x22000u) != 0)
        return cSC4AutomataManager::GetRandomCreationPoint(group, origin, minDistance, maxDistance, out, flags, velocity);
    if (!CanCreateGroup(group)) return false;
    std::uint32_t networkFlags = 0xc49;
    if (group == 0x4208 || group == 0x4217) {
        networkFlags = 0x80;
    } else if (group - 0x422cu < 2u) {
        networkFlags = 0x100;
    } else if (group - 0x422eu < 2u) {
        networkFlags = 0x200;
    } else if (group == 0x4005 || group == 0x4201 || group == 0x4203 || group == 0x4215 || group == 0x4216 || group == 0x4230 ||
               group == 0x4233) {
        networkFlags = 2;
    }
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (!host) return false;
    int cellX = 0, cellZ = 0;
    host->WorldToCell(origin.x, origin.z, cellX, cellZ);
    SC4RectInt32 rect;
    if (!host->LotCellRectAt(cellX, cellZ, rect)) {
        rect.x0 = rect.x1 = cellX;
        rect.z0 = rect.z1 = cellZ;
    }
    const float span = static_cast<float>(host->CityCellCount()) * host->CellSize();
    float limit = minDistance;
    if (minDistance <= maxDistance) limit = maxDistance <= span ? maxDistance : span;
    std::vector<ITrafficNetworkMapOccupant*> roads;
    if (!host->SurroundingRoads(roads, rect, static_cast<int>(limit * 0.0625f), static_cast<int>(minDistance * 0.0625f), networkFlags))
        return false;
    bool found = false;
    if (!roads.empty()) {
        ITrafficNetworkMapOccupant* road = roads[Random().RandomUint32Uniform(static_cast<std::uint32_t>(roads.size()))];
        if (road) {
            found = true;
            std::uint32_t roadX = 0, roadZ = 0;
            road->GetOccupiedCell(roadX, roadZ);
            float x = 0.0f, z = 0.0f;
            host->CellToWorld(static_cast<int>(roadX), static_cast<int>(roadZ), x, z);
            out.x = x + host->CellSize() * 0.5f;   // cSC4City::CellCenterToPosition
            out.z = z + host->CellSize() * 0.5f;
            out.y = road->GetAltitude(out.x, out.z);
        }
    }
    for (ITrafficNetworkMapOccupant* road : roads)
        if (road) road->Release();
    return found;
}

// ---- per-kind queries --------------------------------------------------------------------------------------------------
bool cSC4TrafficAutomataManager::IsTrafficAutomaton(IAutomataAutomaton* automaton) const {
    // 0x100112d36
    if (!automaton) return false;
    IAutomataOccupant* occupant = automaton->Occupant();
    if (!occupant) return false;
    const std::uint32_t type = occupant->GetType();
    return type == kTrafficOccupantType || type == kTrainOccupantType;
}

bool cSC4TrafficAutomataManager::IsTrainGroup(std::uint32_t group) const {
    // 0x100112812: the 64-bit mask at 0x100a163?? covers groups 0x4201..0x4233; 0x4005 is the extra train group.
    constexpr std::uint64_t kTrainGroupMask = 0x0004f80000700085ull;
    if (group >= 0x4201 && group - 0x4201 <= 0x32 && ((kTrainGroupMask >> ((group - 0x4201) & 63)) & 1) != 0)
        return true;
    return group == kTrainGroupFixed;
}

int cSC4TrafficAutomataManager::GetDefaultPathType(ITrafficAutomataAutomaton* automaton) const {
    // 0x100115fa0
    if (!automaton || !automaton->IsTrain()) return static_cast<int>(defaultPathType_);
    IAutomataOccupant* occupant = automaton->Occupant();
    if (!occupant) return 7;
    if (occupant->IsOccupantGroup(0x422f) || occupant->IsOccupantGroup(0x422e)) return 7;
    if (occupant->IsOccupantGroup(0x422d) || occupant->IsOccupantGroup(0x422c)) return 6;
    if (occupant->IsOccupantGroup(0x4208)) return 4;
    return occupant->IsOccupantGroup(0x4217) ? 5 : 3;
}

int cSC4TrafficAutomataManager::GetPathTypeForLayer(PopulateLayer layer) const {
    // 0x100114f92
    const std::uint32_t value = static_cast<std::uint32_t>(layer);
    const std::uint32_t index = value - 4;
    if (index < 7 && ((0x67u >> (index & 31)) & 1) != 0) return static_cast<int>(kPathTypeTable[index]);
    return static_cast<int>(defaultPathType_);
}

std::uint32_t cSC4TrafficAutomataManager::GetAutomataGroupForLayer(PopulateLayer layer) const {
    // 0x100114fbe
    const std::uint32_t value = static_cast<std::uint32_t>(layer);
    const std::uint32_t index = value - 2;
    if (index < 9 && ((0x1dfu >> (index & 31)) & 1) != 0) return kAutomataGroupTable[index];
    return DefaultGroup();
}

bool cSC4TrafficAutomataManager::IsLayerVisible(std::uint32_t layer) {
    // i386 0x000ca21a: the view level (above ground for every layer but the subway's 6, underground for 6)
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    IAutomataViewUtilities* view = host ? host->ViewUtilities() : nullptr;
    if (!view) return false;
    const int level = view->ViewLevel();
    if (layer >= 11) return false;
    if (((0x7beu >> (layer & 31)) & 1) != 0) return level == 1;
    if (layer == 6) return level == 2;
    return false;
}

float cSC4TrafficAutomataManager::GetMaxAutosPerSecond(PopulateLayer layer) {
    // 0x10011548c: the pointer table at 0x100a752d0.
    AutomataTuningGlobals& tuning = AutomataTuning();
    const std::uint32_t index = static_cast<std::uint32_t>(layer) - 2;
    switch (index) {
        case 0: return tuning.f218f8;
        case 1: return tuning.f21970;
        case 2:
        case 4:
        case 7:
        case 8: return tuning.f21948;
        case 3: return tuning.f21920;
        case 5:
        case 6: return tuning.f218d0;
        default: return tuning.f218d0;
    }
}

cSC4ResponseCurve& cSC4TrafficAutomataManager::GetEdgeDensityCurve(PopulateLayer layer) {
    // 0x100115462: the pointer table at 0x100a75280.
    AutomataTuningGlobals& tuning = AutomataTuning();
    switch (static_cast<std::uint32_t>(layer) - 2) {
        case 0: return tuning.f218d8;
        case 1: return tuning.f21950;
        case 2:
        case 4:
        case 7:
        case 8: return tuning.f21928;
        case 3: return tuning.f21900;
        case 5:
        case 6: return tuning.f218b0;
        default: return tuning.f218b0;
    }
}

double cSC4TrafficAutomataManager::GetEdgeDensityMultiplier(PopulateLayer layer) {
    // i386 0x000cab6e: the layer's curve at the city's residential population (automata per hour), per second, times the
    // 24 hour clock's time magnification.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (!host) return 0.0;
    const int population = host->ResidentialPopulation();
    const float magnification = host->ClockTimeMagnification();
    cSC4ResponseCurve& curve = GetEdgeDensityCurve(layer);
    const float value = curve.GetOutputValue(static_cast<float>(population));
    return static_cast<double>(value * 0.00027777778f * magnification);
}

float cSC4TrafficAutomataManager::GetCommotionMultiplier(ITrafficNetworkMapOccupant* occupant, PopulateLayer layer) {
    // Windows 0x0054d630: less traffic where attractors (a fire, a riot, a parade) pull: 1 - commotion * 0.01, held in 0..0.5.
    (void)layer;
    if (LoadedFlag() == 0) return 1.0f;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (!host) return 1.0f;
    float value = 1.0f - host->AttractionCommotion(occupant) * 0.01f;   // Windows 0x0054d630 multiplies by 0.01f
    if (value < 0.0f) value = 0.0f;
    if (value > 0.5f) value = 0.5f;
    return value;
}

void cSC4TrafficAutomataManager::GetEdgeDensity(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                PopulateLayer layer, float clockMultiplier, float (*weights)[4]) {
    // 0x100115196
    if (!weights) return;
    const std::uint32_t value = static_cast<std::uint32_t>(layer);
    std::uint32_t networkType = value;
    switch (value) {
        case 1: networkType = defaultNetworkType_; break;
        case 2:
        case 5:
        case 6: networkType = value; break;
        case 3: networkType = 4; break;
        case 4: networkType = 3; break;
        case 7:
        case 8:
            GetOccupantTripEdgeDensity(occupant, tile, clockMultiplier, weights);
            return;
        case 9: networkType = 7; break;
        case 10: networkType = 8; break;
        default:
            std::memset(weights, 0, 16 * sizeof(float));
            return;
    }
    if (!occupant || !trafficSimulator_) {
        std::memset(weights, 0, 16 * sizeof(float));
        return;
    }
    // i386 0x000cb5da: the scale is GetCommotionMultiplier (vslot 0x174), not the max autos per second.
    const float commotion = GetCommotionMultiplier(occupant, layer);
    SC4CellRect rect{};
    occupant->AsOccupant()->GetBoundingCityCells(rect);
    bool mirrored = false;
    float multiplier = clockMultiplier;
    if (multiplier < 0.0f) {
        multiplier = -multiplier;
        mirrored = true;
    }
    const std::uint16_t* table =
        trafficSimulator_->GetEdgeCountTable(occupant, static_cast<unsigned>(rect.x0), static_cast<unsigned>(rect.z0),
                                             networkType, mirrored);
    if (!table) {
        std::memset(weights, 0, 16 * sizeof(float));
        return;
    }
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            weights[row][column] = static_cast<float>(table[row * 4 + column]) * multiplier * commotion;
        }
    }
}

void cSC4TrafficAutomataManager::GetOccupantTripEdgeDensity(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                            float multiplier, float (*weights)[4]) {
    // 0x100115310 / i386 0x000ca46a: scaled by GetCommotionMultiplier(occupant, layer 7).
    if (!tile || !weights) return;
    const float commotion = GetCommotionMultiplier(occupant, PopulateLayer::kLayer7);
    if (multiplier >= 0.0f) {
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column)
                weights[row][column] =
                    static_cast<float>(tile->distribution[row][column]) * multiplier * commotion;
    } else {
        // The original walks the table transposed with stride 8 bytes (column, row) and negates the product.
        for (int row = 0; row < 4; ++row)
            for (int column = 0; column < 4; ++column)
                weights[row][column] =
                    -(static_cast<float>(tile->distribution[column][row]) * multiplier * commotion);
    }
}

namespace {
eNetworkType CarRoadPiece(ITrafficNetworkMapOccupant* occupant) {
    for (const auto type : {kNetworkHighway, kNetworkGroundHighway, kNetworkAvenue, kNetworkRoad,
                            kNetworkOneWayRoad, kNetworkDirtRoad, kNetworkStreet})
        if (occupant->IsOfType(type)) return type;
    return kNetworkRoad;
}
}  // namespace

int cSC4TrafficAutomataManager::ChooseNetworkTypeForPathType(ITrafficNetworkMapOccupant* occupant,
                                                             std::uint32_t pathType) {
    // 0x100114de4
    if (!occupant) return -1;
    if (pathType - 1 < 2) {
        if (pathType == 1 && AutomataTuning().useRoadTypeForCarDensity) {
            const auto type = CarRoadPiece(occupant);
            if (type == kNetworkHighway || type == kNetworkGroundHighway) return kNetworkHighway;
            // Avenues keep the road curve so main roads do not look emptier.
            return type == kNetworkStreet ? kNetworkStreet : kNetworkRoad;
        }
        if (occupant->HasNetworkFlag(2)) return 2;
        if (occupant->HasNetworkFlag(6)) return 6;
        if (occupant->HasNetworkFlag(0)) return 0;
        return occupant->HasNetworkFlag(3) ? 3 : -1;
    }
    if (pathType == 3) return occupant->HasNetworkFlag(1) ? 1 : -1;
    if (pathType == 4) return occupant->HasNetworkFlag(7) ? 7 : -1;
    return -1;
}

// ---- layer population --------------------------------------------------------------------------------------------------
void cSC4TrafficAutomataManager::AdvanceLayer() {
    // 0x100113054..0x100113094: start at the first node, step forward (wrapping) and skip the layers the tuning mask
    // disables; a one-entry list is used unconditionally. The original can loop forever when no bit matches - guard it.
    if (layerUpdates_.empty()) return;
    if (!currentLayerValid_) {
        currentLayer_ = layerUpdates_.begin();
        currentLayerValid_ = true;
    }
    const std::uint32_t mask = AutomataTuning().f21aac;
    for (std::size_t guard = 0; guard <= layerUpdates_.size(); ++guard) {
        ++currentLayer_;
        if (currentLayer_ == layerUpdates_.end()) currentLayer_ = layerUpdates_.begin();
        const std::uint32_t layer = currentLayer_->layer;
        if (layerUpdates_.size() == 1) return;
        if (((mask >> (layer & 31)) & 1) != 0) return;
    }
}

void cSC4TrafficAutomataManager::PopulateVisibleArea(float deltaMilliseconds) {
    // 0x100112f76: the layer rotation, the visible-rect sweep, the clock gate and the per-layer dispatch.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!network || layerUpdates_.empty()) return;
    if (AutomataTuning().f21aac == 0) return;
    for (tTrafficLayerUpdate& update : layerUpdates_) update.elapsed += deltaMilliseconds;
    int rect[4] = {0, 0, -1, -1};
    network->GetVisibleCellRect(rect);
    // The sweep stays inside the rectangle the automata are kept by. The original reads both from view state that the same camera
    // messages refresh (the map's visible cells here, the manager's view rectangle in IsAutomatonOnscreen), so both stand still
    // during a scroll; a car spawned outside the manager's rectangle would be removed as off screen on its first tick.
    rect[0] = std::max(rect[0], static_cast<int>(std::floor(ViewRect(0) / 16.0f)));
    rect[1] = std::max(rect[1], static_cast<int>(std::floor(ViewRect(1) / 16.0f)));
    rect[2] = std::min(rect[2], static_cast<int>(std::floor(ViewRect(2) / 16.0f)));
    rect[3] = std::min(rect[3], static_cast<int>(std::floor(ViewRect(3) / 16.0f)));
    if (!currentLayerValid_ || currentCellX_ < 0) {
        AdvanceLayer();
        if (!currentLayerValid_) return;
        currentCellX_ = rect[0];
        currentCellZ_ = rect[1];
    } else {
        currentCellX_ = std::max(currentCellX_, rect[0]);
        currentCellZ_ = std::max(currentCellZ_, rect[1]);
    }
    const std::uint32_t layer = currentLayer_->layer;
    if (layer > 10 || !IsLayerVisible(layer)) {
        currentCellX_ = -1;
        currentCellZ_ = -1;
        currentLayer_->elapsed = 0.0f;
        return;
    }
    const float clockMultiplier = GetClockMultiplier(static_cast<PopulateLayer>(layer));
    if (std::fabs(clockMultiplier) < 0.001f) {
        currentCellX_ = -1;
        currentCellZ_ = -1;
        currentLayer_->elapsed = 0.0f;
        return;
    }
    cRZTimer timer(cRZTimer::kMilliseconds);
    timer.Start();
    float elapsedSeconds = 0.0f;
    // After each cell, 5 ms on: the stored cursor moves past the cell (to the next row's start after a row's last cell) and the
    // pass resumes there on the next call (0x100113242). The original also moves Z on after a timeout mid-row, skipping the
    // rest of that row and the start of the next; here the pass covers every cell of the rectangle once.
    const auto outOfTime = [&](int x, int z) {
        timer.GetElapsedTimeFloat(elapsedSeconds);
        if (elapsedSeconds < 5.0f) return false;
        currentCellX_ = x < rect[2] ? x + 1 : rect[0];
        currentCellZ_ = x < rect[2] ? z : z + 1;
        return true;
    };
    if ((layer - 1 < 3) || layer == 7) {
        for (tTrafficLayerUpdate& update : layerUpdates_)   // the city's clock stands still during the pass
            if (update.layer != 8) update.clockMultiplier = GetClockMultiplier(static_cast<PopulateLayer>(update.layer));
        for (int z = currentCellZ_; z <= rect[3]; ++z) {
            for (int x = currentCellX_; x <= rect[2]; ++x) {
                for (TrafficTileInfo* tile = network->GetFirstTileInfoAtCell(x, z); tile; tile = tile->next)
                    PopulateNetworkOccupant(tile->occupant, tile, x, z, layerUpdates_.front().elapsed);   // i386 0x000cc65a: the FRONT layer's time
                if (outOfTime(x, z)) return;
            }
            currentCellX_ = rect[0];
        }
    } else if (layer == 8) {
        if (!PopulateCrimeLayer(clockMultiplier)) return;
    } else {
        const double densityMultiplier = GetEdgeDensityMultiplier(static_cast<PopulateLayer>(layer));
        for (int z = currentCellZ_; z <= rect[3]; ++z) {
            for (int x = currentCellX_; x <= rect[2]; ++x) {
                for (TrafficTileInfo* tile = network->GetFirstTileInfoAtCell(x, z); tile; tile = tile->next)
                    PopulateNetworkOccupant(tile->occupant, tile, static_cast<PopulateLayer>(layer), x, z,
                                            clockMultiplier, densityMultiplier);
                if (outOfTime(x, z)) return;
            }
            currentCellX_ = rect[0];
        }
    }
    currentCellX_ = -1;
    currentCellZ_ = -1;
    currentLayer_->elapsed = 0.0f;
}

namespace {
// SC4_TRAINSPAWN: the train layers' populate pass, summed per layer over 5 s of real time: the tiles passed, the tiles with
// any edge density, the edges a train may enter by (no connection behind them, or off screen), and what became of each try.
struct TrainSpawnTrace {
    double tiles = 0, dense = 0, weight = 0, edges = 0, tries = 0, reasons[9] = {};
    double longestWaited = 0, itsInterval = 0, shortestInterval = 0;   // seconds, of the tries still waiting
    double clock = 0, densityMultiplier = 0, maxAutos = 0;             // the last pass's inputs
};
TrainSpawnTrace g_trainTrace[11];
bool TrainTraceOn() {
    static const bool on = std::getenv("SC4_TRAINSPAWN") != nullptr;
    return on;
}
void TrainTraceFlush() {
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5)) return;
    last = now;
    static const char* const kReasons[9] = {"spawned", "no path", "no lanes", "no density", "lane busy", "waiting", "no model", "not started", "train near"};
    for (int layer = 0; layer < 11; ++layer) {
        TrainSpawnTrace& t = g_trainTrace[layer];
        if (t.tiles == 0) continue;
        std::fprintf(stderr, "train spawn: layer %d tiles %.0f with density %.0f (sum %.1f) clock %.3f density x%.6f max %.4f/s entry edges %.0f tries %.0f:",
                     layer, t.tiles, t.dense, t.weight, t.clock, t.densityMultiplier, t.maxAutos, t.edges, t.tries);
        for (int r = 0; r < 9; ++r)
            if (t.reasons[r] != 0) std::fprintf(stderr, " %s %.0f", kReasons[r], t.reasons[r]);
        if (t.reasons[5] != 0)
            std::fprintf(stderr, "; longest wait %.1f s of %.1f s, shortest interval %.1f s", t.longestWaited, t.itsInterval, t.shortestInterval);
        std::fprintf(stderr, "\n");
        t = TrainSpawnTrace{};
    }
}
void TrainTraceReason(PopulateLayer layer, int reason) {
    const auto index = static_cast<std::uint32_t>(layer);
    if (TrainTraceOn() && index < 11) g_trainTrace[index].reasons[reason] += 1;
}
}  // namespace

void cSC4TrafficAutomataManager::PopulateNetworkOccupant(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                         PopulateLayer layer, int cellX, int cellZ,
                                                         float clockMultiplier, double densityMultiplier) {
    // 0x100113eae: the maybe-spawn sweep; MaybeSpawnAutomaton spawns through SpawnOnEdge. The original also ages a density (network
    // vslot 0xa0) by the automata count (0xb0) for each of the 16 edges; nothing in the port reads a train layer's density.
    if (!occupant || !tile) return;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!network) return;
    if ((effectManager_.GetPopulateFlags(cellX, cellZ) & 1) != 0) return;
    const float maxAutos = GetMaxAutosPerSecond(layer);
    const int pathType = GetPathTypeForLayer(layer);
    const float elapsed = currentLayerValid_ ? currentLayer_->elapsed * 0.001f : 0.0f;
    float weights[4][4] = {};
    GetEdgeDensity(occupant, tile, layer, clockMultiplier, weights);
    TrainSpawnTrace* trace = TrainTraceOn() && static_cast<std::uint32_t>(layer) < 11 ? &g_trainTrace[static_cast<std::uint32_t>(layer)] : nullptr;
    if (trace) {
        float sum = 0.0f;
        for (auto& row : weights)
            for (float v : row) sum += v;
        trace->tiles += 1;
        trace->clock = clockMultiplier;
        trace->densityMultiplier = densityMultiplier;
        trace->maxAutos = maxAutos;
        if (sum > 0.0f) trace->dense += 1;
        trace->weight += sum;
        TrainTraceFlush();
    }
    for (std::uint8_t entry = 0; entry < 4; ++entry) {
        for (std::uint8_t exit = 0; exit < 4; ++exit) {
            if (weights[entry][exit] <= 0.0f) continue;
            if (occupant->PathConnectionExists(static_cast<std::uint32_t>(pathType), entry, exit) &&
                !IsOffscreenEntryEdge(tile, cellX, cellZ, entry))
                continue;
            double spawn = static_cast<double>(maxAutos);
            const double scaled = static_cast<double>(weights[entry][exit]) * densityMultiplier;
            if (scaled <= static_cast<double>(maxAutos)) spawn = scaled;
            if (trace) {
                trace->edges += 1;
                trace->tries += 1;
            }
            MaybeSpawnAutomaton(occupant, tile, layer, elapsed, spawn, entry, exit, weights[entry][exit]);
        }
    }
}

// @ i386 0x000cd290: the car layers (1, 2, 3, 7). For path types 1 and 2 (travel types 1 and 0): the occupant's smoothed automata
// count, the summed edge densities of the layers on that path type, and the spawn-and-recall entry of the occupant's network type:
// below the curve's target (total density / the cell's capacity) an automaton is spawned on a layer and edge picked by weight, far
// above it one is recalled.
//   PARTIAL: the layer-2 clock factor (tuning +0x178) and the player-drive path (vslot 0x34 and tuning +0x170) are not
//   ported. The map test at 0x88 is IsIntersection: no car is spawned on an intersection tile.
namespace {
// SC4_SPAWNDEBUG: car spawn inputs per physical road type, summed over 5 s of real time: the summed edge density,
// the cell capacity, the curve's target and the smoothed and current automata counts of the occupants passed.
void TraceSpawnInputs(ITrafficNetworkMapOccupant* occupant, float total, float capacity, float desired, float smoothed, std::uint32_t count,
                      float f0, float f4) {
    static const bool trace = std::getenv("SC4_SPAWNDEBUG") != nullptr;
    if (!trace) return;
    struct Sum { double n = 0, total = 0, capacity = 0, desired = 0, smoothed = 0, count = 0, under = 0; float f0 = 0, f4 = 0; };
    static Sum sums[kNetworkTypeCount];
    static auto last = std::chrono::steady_clock::now();
    Sum& s = sums[CarRoadPiece(occupant)];
    s.n += 1; s.total += total; s.capacity += capacity; s.desired += desired; s.smoothed += smoothed; s.count += count;
    if (desired > 0.0f && smoothed / desired < f4) s.under += 1;
    s.f0 = f0; s.f4 = f4;
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(5)) return;
    last = now;
    for (std::uint32_t t = 0; t < kNetworkTypeCount; ++t) {
        Sum& v = sums[t];
        if (v.n == 0) continue;
        std::fprintf(stderr, "spawn: net %u passes %.0f total %.3f capacity %.2f desired %.3f smoothed %.3f count %.3f under %.0f%% (f0 %.2f f4 %.2f) piece\n",
                     t, v.n, v.total / v.n, v.capacity / v.n, v.desired / v.n, v.smoothed / v.n, v.count / v.n, 100.0 * v.under / v.n, v.f0, v.f4);
        v = Sum{};
    }
}
}  // namespace

void cSC4TrafficAutomataManager::PopulateNetworkOccupant(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                         int cellX, int cellZ, float elapsedMilliseconds) {
    static constexpr int kTravelTypeForPathType[3] = {-1, 1, 0};   // kTrafficSimNetworkType, path types 1 and 2
    if (!occupant || !tile) return;
    const std::uint32_t flags = effectManager_.GetPopulateFlags(cellX, cellZ);
    if (flags == 3) return;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!network) return;
    const float w = elapsedMilliseconds * 0.001f;
    for (std::uint32_t pathType = 1; pathType < 3; ++pathType) {
        const int travelType = kTravelTypeForPathType[pathType];
        const int networkType = ChooseNetworkTypeForPathType(occupant, pathType);
        if (travelType < 0 || networkType == -1) continue;
        float& smoothed = network->OccupantAutosPerSecond(occupant, pathType);
        smoothed = (static_cast<float>(network->OccupantAutomataCount(occupant, pathType)) * w + smoothed) / (w + 1.0f);
        struct LayerWeights { PopulateLayer layer; float weights[4][4]; float sum; };
        std::vector<LayerWeights> layers;
        layers.reserve(layerUpdates_.size());
        float total = 0.0f;
        for (const tTrafficLayerUpdate& update : layerUpdates_) {
            if (update.layer == 8) continue;
            const auto layer = static_cast<PopulateLayer>(update.layer);
            if (static_cast<std::uint32_t>(GetPathTypeForLayer(layer)) != pathType) continue;
            LayerWeights entry{layer, {}, 0.0f};
            float multiplier = update.clockMultiplier;
            if (static_cast<int>(layer) == 2) multiplier *= AutomataTuning().f21a7c;   // i386 sTuningParams +0x178
            GetEdgeDensity(occupant, tile, layer, multiplier, entry.weights);
            for (auto& row : entry.weights)
                for (float v : row) entry.sum += v;
            total += entry.sum;
            layers.push_back(entry);
        }
        // While the player drives (vslot 0x34 IsDrivingMode) a piece with no layer of this path type still populates.
        const bool driving = IsDrivingMode();
        if ((layers.empty() && !driving) || !trafficSimulator_) continue;
        const float capacity = trafficSimulator_->GetCapacity(travelType, cellX, cellZ);
        if (capacity == 0.0f) continue;
        auto& params = AutomataTuning().spawnRecall[networkType];
        float desired = params.curve.GetOutputValue(total / capacity);
        if (driving) desired = AutomataTuning().f21a74;   // i386 sTuningParams +0x170
        if (pathType == 1)
            TraceSpawnInputs(occupant, total, capacity, desired, smoothed,
                             network->OccupantAutomataCount(occupant, pathType), params.f0, params.f4);
        if (smoothed <= desired || (flags & 2) != 0) {
            if (!(desired > 0.0f && total > 0.01f && (flags & 1) == 0 && smoothed / desired < params.f4 &&
                  !network->OccupantIsIntersection(occupant) &&
                  Random().RandomDoubleUniform() < params.f0))
                continue;
            if (layers.empty()) {
                // Driving with no layer: the first connected entry / exit pair gets a layer-1 automaton.
                if (driving) {
                    bool spawned = false;
                    for (std::uint8_t from = 0; from < 4 && !spawned; ++from)
                        for (std::uint8_t to = 0; to < 4 && !spawned; ++to)
                            if (occupant->PathConnectionExists(pathType, from, to)) {
                                SpawnAutomaton(occupant, tile, static_cast<PopulateLayer>(1), from, to, 0.0f);
                                spawned = true;
                            }
                }
                continue;
            }
            float pick = static_cast<float>(Random().RandomDoubleRangeUniform(0.009999999776482582, static_cast<double>(total)));
            for (const LayerWeights& entry : layers) {
                pick -= entry.sum;
                if (pick > 0.0f) continue;
                float edge = static_cast<float>(Random().RandomDoubleRangeUniform(0.0, static_cast<double>(entry.sum)));
                bool spawned = false;
                for (std::uint8_t from = 0; from < 4 && !spawned; ++from)
                    for (std::uint8_t to = 0; to < 4 && !spawned; ++to) {
                        edge -= entry.weights[from][to];
                        if (edge <= 0.0f) {
                            SpawnAutomaton(occupant, tile, entry.layer, from, to, entry.weights[from][to]);
                            spawned = true;
                        }
                    }
                break;
            }
        } else if ((desired == 0.0f || params.fc + 1.0f < smoothed / desired) &&
                   Random().RandomDoubleUniform() < params.f8) {
            RecallAutomatonFromNetwork(tile, pathType);
        }
    }
}

// i386 0x000cfa2a / 0x000d0b70's shared body. The entry falls back to the opposite edge, then to any connected entry, then to the
// wildcard path; a random lane of the edge gives the path key. Gated (MaybeSpawnAutomaton) adds the elapsed time to the edge's
// accumulator and spawns only once it reaches the spawn interval (1 / density) and the lane is empty. The automaton starts at
// the path's first point, faded in, on a trip along it.
// The train layers (4, 5, 6, 9, 10) spawn nothing while any train is on a tile within two cells of the occupant (both entry
// points), and a train that MaybeSpawnAutomaton makes is told how many cars to pull: one per `f21a50` of the edge's density,
// within its kind's range. SpawnAutomaton makes nothing near the automaton the camera follows. Layers 7 and 8 get a random
// cell lifespan. A trip that starts on the edge sets the accumulator back to zero (StartTrip).
bool cSC4TrafficAutomataManager::SpawnOnEdge(ITrafficNetworkMapOccupant* occupant, PopulateLayer layer, std::uint8_t entry,
                                             std::uint8_t exit, bool gated, float elapsedSeconds, double density, float weight) {
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!occupant || !network) return false;
    const std::uint32_t pathType = static_cast<std::uint32_t>(GetPathTypeForLayer(layer));
    const std::uint32_t group = GetAutomataGroupForLayer(layer);
    std::uint8_t from = entry;
    if (!occupant->PathConnectionExists(pathType, from, exit)) {
        from = static_cast<std::uint8_t>((exit + 2) & 3);
        if (!occupant->PathConnectionExists(pathType, from, exit)) {
            int found = -1;
            for (std::uint8_t e = 0; e < 4; ++e)
                if (e != exit && occupant->PathConnectionExists(pathType, e, exit)) {
                    found = e;
                    break;
                }
            if (found < 0) {
                cS3DVector3 unused;
                if (!network->PathStart(occupant, (pathType << 24) | 0xff00u | exit, unused)) {
                    TrainTraceReason(layer, 1);
                    return false;
                }
                from = 0xff;
            } else {
                from = static_cast<std::uint8_t>(found);
            }
        }
    }
    const int lanes = network->LaneCount(occupant, pathType, from, exit);
    if (lanes <= 0) {
        TrainTraceReason(layer, 2);
        return false;
    }
    const std::uint32_t lane = lanes >= 2 ? (Random().RandomUint32Uniform(static_cast<std::uint32_t>(lanes)) & 0xffu) : 0u;
    const std::uint32_t key = (pathType << 24) | (lane << 16) | (static_cast<std::uint32_t>(from) << 8) | exit;
    if (gated) {
        if (density <= 0.0) {
            TrainTraceReason(layer, 3);
            return false;
        }
        float& accumulated = network->SpawnAccumulator(occupant, static_cast<std::uint32_t>(layer), pathType, from, exit);
        accumulated += elapsedSeconds;
        if (network->LaneAutomataCount(occupant, static_cast<std::uint32_t>(layer), key) != 0) {
            TrainTraceReason(layer, 4);
            return false;
        }
        if (static_cast<double>(accumulated) < 1.0 / density) {
            TrainTraceReason(layer, 5);
            if (TrainTraceOn() && static_cast<std::uint32_t>(layer) < 11) {
                TrainSpawnTrace& t = g_trainTrace[static_cast<std::uint32_t>(layer)];
                if (accumulated > t.longestWaited) { t.longestWaited = accumulated; t.itsInterval = 1.0 / density; }
                if (t.shortestInterval == 0 || 1.0 / density < t.shortestInterval) t.shortestInterval = 1.0 / density;
            }
            return false;
        }
    }
    const auto layerId = static_cast<std::uint32_t>(layer);
    if (layerId == 6 || layerId == 4 || layerId == 5 || layerId == 9 || layerId == 10) {
        SC4CellRect rect{};
        occupant->AsOccupant()->GetBoundingCityCells(rect);
        for (int x = static_cast<int>(rect.x0) - 2; x <= static_cast<int>(rect.x1) + 2; ++x)
            for (int z = static_cast<int>(rect.z0) - 2; z <= static_cast<int>(rect.z1) + 2; ++z)
                for (TrafficTileInfo* near = network->GetFirstTileInfoAtCell(x, z); near; near = near->next)
                    for (ITrafficNetworkMapAutomaton* there : near->automata)
                        if (there && there->IsTrain()) {
                            TrainTraceReason(layer, 8);
                            return false;
                        }
    }
    cS3DVector3 start{};
    network->PathStart(occupant, key, start);
    if (!gated) {
        // SpawnAutomaton (i386 0x000d0b70) makes nothing within twice the radius of the automaton the camera follows
        if (IAutomataAutomaton* followed = CameraFollowTarget()) {
            float p[3] = {0.0f, 0.0f, 0.0f};
            followed->GetPosition(p);
            const float dx = p[0] - start.x, dy = p[1] - start.y, dz = p[2] - start.z;
            const float radius = followed->GetRadius();
            if (std::sqrt(dx * dx + dy * dy + dz * dz) < radius + radius) return false;
        }
    }
    cGZPersistResourceKey model;
    ChooseRandomModel(group, occupant, layer, model);
    if (model.instance == 0) {
        TrainTraceReason(layer, 6);
        return false;
    }
    IAutomataAutomaton* automaton = CreateAutomaton(group, start, 2, model, nullptr, 0, nullptr);
    ITrafficAutomataAutomaton* traffic = automaton && host ? host->AsTrafficAutomaton(automaton) : nullptr;
    if (!traffic) {
        TrainTraceReason(layer, 7);
        return false;
    }
    traffic->SetPopulateLayer(static_cast<std::uint32_t>(layer));
    if (!traffic->StartTrip(occupant, key, false)) {
        RemoveAutomaton(automaton, true);
        TrainTraceReason(layer, 7);
        return false;
    }
    TrainTraceReason(layer, 0);
    automaton->SetOpacity(0.0f, 0.0f);
    automaton->SetOpacity(1.0f, AutomataTuning().f219b4);
    if (layerId - 7u < 2u) {   // layers 7 and 8: a random cell lifespan from the tuning's range
        const AutomataTuningGlobals& tuning = AutomataTuning();
        traffic->SetCellLifespan(static_cast<std::uint8_t>(Random().RandomSint32RangeUniform(tuning.f2188c, tuning.f21890)));
    }
    if (gated && IsTrainSpawnGroup(group)) {
        const AutomataTuningGlobals& tuning = AutomataTuning();
        const int wanted = FloorIdiomImpl(weight / static_cast<float>(tuning.f21a50));
        const bool freight = group == 0x4216 || group == 0x4230 || group == 0x4233;
        const int lo = freight ? tuning.f21a42 : tuning.f21a44, hi = freight ? tuning.f21a43 : tuning.f21a45;
        int cars = lo;
        if (lo <= wanted) cars = hi < wanted ? hi : wanted;
        traffic->SetDesiredNumCars(static_cast<std::uint8_t>(cars));
    }
    if (pathType == defaultPathType_) ++spawned_;
    return true;
}

bool cSC4TrafficAutomataManager::MaybeSpawnAutomaton(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                     PopulateLayer layer, float elapsedSeconds, double density,
                                                     std::uint8_t entry, std::uint8_t exit, float weight) {
    // @ i386 0x000cfa2a
    (void)tile;
    return SpawnOnEdge(occupant, layer, entry, exit, true, elapsedSeconds, density, weight);
}

void cSC4TrafficAutomataManager::SpawnAutomaton(ITrafficNetworkMapOccupant* occupant, TrafficTileInfo* tile,
                                                PopulateLayer layer, std::uint8_t entry, std::uint8_t exit,
                                                float weight) {
    // @ i386 0x000d0b70
    (void)tile;
    (void)weight;
    SpawnOnEdge(occupant, layer, entry, exit, false, 0.0f, 0.0, weight);
}

ITrafficAutomataAutomaton* cSC4TrafficAutomataManager::SpawnOccupantAutomaton(ITrafficNetworkMapOccupant* occupant,
                                                                              int param2, std::uint32_t group,
                                                                              std::uint32_t flags, bool param5,
                                                                              int pathType) {
    // 0x100114fea (i386 0x000cf83a): a response automaton on a random path of the occupant. `param2` becomes its cell lifespan,
    // `param5` picks populate layer 7 for the model choice (else 0) and a zero `pathType` means the default path type. The path
    // key comes from the piece's GetRandomPathWildcard(type, any entry, any exit) and the automaton starts at the first point of
    // that path; only groups 0x4001 / 0x4002 keep the chosen model, every other group is made with its own default. A traffic
    // automaton goes to layer 7 and starts its trip on the key; one that cannot is removed.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!occupant || !network || !occupant->GetPathInfo()) return nullptr;
    if (pathType == 0) pathType = static_cast<int>(defaultPathType_);
    std::uint32_t key = 0;
    network->RandomPathKey(occupant, static_cast<std::uint32_t>(pathType), &Random(), key);
    cS3DVector3 start{};
    network->PathStart(occupant, key, start);
    cGZPersistResourceKey model;
    ChooseRandomModel(group, occupant, static_cast<PopulateLayer>(param5 ? 7 : 0), model);
    if (model.instance == 0) return nullptr;
    if (group - 0x4001u > 1u) model = cGZPersistResourceKey{};
    IAutomataAutomaton* automaton = CreateAutomaton(group, start, flags, model, nullptr, 0, nullptr);
    if (!automaton) return nullptr;
    if (IsTrafficAutomaton(automaton)) {
        ITrafficAutomataAutomaton* traffic = host->AsTrafficAutomaton(automaton);
        if (traffic) {
            traffic->SetPopulateLayer(7);
            if (traffic->StartTrip(occupant, key, false)) {
                traffic->SetCellLifespan(static_cast<std::uint8_t>(param2));
                return traffic;
            }
        }
    }
    RemoveAutomaton(automaton, true);
    return nullptr;
}

void cSC4TrafficAutomataManager::RecallAutomatonFromNetwork(TrafficTileInfo* tile, std::uint32_t pathType) {
    // 0x100114c6e (Windows 0x005539a0): every automaton of the tile list with this path type, self controlling, without the flags
    // below and more than 95 % opaque; one of them, by the manager's generator, fades out.
    if (!tile) return;
    std::vector<ITrafficAutomatonPeer*> candidates;
    for (ITrafficNetworkMapAutomaton* raw : tile->automata) {
        auto* automaton = static_cast<ITrafficAutomatonPeer*>(raw);   // every automaton in a tile list is one
        if (((automaton->GetPathKey() >> 24) & 0xf) != pathType) continue;
        if (!automaton->CheckAutomataFlag(2)) continue;
        if (automaton->CheckAutomataFlag(0x200000)) continue;
        if (automaton->CheckAutomataFlag(0x80)) continue;
        if (automaton->CheckAutomataFlag(0x2000000)) continue;
        if (automaton->GetOpacity() <= 0.95f) continue;
        candidates.push_back(automaton);
    }
    if (candidates.empty()) return;
    const std::uint32_t pick = Random().RandomUint32Uniform(static_cast<std::uint32_t>(candidates.size()));
    // port: for TakeRecalledInView; read before the car goes (the test fakes are no occupant)
    float at[3] = {0.0f, 0.0f, 0.0f};
    cISC4Occupant* car = candidates[pick]->MapOccupantOfAutomaton();
    if (car) car->GetPosition(at);
    const bool inView = car && IsInView(at);
    const bool taken = !candidates[pick]->IsRemoved();   // one already fading may be picked again: counted once
    candidates[pick]->Remove(false);
    if (taken && pathType == defaultPathType_) {
        ++recalled_;
        if (inView) ++recalledInView_;
    }
}

bool cSC4TrafficAutomataManager::IsOffscreenEntryEdge(TrafficTileInfo* tile, int cellX, int cellZ,
                                                      std::uint8_t entry) {
    // 0x100114162: the four jump-table bodies bump the cell, then the visible-rect and network-flag tests run.
    (void)tile;   // the original does not use its tile argument either
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!network) return true;
    int rect[4] = {0, 0, 0, 0};
    network->GetVisibleCellRect(rect);
    switch (entry) {
        case 0: ++cellX; break;
        case 1: ++cellZ; break;
        case 2: ++cellX; break;
        case 3: ++cellZ; break;
        default: break;
    }
    if (cellX < rect[0] || cellZ < rect[1] || cellX > rect[2] || cellZ > rect[3]) return true;
    TrafficTileInfo* info = network->GetTileInfoAtCell(cellX, cellZ);
    if (!info || !info->occupant) return true;
    return !info->occupant->HasNetworkFlag(0x200000);
}

// Mac i386 0x000ccc60: every crime incident in view whose figures are not out yet gets them on its cell's network tile (or the
// first of the eight cells around it that has one). The pass gives up after 5 ms and answers false, so the layer is taken up
// again on the next tick.
bool cSC4TrafficAutomataManager::PopulateCrimeLayer(float clockMultiplier) {
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!network) return true;
    std::vector<ITrafficNetworkManagerApi::CrimeIncidentCell> incidents;
    if (!network->CrimeIncidents(incidents)) return true;
    static constexpr int kAround[8][2] = {{0, -1}, {-1, 0}, {-1, 1}, {-1, 1}, {0, 1}, {1, 0}, {1, -1}, {1, -1}};   // 0x00843f00
    int rect[4] = {0, 0, -1, -1};
    network->GetVisibleCellRect(rect);
    cRZTimer budget(cRZTimer::kMilliseconds);
    budget.Start();
    for (std::uint32_t i = 0; i < incidents.size(); ++i) {
        const auto& incident = incidents[i];
        if (!incident.visualsCreated && rect[0] <= incident.x && rect[1] <= incident.z && incident.x <= rect[2] && incident.z <= rect[3]) {
            TrafficTileInfo* tile = network->GetTileInfoAtCell(incident.x, incident.z);
            for (int n = 0; !tile && n < 8; ++n) tile = network->GetTileInfoAtCell(incident.x + kAround[n][0], incident.z + kAround[n][1]);
            if (tile && tile->occupant) {
                std::uint32_t sameCell = 0;
                for (const auto& other : incidents)
                    if (other.x == incident.x && other.z == incident.z) ++sameCell;
                if (PopulateNetworkOccupantForCrimeLayer(tile->occupant, tile, clockMultiplier, sameCell, incident.typeId))
                    network->SetCrimeVisualsCreated(i, true);
            }
        }
        float elapsed = 0.0f;
        budget.GetElapsedTimeFloat(elapsed);
        if (5.0f <= elapsed) return false;
    }
    return true;
}

// Mac i386 0x000cf606: the tile wants (incidents on the cell) x tuning x clock x the manager's crime multiplier figures of the
// crime layer (8); surplus ones leave, and while it is short one more starts on a random path of the tile: a model of the crime
// type's kind (any crime's when the type has none), group 0x4102.
bool cSC4TrafficAutomataManager::PopulateNetworkOccupantForCrimeLayer(ITrafficNetworkMapOccupant* occupant,
                                                                      TrafficTileInfo* tile, float density,
                                                                      std::uint32_t incidentCount, std::uint32_t crimeType) {
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    if (!occupant || !tile || !network) return false;
    constexpr std::uint32_t kCrimeLayer = static_cast<std::uint32_t>(PopulateLayer::kLayer8), kCrimeGroup = 0x4102;
    const float wanted = static_cast<float>(incidentCount) * AutomataTuning().f21a3c * density * crimeLayerMultiplier_;
    float have = 0.0f;
    const float limit = 1.0f + wanted;
    std::vector<ITrafficNetworkMapAutomaton*> surplus;
    for (ITrafficNetworkMapAutomaton* automaton : tile->automata) {
        if (!automaton || automaton->PathTypeWord() != kCrimeLayer) continue;
        have += 1.0f;
        if (limit < have) surplus.push_back(automaton);
    }
    for (ITrafficNetworkMapAutomaton* automaton : surplus) static_cast<ITrafficAutomatonPeer*>(automaton)->Remove(false);
    if (!(have < wanted)) return false;
    std::uint32_t key = 0;
    cS3DVector3 start{};
    if (!network->RandomPathPoint(occupant, defaultPathType_, &Random(), key, start)) return false;
    tExemplarData* exemplar = ChooseExemplarByCrimeType(DefaultGroup(), crimeType, PopulateLayer::kLayer8);
    if (!exemplar) exemplar = ChooseExemplarByCrimeType(DefaultGroup(), 1, PopulateLayer::kLayer8);
    static const bool trace = std::getenv("SC4_CRIMEDEBUG") != nullptr;
    if (!exemplar) {
        if (trace) std::fprintf(stderr, "crime layer: type %u at (%.0f, %.0f): no figure for it\n", crimeType, start.x, start.z);
        return false;
    }
    IAutomataAutomaton* automaton = CreateAutomaton(kCrimeGroup, start, 2, exemplar->modelKey, nullptr, 0, nullptr);
    ITrafficAutomataAutomaton* traffic = automaton && host ? host->AsTrafficAutomaton(automaton) : nullptr;
    if (trace)
        std::fprintf(stderr, "crime layer: type %u at (%.0f, %.0f): %s, model %08x -> %s\n", crimeType, start.x, start.z,
                     exemplar->name.ToChar(), exemplar->modelKey.instance, traffic ? "started" : automaton ? "not a traffic automaton" : "not created");
    if (!traffic) return false;
    traffic->SetPopulateLayer(kCrimeLayer);
    traffic->StartTrip(occupant, key, true);
    return true;
}

// ---- response / creation helpers ---------------------------------------------------------------------------------------
void cSC4TrafficAutomataManager::ChooseRandomModel(std::uint32_t group, ITrafficNetworkMapOccupant* occupant,
                                                   PopulateLayer layer, cGZPersistResourceKey& out) {
    // 0x10011471a
    if (!occupant) return;
    SC4CellRect rect{};
    occupant->AsOccupant()->GetBoundingCityCells(rect);
    tExemplarData* data = ChooseRandomExemplar(group, layer, rect.x0, rect.z0);
    if (data) out = data->modelKey;
}

// ---- automaton registry -------------------------------------------------------------------------------------------------
void cSC4TrafficAutomataManager::RecalculateLeaders(ITrafficAutomataAutomaton* automaton) {
    // Windows 0x0054fbc0: every automaton that followed `automaton` looks for its own new leader. Only the address of
    // `automaton` counts: RemoveAutomaton passes one that may be gone already.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (!automaton || !host) return;
    for (IAutomataAutomaton* candidate : Automata()) {
        ITrafficAutomataAutomaton* traffic = host->AsTrafficAutomaton(candidate);
        if (!traffic) continue;
        if (traffic->Leader() != automaton) continue;
        traffic->SetLeader(traffic->FindLeader());
    }
}

bool cSC4TrafficAutomataManager::RemoveAutomaton(IAutomataAutomaton* automaton, bool force) {
    // Windows 0x0054d690. The removal can delete the automaton, so its traffic view is taken first.
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficAutomataAutomaton* removed = host ? host->AsTrafficAutomaton(automaton) : nullptr;
    const bool followed = removed && removed->HasFollowers();   // port: with none, the list of automata is not walked
    const bool result = cSC4AutomataManager::RemoveAutomaton(automaton, force);
    if (followed) RecalculateLeaders(removed);
    return result;
}

namespace {
bool KeepAllAutomata() {
    static const bool keep = std::getenv("SC4_AUTOMATANOCULL") != nullptr;   // debug: keep every automaton
    return keep;
}
}  // namespace

bool cSC4TrafficAutomataManager::IsAutomatonOnscreen(IAutomataAutomaton* automaton) {
    if (!automaton) return false;
    if (KeepAllAutomata()) return true;   // its position is not asked for
    float position[3] = {0.0f, 0.0f, 0.0f};
    automaton->GetPosition(position);
    return IsInView(position);
}

bool cSC4TrafficAutomataManager::IsInView(const float* position) {
    // 0x1001159fc: the base's +0x24 view rect expanded by 48. The original compares x and z only.
    if (KeepAllAutomata()) return true;
    const float minX = ViewRect(0), minZ = ViewRect(1), maxX = ViewRect(2), maxZ = ViewRect(3);
    return position[0] <= maxX + 48.0f && position[2] <= maxZ + 48.0f && minZ - 48.0f <= position[2] &&
           minX - 48.0f <= position[0];
}

// ---- effect manager ----------------------------------------------------------------------------------------------------
void cSC4TrafficAutomataManager::CreateAccident(cISC4Occupant* occupant, int type, std::uint32_t duration) {
    // 0x100113b98
    effectManager_.CreateAccident(occupant, type, duration);
}

// ---- misc traffic slot -------------------------------------------------------------------------------------------------
// 0x100115ea6 (i386 0x000cf094): the piece at the route's last cell (the traffic network map's FindNetworkOccupant) and its path
// info's dispatch destination for the automaton's layer path type, from where the automaton was dispatched to.
bool cSC4TrafficAutomataManager::GetDispatchDestinationPoint(ITrafficAutomataAutomaton* automaton, cS3DVector3& out) {
    std::deque<RouteData>* route = automaton ? automaton->RouteDeque() : nullptr;
    if (!route || route->empty()) return false;
    const RouteData& last = route->back();
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    ITrafficNetworkManagerApi* network = host ? host->TrafficNetworkManager() : nullptr;
    ITrafficNetworkMapOccupant* piece = network ? network->FindNetworkOccupant(last.x, last.z) : nullptr;
    ITrafficNetworkMapPathInfo* info = piece ? piece->GetPathInfo() : nullptr;   // vslot 0xc4
    if (!info) return false;
    const cS3DVector3* from = automaton->DispatchDestination();
    const cS3DVector3 none{};
    return info->GetDispatchDestination(static_cast<std::uint32_t>(GetPathTypeForLayer(static_cast<PopulateLayer>(automaton->PopulateLayer()))),
                                        from ? *from : none, out, nullptr);
}

// ---- base delegates ----------------------------------------------------------------------------------------------------
void cSC4TrafficAutomataManager::DoAnimationTick(std::uint32_t data, float deltaMilliseconds) {
    // 0x100112d88: age the effects first, then the visible-area population and the response list while active.
    effectManager_.Update();
    if (MaxCount() > 0 && !cSC4AutomataManager::SimSpeedPaused() && !IsPaused()) {
        if (IsActive()) PopulateVisibleArea(deltaMilliseconds);
        if (!responses_.empty()) UpdateResponseList(deltaMilliseconds);
    }
    cSC4AutomataManager::DoAnimationTick(data, deltaMilliseconds);
}

void cSC4TrafficAutomataManager::ScanExemplars() {
    // 0x10011606e: no traffic-specific behaviour.
    cSC4AutomataManager::ScanExemplars();
}

void cSC4TrafficAutomataManager::HandlePostCityInit() {
    // 0x100114e88: the base work, then for a city that was loaded every automaton gets its path info and path back from the
    // saved network occupant and key, and a collision-detecting one its leader (FindLeader).
    cSC4AutomataManager::HandlePostCityInit();
    if (!PostCityInitPending()) return;
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    if (!host) return;
    for (IAutomataAutomaton* automaton : Automata()) {
        ITrafficAutomataAutomaton* traffic = automaton ? host->AsTrafficAutomaton(automaton) : nullptr;
        if (!traffic) continue;
        traffic->RestoreLoadedPath();
        if (traffic->GetDetectCollisions()) traffic->SetLeader(traffic->FindLeader());
    }
    if (std::getenv("SC4_DEBUG"))
        std::printf("automata: group 0x%x loaded %zu, limit in force %u\n", DefaultGroup(), Automata().size(), static_cast<unsigned>(MaxCount()));
}

// ---- persistence -------------------------------------------------------------------------------------------------------
bool cSC4TrafficAutomataManager::Write(cIGZOStream& stream) const {
    // 0x100116078: stream version 3, then the base record, the default path type, the current layer (0 when none) and
    // the effect list.
    stream.SetUint16(3);
    if (!cSC4AutomataManager::Write(stream)) return false;
    stream.SetUint32(defaultPathType_);
    const std::uint32_t layer = currentLayerValid_ ? currentLayer_->layer : 0;
    stream.SetUint32(layer);
    return effectManager_.Write(stream);
}

bool cSC4TrafficAutomataManager::Read(cIGZIStream& stream) {
    // 0x1001161b4: versions 2 and 3 only; the first u32 is read and *dropped* (the default path type is not restored,
    // 0x1001161f7), then the current layer selects the list node. Version 3 also reads the effect list.
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if ((version & 0xfffe) != 2) return false;
    if (!cSC4AutomataManager::Read(stream)) return false;
    std::uint32_t discarded = 0;
    stream.GetUint32(discarded);
    currentLayer_ = layerUpdates_.begin();
    currentLayerValid_ = !layerUpdates_.empty();
    std::uint32_t layer = 0;
    stream.GetUint32(layer);
    if (layer != 0 && currentLayerValid_) {
        while (currentLayer_ != layerUpdates_.end() && currentLayer_->layer != layer) ++currentLayer_;
        if (currentLayer_ == layerUpdates_.end()) currentLayer_ = layerUpdates_.begin();
    }
    if (version > 2) return effectManager_.Read(stream);
    return true;
}

// ---- cSC4VehicleManager defaults and the effect-host / test plumbing ------------------------------------------------
void cSC4TrafficAutomataManager::SetDefaultTypes(std::uint32_t pathType, std::uint32_t networkType) {
    defaultPathType_ = pathType;
    defaultNetworkType_ = networkType;
}

void cSC4TrafficAutomataManager::SetCrimeLayerMultiplier(float multiplier) { crimeLayerMultiplier_ = multiplier; }

void cSC4TrafficAutomataManager::AddLayer(std::uint32_t layer) {
    tTrafficLayerUpdate update;
    update.layer = layer;
    update.elapsed = 0.0f;
    layerUpdates_.push_back(update);
    if (!currentLayerValid_) {
        currentLayer_ = layerUpdates_.begin();
        currentLayerValid_ = true;
    }
}

const std::uint32_t* cSC4TrafficAutomataManager::VehicleLayerOrder() { return kVehicleLayerOrder; }
const std::uint32_t* cSC4TrafficAutomataManager::PathTypeTable() { return kPathTypeTable; }
const std::uint32_t* cSC4TrafficAutomataManager::AutomataGroupTable() { return kAutomataGroupTable; }

int cSC4TrafficAutomataManager::FloorIdiom(float value) { return FloorIdiomImpl(value); }

ITrafficAutomataManagerHost* cSC4TrafficAutomataManager::TrafficHostOrGlobal() const {
    if (trafficHost_) return trafficHost_;
    return dynamic_cast<ITrafficAutomataManagerHost*>(AutomataManagerHost());
}

std::uint32_t cSC4TrafficAutomataManager::ElapsedMilliseconds() { return timer_.GetElapsedTimeU32(); }

void cSC4TrafficAutomataManager::PositionToCell(float x, float z, int& cellX, int& cellZ) {
    if (ITrafficAutomataManagerHost* host = TrafficHostOrGlobal()) host->WorldToCell(x, z, cellX, cellZ);
}

// The accident's controllers (i386 cSC4TrafficEffectManager::CreateAccident 0x000ce1da / its removal): the occupant group
// kTrafficAccidentControllerGroupName ("traffic_accident_2", set by a static initializer) at the vehicle's position; removing
// takes every controller of the occupant.
bool cSC4TrafficAutomataManager::AttachAccidentController(cISC4Occupant* occupant, const float* position) {
    ITrafficAutomataManagerHost* host = TrafficHostOrGlobal();
    return host && host->AddControllersFromOccupantGroup("traffic_accident_2", occupant, position);
}

void cSC4TrafficAutomataManager::DetachController(cISC4Occupant* occupant) {
    if (ITrafficAutomataManagerHost* host = TrafficHostOrGlobal()) host->RemoveOccupantControllers(occupant);
}

}  // namespace sc4
