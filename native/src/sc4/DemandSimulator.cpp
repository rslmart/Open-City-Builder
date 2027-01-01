#include "sc4/DemandSimulator.h"
#include "sc4/StlportSort.h"

#include <cstring>
#include <cstdio>
#include <cstdlib>

#include "platform/SimClock.h"
#include "sc4/DBSegment.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <set>
#include <utility>

namespace sc4 {

// ---------------------------------------------------------------------------------------------------------
// static data
// ---------------------------------------------------------------------------------------------------------

const std::uint32_t kDemandCensusKeys[24] = {
    0x2111, 0x2112, 0x2113, 0x2114, 0x2121, 0x2122, 0x2123, 0x2124, 0x2131, 0x2132, 0x2133, 0x2134,
    0x1011, 0x1021, 0x1031, 0x3111, 0x3121, 0x3131, 0x3321, 0x3331, 0x4101, 0x4201, 0x4301, 0x4401,
};

const std::uint32_t kDemandSalaryKeys[12] = {   // Windows 0x00b0d248..0x00b0d278
    0x2111, 0x2112, 0x2113, 0x2114, 0x2121, 0x2122, 0x2123, 0x2124, 0x2131, 0x2132, 0x2133, 0x2134,
};

const DemandChannel kDemandChannels[12] = {
    {0x21010, 0x2a67a399, 0xaabaaa9f, 0x2a651010, 0x1010, 0},
    {0x21020, 0xaa67a3a0, 0xaabaaaa0, 0x2a651020, 0x1020, 0},
    {0x21030, 0x8a67a3a4, 0xaabaaaa1, 0x2a651030, 0x1030, 0},
    {0x23110, 0x0a67a3a9, 0xaabaaaa2, 0x2a653110, 0x3110, 0},
    {0x23120, 0xaa67a3ad, 0xaabaaaa3, 0x2a653120, 0x3120, 0},
    {0x23130, 0xca67a3b2, 0xaabaaaa4, 0x2a653130, 0x3130, 0},
    {0x23320, 0xaa67a3b7, 0xaabaaaa5, 0x2a653320, 0x3320, 1},
    {0x23330, 0x2a67a3bc, 0xaabaaaa6, 0x2a653330, 0x3330, 1},
    {0x24100, 0xea67a3bf, 0xaabaaaa7, 0x2a654100, 0x4100, 2},
    {0x24200, 0x0a67a3c4, 0xaabaaaa8, 0x2a654200, 0x4200, 2},
    {0x24300, 0xea67a3c8, 0xaabaaaa9, 0x2a654300, 0x4300, 2},
    {0x24400, 0x8a67a3cc, 0xaabaaaaa, 0x2a654400, 0x4400, 2},
};

namespace {

struct DemandOrdinanceEffect {
    std::uint32_t id = 0;
    float value = 0.0f;
};

bool g_staticInitialized = false;
std::map<std::uint32_t, std::list<DemandAgentEffect>> g_agentEffectMap;
std::map<std::uint32_t, std::list<DemandAgentEffect>> g_connectionEffectMap;
std::map<std::uint32_t, std::list<DemandOrdinanceEffect>> g_ordinanceEffectMap;
std::uint32_t g_linkCount = 0;      // CreateDemandFromExemplar's function-local static
IDemandSimulatorHost* g_host = nullptr;

constexpr float kCensusLifeExpectancyStep = 50.1f;
constexpr float kComparisonEpsilon = 0.01f;
constexpr float kLog2 = 1.442695f;

// The original calls the cISC4OccupationManager's lot query with (x, z, 1); the third argument is a
// "return the lot even when unbuilt" style hint the port forwards to the host.
constexpr int kLotQueryArgument = 1;

}  // namespace

IDemandSimulatorHost* DemandSimulatorHost() { return g_host; }
void SetDemandSimulatorHost(IDemandSimulatorHost* host) { g_host = host; }

std::map<std::uint32_t, std::list<DemandAgentEffect>>& cSC4DemandSimulator::AgentEffectMap() {
    return g_agentEffectMap;
}
std::map<std::uint32_t, std::list<DemandAgentEffect>>& cSC4DemandSimulator::ConnectionEffectMap() {
    return g_connectionEffectMap;
}
void cSC4DemandSimulator::ResetStaticStateForTest() {
    g_staticInitialized = false;
    g_agentEffectMap.clear();
    g_connectionEffectMap.clear();
    g_ordinanceEffectMap.clear();
    g_linkCount = 0;
}

// ---------------------------------------------------------------------------------------------------------
// construction / lifetime
// ---------------------------------------------------------------------------------------------------------

cSC4DemandSimulator::cSC4DemandSimulator() : utilizationWeights_(13, 0.0f) {}

cSC4DemandSimulator::~cSC4DemandSimulator() {
    // What Shutdown did not free (a simulator read but never initialised): the original's destructor only tears the
    // containers down and leaks the demand objects and the two response curves.
    for (auto& entry : demands_) delete entry.second;
    delete taxCurve_;
    taxCurve_ = nullptr;
    delete economyCurve_;
    economyCurve_ = nullptr;
    delete census_;
    census_ = nullptr;
    utilizationWeights_.clear();
    connectedCities_.clear();
    regionalCities_.clear();
    links_.clear();
    demands_.clear();
    previousCensus_.clear();
    censusMap_.clear();
}

bool cSC4DemandSimulator::QueryInterface(std::uint32_t iid, void** out) {
    if (!out) return false;
    if (iid == 1 || iid == kGZIID_cISC4DemandSimulator) {
        *out = static_cast<cISC4DemandSimulator*>(this);
    } else if (iid == 0xe4fda3d4) {
        *out = static_cast<cIGZSerializable*>(this);
    } else if (iid == 0x452294aa) {
        *out = static_cast<cIGZMessageTarget2*>(this);
    } else {
        return false;
    }
    AddRef();
    return true;
}

std::uint32_t cSC4DemandSimulator::Release() {
    if (refCount_ < 2) {
        Shutdown();
        delete this;
        return 0;
    }
    return --refCount_;
}

// ---------------------------------------------------------------------------------------------------------
// statics
// ---------------------------------------------------------------------------------------------------------

bool cSC4DemandSimulator::StaticInit(void*) {
    if (!g_staticInitialized) {
        g_staticInitialized = true;
        g_agentEffectMap.clear();
        g_connectionEffectMap.clear();
        g_ordinanceEffectMap.clear();
        if (IDemandSimulatorHost* h = DemandSimulatorHost()) h->AddShutdownCallback(&StaticShutdown, nullptr);
    }
    return true;
}

bool cSC4DemandSimulator::StaticShutdown(void*) {
    if (g_staticInitialized) {
        g_staticInitialized = false;
        g_agentEffectMap.clear();
        g_connectionEffectMap.clear();
        g_ordinanceEffectMap.clear();
    }
    return true;
}

namespace {
// Property 0x27812841 is a (id, value) u32 table that feeds the target's demand (the original puts the
// value in the node's +0x18 slot); property 0x27812840 feeds the target's supply (+0x14).
struct EffectTable { std::uint32_t pairs, aux; bool demandSide; };
constexpr EffectTable kEffectTables[2] = {{kDemandPropEffectDemand, kDemandPropEffectDemandAux, true},
                                          {kDemandPropEffectSupply, kDemandPropEffectSupplyAux, false}};

std::list<DemandAgentEffect> EffectsOf(cISCPropertyHolder* holder, const EffectTable& table, const std::vector<std::uint32_t>& values) {
    std::list<DemandAgentEffect> list;
    std::vector<float> aux;
    const bool hasAux = cSCPropertyHelp::GetPropertyValue(holder, table.aux, aux);
    for (std::size_t i = 0; i + 1 < values.size(); i += 2) {
        DemandAgentEffect effect;
        effect.id = values[i];
        const std::size_t pairIndex = i / 2;
        const float value = (hasAux && pairIndex < aux.size()) ? aux[pairIndex]
                                                               : static_cast<float>(values[i + 1]);
        if (table.demandSide) effect.demand = value; else effect.supply = value;
        list.push_back(effect);
    }
    return list;
}
}  // namespace

void cSC4DemandSimulator::AddToAgentEffectMap(std::uint32_t buildingType, const cGZPersistResourceKey& key) {
    IDemandSimulatorHost* h = DemandSimulatorHost();
    if (!h) return;
    cISCPropertyHolder* holder = h->LoadExemplar(key);
    if (!holder) return;

    std::list<DemandAgentEffect> list;
    for (const EffectTable& table : kEffectTables) {
        std::vector<std::uint32_t> values;
        if (cSCPropertyHelp::GetPropertyValue(holder, table.pairs, values)) list.splice(list.end(), EffectsOf(holder, table, values));
    }
    if (!list.empty()) g_agentEffectMap[buildingType] = std::move(list);
    h->ReleaseExemplar(holder);
}

void cSC4DemandSimulator::InitDynamicDataFromExemplar(const cGZPersistResourceKey& key, void* context) {
    auto* self = static_cast<cSC4DemandSimulator*>(context);
    IDemandSimulatorHost* h = self ? self->host() : DemandSimulatorHost();
    if (!h) return;
    cISCPropertyHolder* holder = h->LoadExemplar(key);
    if (!holder) return;
    std::uint32_t exemplarType = 0;
    const bool hasType = cSCPropertyHelp::GetPropertyValue(holder, 0x10, exemplarType);
    if (hasType && exemplarType == kExemplarTypeDemand) self->CreateDemandFromExemplar(key.instance, holder, &key);
    h->ReleaseExemplar(holder);
}

// ---------------------------------------------------------------------------------------------------------
// Init / Shutdown
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::TakeLoadedDemands() {
    for (auto& [demand, object] : pendingDemandObjects_) {   // the loaded demands, now that every record is read
        void* plain = nullptr;
        if (object->QueryInterface(kGZIID_PlainObject, &plain) && plain) demand->CopyStateFrom(*static_cast<cSC4Demand*>(plain));
        object->Release();
    }
    pendingDemandObjects_.clear();
}

bool cSC4DemandSimulator::FoundedWithSlider() {
    TakeLoadedDemands();
    return std::any_of(demands_.begin(), demands_.end(), [](const auto& entry) { return entry.second && entry.second->SliderCity(); });
}

bool cSC4DemandSimulator::Init() {
    if (initialized_) return true;
    TakeLoadedDemands();
    StaticInit(this);
    IDemandSimulatorHost* h = host();
    if (!h) return true;

    std::vector<cGZPersistResourceKey> keys;
    h->ExemplarKeysOfType(kDemandTuningType, keys);
    // port: the mods' packed file lists a record it patches a second time, and a record's links are added at every reading (CAM's halved
    // links count on two). Every other record the mods patch is read as often as without the file.
    std::map<cGZPersistResourceKey, int, cGZPersistResourceKeyOrder> listed;
    for (const cGZPersistResourceKey& key : keys)
        if (!h->ReadsOnce(key) || ++listed[key] != 2) InitDynamicDataFromExemplar(key, this);

    if (!census_) {
        census_ = new CensusInfo();
        int cx = 0, cz = 0;
        h->CityCellCount(cx, cz);
        census_->xBase = 0;
        census_->zBase = 0;
        census_->maxX = cx - 1;
        census_->maxZ = cz - 1;
        if (cx < 1) census_->maxX = 0;
        if (cz < 1) census_->maxZ = 0;
    }
    state_ = readFromStream_ ? 0 : 3;
    if (!readFromStream_) {
        value130_ = 0.0f;
        value128_ = 0.0f;
        value12c_ = 0.0f;
        ZeroCensusInfo(previousCensus_);
    }

    ReadSimulatorTunableValues();
    ResetRegionalDemands(true);
    for (const DemandChannel& channel : kDemandChannels) h->HistoryQueueLength(channel.dailyHistory, 1);

    if (!initialized_) {
        h->AddNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageLotStateChanged);
        h->AddNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageConnectionCreated);
        h->AddNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageConnectionDeleted);
        h->AddNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageIndexLinks);
        h->AddNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageReadTunables);
    }
    static const int kIntervals[4] = {0, 4, 6, 10};
    for (int interval : kIntervals) h->AddSimulatorAgent(static_cast<cIGZMessageTarget2*>(this), interval);

    initialized_ = true;
    CountShippedShares();
    DemandCounted saved;
    if (readFromStream_) for (const auto& [id, demand] : demands_) modShareWasTakenOff_ |= demand && demand->ShareTakenOff();
    if (readFromStream_ && h->SavedCounted(saved)) {
        // here, and not once the city stands: a share that was taken off is still pending, and must meet today's before a link passes it on
        correctedTotals_ = CorrectTotals(saved);
    } else if (readFromStream_) {   // saved by a build from before the record
        for (const auto& [id, share] : ModShares()) {
            cSC4Demand* demand = DemandAt(id);
            if (!demand) continue;
            // only the industrial capacities were changed by a mod (the jobs multiplier) before saves left the share out
            const bool older = id == 0x4100 || id == 0x4200 || id == 0x4300 || id == 0x4400;
            const float added = older && !demand->ShareTakenOff()
                                    ? ModShareToAdd(share.changed, share.whole, demand->QuerySupplyValue() + demand->QueryNewSupply())
                                    : share.changed;
            if (std::getenv("SC4_DEMANDDEBUG"))
                std::fprintf(stderr, "demand: %05x mod share %g of %g, saved supply %g%+g, added %g; saved demand %g%+g, added %g\n", id,
                             share.changed, share.whole, demand->QuerySupplyValue(), demand->QueryNewSupply(), added,
                             demand->QueryDemandValue(), demand->QueryNewDemand(), share.demand);
            demand->AddToSupplyValue(added);
            demand->AddToDemandValue(share.demand);
        }
    }
    DoDemandIndexLinks();
    if (std::getenv("SC4_DEMANDDEBUG")) std::fprintf(stderr, "demand: init %zu exemplar keys, %zu demands\n", keys.size(), demands_.size());
    if (std::getenv("SC4_DEMANDDEBUG")) {
        const auto jobMix = links_.equal_range(0x4401);   // high-tech industry's links
        for (auto it = jobMix.first; it != jobMix.second; ++it)
            std::fprintf(stderr, "demand: link 04401 %08x -> %05x %g\n", it->second.type, it->second.targetId, it->second.percent);
        int unset = 0;
        for (const auto& [id, d] : demands_) if (d && d->QueryActiveDemandMax() > 1e30f) ++unset;
        std::fprintf(stderr, "demand: %d demands without an active maximum\n", unset);
        for (std::uint32_t id : {0x21010u, 0x21020u, 0x21030u, 0x23110u, 0x24200u, 0x1010u, 0x11010u}) {
            auto it = demands_.find(id);
            if (it == demands_.end() || !it->second) { std::fprintf(stderr, "demand: %05x missing\n", id); continue; }
            std::fprintf(stderr, "demand: %05x min %g max %g active %g supply %g demand %g\n", id, it->second->QueryActiveDemandMin(), it->second->QueryActiveDemandMax(),
                         it->second->QueryActiveDemandValue(), it->second->QuerySupplyValue(), it->second->QueryDemandValue());
        }
    }
    return true;
}

bool cSC4DemandSimulator::Shutdown() {
    for (auto& entry : pendingDemandObjects_) entry.second->Release();   // read but never initialised
    pendingDemandObjects_.clear();
    if (!initialized_) return true;
    initialized_ = false;
    IDemandSimulatorHost* h = host();
    if (h) {
        h->RemoveSimulatorAgent(static_cast<cIGZMessageTarget2*>(this));
        h->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageLotStateChanged);
        h->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageConnectionCreated);
        h->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageConnectionDeleted);
        h->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageIndexLinks);
        h->RemoveNotification(static_cast<cIGZMessageTarget2*>(this), kDemandMessageReadTunables);
    }
    for (auto& entry : demands_) {
        cSC4Demand* demand = entry.second;
        if (!demand) continue;
        demand->Shutdown();
        delete demand;
    }
    demands_.clear();
    links_.clear();
    delete census_;
    census_ = nullptr;
    censusMap_.clear();
    previousCensus_.clear();
    delete taxCurve_;
    taxCurve_ = nullptr;
    delete economyCurve_;
    economyCurve_ = nullptr;   // (the original clears +0x138 a second time here and leaves +0x140 dangling)
    connectedCities_.clear();
    regionalCities_.clear();
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// tunables and exemplars
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::ReadSimulatorTunableValues() {
    IDemandSimulatorHost* h = host();
    if (!h) return;

    std::vector<std::uint32_t> buildingTypes;
    h->AllBuildingTypes(buildingTypes);
    for (std::uint32_t type : buildingTypes) {
        cGZPersistResourceKey key;
        if (h->BuildingKeyFromType(type, key)) AddToAgentEffectMap(type, key);
    }

    cGZPersistResourceKey key{kDemandTuningType, kDemandTuningGroup, kDemandTuningInstance};
    cISCPropertyHolder* holder = h->LoadExemplar(key);
    if (!holder) return;

    auto loadCurve = [&](cSC4ResponseCurve*& slot, std::uint32_t property) {
        std::vector<float> values;
        if (!cSCPropertyHelp::GetPropertyValue(holder, property, values)) {
            delete slot;
            slot = nullptr;
            return;
        }
        if (!slot) slot = new cSC4ResponseCurve();
        slot->SetResponseCurveData(values.data(), values.size());
    };
    loadCurve(taxCurve_, kDemandTunePropTaxCurve);
    loadCurve(economyCurve_, kDemandTunePropEconomyCurve);

    historyDays_ = 0x5a;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropHistoryDays, historyDays_);

    std::vector<float> weights;
    if (cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropUtilization, weights)) {
        for (std::size_t i = 0; i < 13; ++i) utilizationWeights_[i] = i < weights.size() ? weights[i] : 0.0f;
    } else {
        for (float& value : utilizationWeights_) value = 0.0f;
    }

    airportFactor_ = 1.0f;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropAirportFactor, airportFactor_);
    seaportFactor_ = 2.0f;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropSeaportFactor, seaportFactor_);
    connectionFactor_ = 20.0f;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropConnectionFactor, connectionFactor_);
    trafficFactor_ = 0.1f;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropTrafficFactor, trafficFactor_);
    seaConnectionFactor_ = 20.0f;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropSeaConnectionFactor, seaConnectionFactor_);

    std::vector<std::int32_t> salaryWeights;
    if (cSCPropertyHelp::GetPropertyValue(holder, kDemandTunePropSalaryWeights, salaryWeights)) {
        for (std::size_t i = 0; i < 12; ++i)
            salaryWeights_[i] = i < salaryWeights.size() ? salaryWeights[i] : 0;
    } else {
        for (std::int32_t& value : salaryWeights_) value = 100;
    }
    h->ReleaseExemplar(holder);
}

void cSC4DemandSimulator::CreateDemandFromExemplar(std::uint32_t exemplarId, cISCPropertyHolder* holder, const cGZPersistResourceKey* key) {
    if (!holder) return;
    std::uint32_t interfaceId = 0x0797a4e8;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandPropInterfaceId, interfaceId);
    std::uint32_t id = exemplarId;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandPropId, id);

    auto existingIt = demands_.find(id);
    const bool wasNew = existingIt == demands_.end();
    cSC4Demand* demand = nullptr;
    if (!wasNew) {
        demand = existingIt->second;
        if (demand) demand->Init();
    } else if (CreateNewDemand(id, interfaceId, &demand)) {
        // The original releases the reference CreateNewDemand's QueryInterface added.
    }
    if (!demand) return;

    if (wasNew || !readFromStream_) {
        std::int32_t value = 0;
        if (cSCPropertyHelp::GetPropertyValue(holder, kDemandPropSupply, value)) demand->SetSupplyValue(static_cast<float>(value));
        if (cSCPropertyHelp::GetPropertyValue(holder, kDemandPropDemand, value)) demand->SetDemandValue(static_cast<float>(value));
    }
    if (std::getenv("SC4_DEMANDDEBUG") && (id == 0x21010 || id == 0x1010)) {
        std::uint32_t u = 0;
        float f = 0;
        std::fprintf(stderr, "demand: create %05x new %d read %d: demand prop int32 %d uint32 %d float %d -> demand %g\n", id, wasNew ? 1 : 0, readFromStream_ ? 1 : 0,
                     cSCPropertyHelp::GetPropertyValue(holder, kDemandPropDemand, *reinterpret_cast<std::int32_t*>(&u)) ? 1 : 0,
                     cSCPropertyHelp::GetPropertyValue(holder, kDemandPropDemand, u) ? 1 : 0, cSCPropertyHelp::GetPropertyValue(holder, kDemandPropDemand, f) ? 1 : 0,
                     demand->QueryDemandValue());
    }
    {
        std::int32_t value = 0;
        if (cSCPropertyHelp::GetPropertyValue(holder, kDemandPropMin, value)) demand->SetActiveDemandMin(static_cast<float>(value));
        if (cSCPropertyHelp::GetPropertyValue(holder, kDemandPropMax, value)) demand->SetActiveDemandMax(static_cast<float>(value));
    }

    auto addPairLinks = [&](std::uint32_t property, std::uint32_t type, std::uint32_t base) {
        std::vector<std::uint32_t> values;
        if (!cSCPropertyHelp::GetPropertyValue(holder, property, values)) return;
        std::vector<std::uint32_t> shipped;   // port: where a built-in mod changes the percents
        if (!key || !host() || !host()->PairsWithoutMods(*key, property, shipped) || shipped.size() != values.size()) shipped = values;
        for (std::size_t i = 0; i + 1 < values.size(); i += 2) {
            DemandEconomyLink link;
            link.id = id;
            link.linkId = g_linkCount + base;
            link.ownerId = id;
            link.targetId = values[i];
            link.type = type;
            link.percent = static_cast<float>(values[i + 1]) * 0.01f;
            link.shipped = static_cast<float>(shipped[i + 1]) * 0.01f;
            links_.emplace(id, link);
            ++g_linkCount;
        }
    };
    addPairLinks(kDemandPropLinkLo, kDemandPropLinkLo, 10000);
    addPairLinks(kDemandPropLinkSupply, kDemandPropLinkSupply, 20000);
    addPairLinks(kDemandPropLinkHi, kDemandPropLinkHi, 30000);

    auto addIdLinks = [&](std::uint32_t property, std::uint32_t type, std::uint32_t base) {
        std::vector<std::uint32_t> values;
        if (!cSCPropertyHelp::GetPropertyValue(holder, property, values)) return;
        for (std::uint32_t target : values) {
            DemandEconomyLink link;
            link.id = id;
            link.linkId = g_linkCount + base;
            link.ownerId = id;
            link.targetId = target;
            link.type = type;
            link.percent = 1.0f;
            links_.emplace(id, link);
            ++g_linkCount;
        }
    };
    addIdLinks(kDemandPropLinkCap, kDemandPropLinkCap, 40000);
    addIdLinks(kDemandPropLinkSum, kDemandPropLinkSum, 50000);

    std::uint8_t regionUse = 0;
    cSCPropertyHelp::GetPropertyValue(holder, kDemandPropRegionUse, regionUse);
    demand->SetRegionUse(regionUse);
}

bool cSC4DemandSimulator::CreateNewDemand(std::uint32_t id, std::uint32_t iid, cSC4Demand** out) {
    (void)iid;   // the port knows a single cISC4Demand implementation (cSC4Demand)
    if (!out) return false;
    cSC4Demand* demand = new cSC4Demand(this);
    demand->SetId(id);
    auto it = demands_.find(id);
    if (it != demands_.end()) {
        cSC4Demand* old = it->second;
        if (old) {
            old->Shutdown();
            delete old;
        }
    }
    demands_[id] = demand;
    *out = demand;
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// demand map queries
// ---------------------------------------------------------------------------------------------------------

cSC4Demand* cSC4DemandSimulator::DemandAt(std::uint32_t key) {
    auto it = demands_.find(key);
    return it == demands_.end() ? nullptr : it->second;
}

cSC4Demand* cSC4DemandSimulator::GetDemand(std::uint32_t id, std::uint32_t keyOffset) {
    if (!initialized_) Init();
    return DemandAt(id + keyOffset);
}

bool cSC4DemandSimulator::AddDemandToSimulator(cSC4Demand* demand) {
    if (!demand) return true;
    const std::uint32_t id = demand->GetId();
    auto it = demands_.find(id);
    if (it != demands_.end()) {
        cSC4Demand* old = it->second;
        if (old) {
            old->Shutdown();
            delete old;
        }
        it->second = demand;
    } else {
        demands_[id] = demand;
    }
    return true;
}

void cSC4DemandSimulator::ZeroCensusInfo(std::map<std::uint32_t, float>& census) {
    for (std::uint32_t key : kDemandCensusKeys) census[key] = 0.0f;
}

// ---------------------------------------------------------------------------------------------------------
// the RCI index links
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::DoDemandIndexLinks() {
    bool changed = true;
    while (changed) {
        if (demands_.empty()) return;
        changed = false;
        for (auto& entry : demands_) {
            cSC4Demand* owner = entry.second;
            if (!owner) continue;
            const std::uint32_t key = entry.first;

            float sumSupply = 0.0f;
            float sumDemand = 0.0f;
            bool hasSumLinks = false;
            auto range = links_.equal_range(key);
            for (auto it = range.first; it != range.second; ++it) {
                const DemandEconomyLink& link = it->second;
                cSC4Demand* target = DemandAt(link.targetId);
                if (!target) continue;
                switch (link.type) {
                case 0x47bb3f50: {
                    // accumulate the *targets'* supply/demand, then force them onto the owner below
                    sumSupply += target->QuerySupplyValue();
                    sumDemand += target->QueryDemandValue();
                    hasSumLinks = true;
                    break;
                }
                case 0x47bb3f30: {
                    float value = owner->QueryNewSupply() * link.percent;
                    if (std::fabs(value) > kComparisonEpsilon) {
                        target->AddToDemandValue(value);
                        changed = true;
                    }
                    break;
                }
                case 0x47bb3f31: {
                    float value = owner->QueryNewSupply() * link.percent;
                    if (std::fabs(value) > kComparisonEpsilon) {
                        target->AddToSupplyValue(value);
                        changed = true;
                    }
                    break;
                }
                case 0x47bb3f32: {
                    float value = owner->QueryNewDemand() * link.percent;
                    if (std::fabs(value) > kComparisonEpsilon) {
                        target->AddToDemandValue(value);
                        changed = true;
                    }
                    break;
                }
                case 0x47bb3f41: {
                    const float supply = owner->QuerySupplyValue();
                    float requested = owner->QueryDemandValue();
                    if (!shippedShare_.empty())   // port (the slider): the people and jobs that use the cap, as the game counts them
                        for (const auto& [from, feed] : links_)
                            if (feed.type == 0x47bb3f30 && feed.targetId == key)
                                if (const cSC4Demand* fed = DemandAt(from)) requested -= (fed->QuerySupplyValue() - AtShippedNumbers(from)) * feed.percent;
                    float cap = supply;
                    if (cap < kComparisonEpsilon) cap = kComparisonEpsilon;
                    float used = requested;
                    if (used < 0.0f) used = 0.0f;
                    const float ratio = used < cap ? used / cap : 1.0f;
                    target->SetDemandCap(ratio);
                    break;
                }
                default:
                    break;
                }
            }
            owner->EndOfCycle();
            if (hasSumLinks) {
                sumSupply -= owner->QuerySupplyValue();
                sumDemand -= owner->QueryDemandValue();
                if (std::fabs(sumSupply) > kComparisonEpsilon) {
                    owner->AddToSupplyValue(sumSupply);
                    changed = true;
                }
                if (std::fabs(sumDemand) > kComparisonEpsilon) {
                    owner->AddToDemandValue(sumDemand);
                    changed = true;
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------------------------------------
// the tax / economy modifiers
// ---------------------------------------------------------------------------------------------------------

float cSC4DemandSimulator::AtShippedNumbers(std::uint32_t id) const {
    const auto demand = demands_.find(id);
    if (demand == demands_.end() || !demand->second) return 0.0f;
    const auto share = shippedShare_.find(id & ~1u);   // a census is its developer type + 1
    return demand->second->QuerySupplyValue() * (share == shippedShare_.end() ? 1.0f : share->second);
}

void cSC4DemandSimulator::CountShippedShares() {
    shippedShare_.clear();
    if (!host() || !host()->CountAtShippedNumbers()) return;
    for (const auto& [id, share] : ModShares())
        if (share.whole > 0.0f && share.changed != 0.0f) shippedShare_[id] = (share.whole - share.changed) / share.whole;
}

float cSC4DemandSimulator::GetNeutralTaxRate() {
    if (!shippedShare_.empty()) {   // port (the slider): the same city as the game sizes it, in the parts of the three totals below
        float size = 0.0f;
        for (std::uint32_t id : {0x1010u, 0x1020u, 0x1030u, 0x3111u, 0x3121u, 0x3131u, 0x3321u, 0x3331u, 0x4201u, 0x4301u, 0x4401u}) size += AtShippedNumbers(id);
        return taxCurve_ ? taxCurve_->GetOutputValue(size) : 0.0f;
    }
    cSC4Demand* residential = DemandAt(0x1001);
    cSC4Demand* commercial = DemandAt(0x3001);
    cSC4Demand* industrial = DemandAt(0x4001);
    const float r = residential ? residential->QuerySupplyValue() : 0.0f;
    const float c = commercial ? commercial->QuerySupplyValue() : 0.0f;
    const float i = industrial ? industrial->QuerySupplyValue() : 0.0f;
    if (!taxCurve_) return 0.0f;
    return taxCurve_->GetOutputValue((c + r) + i);
}

float cSC4DemandSimulator::TaxModifierAt(float tenths, float neutralTax, float ordinance) const {
    float taxBase = 0.1f;
    if (0.1f <= neutralTax) taxBase = neutralTax;
    const float curveValue = economyCurve_ ? economyCurve_->GetOutputValue((tenths * 0.1f) / taxBase) : 0.0f;
    return curveValue + ordinance + -1.0f;
}

float cSC4DemandSimulator::EconomyModifierOf(const DemandChannel& channel) {
    float economy = host()->NationDemandModifier(channel.purpose);
    if (channel.extraEconomy == 1) economy = value128_ + economy;
    else if (channel.extraEconomy == 2) economy = value12c_ + economy;
    return economy;
}

int cSC4DemandSimulator::HighestAcceptedTax(int taxType) {
    IDemandSimulatorHost* h = host();
    if (!h || taxType < 0 || taxType >= 12) return -1;
    const DemandChannel& channel = kDemandChannels[taxType];   // channel i takes tax type i's history (0xaabaaa9f + i)
    const float neutralTax = GetNeutralTaxRate();
    const float ordinance = h->OrdinanceFactor(channel.ordinanceProp, 0);
    const float economy = EconomyModifierOf(channel);
    for (int tenths = kHighestTaxTenths; tenths >= 0; --tenths)
        if (TaxModifierAt(static_cast<float>(tenths), neutralTax, ordinance) + economy >= 0.0f) return tenths;
    return -1;
}

void cSC4DemandSimulator::UpdateTaxAndEconomyModifiers() {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    const float neutralTax = GetNeutralTaxRate();
    const std::uint32_t today = h->CurrentDayNumber();
    const std::uint32_t fromDay = today - historyDays_;

    for (const DemandChannel& channel : kDemandChannels) {
        float minimum = 0.0f, maximum = 0.0f, average = 0.0f;
        h->HistoryMinMaxAverage(channel.taxHistory, fromDay, today, minimum, maximum, average);
        cSC4Demand* demand = DemandAt(channel.demandId);
        if (!demand) continue;
        const float ordinance = h->OrdinanceFactor(channel.ordinanceProp, 0);
        demand->SetTaxModifier(TaxModifierAt(maximum, neutralTax, ordinance));
        static const bool traceOrdinance = std::getenv("SC4_DEMANDDEBUG") != nullptr;
        if (traceOrdinance) std::fprintf(stderr, "demand: ordinance %05x property %08x factor %g\n", channel.demandId, channel.ordinanceProp, ordinance);
        const float economy = EconomyModifierOf(channel);
        demand->SetEconomyModifier(economy);
        static const bool trace = std::getenv("SC4_DEMANDDEBUG") != nullptr;
        if (trace) std::fprintf(stderr, "demand: economy %05x purpose %04x nation %g -> %g\n", channel.demandId, channel.purpose,
                                h->NationDemandModifier(channel.purpose), economy);
    }
}

// ---------------------------------------------------------------------------------------------------------
// the census
// ---------------------------------------------------------------------------------------------------------

namespace {
struct CensusTrace { int residential = 0, partialWorkforce = 0, withEQ = 0; } g_censusTrace;   // SC4_DEMANDDEBUG only
}

void cSC4DemandSimulator::PerformCensus(int x, int z) {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    IDemandLot* lot = h->LotAt(x, z, kLotQueryArgument);
    if (!lot) return;
    if (!lot->HasCapacity()) return;
    const std::uint32_t buildingType = lot->GetBuildingType(true);
    if (!buildingType) return;
    const DemandBuildingProfile* profile = h->BuildingProfile(buildingType);
    if (!profile) return;
    const std::uint32_t purpose = profile->purpose;
    if (purpose > 8) return;

    if ((0x1ecu >> purpose) & 1u) {          // purposes 2, 3, 5, 6, 7, 8
        const std::int32_t wealth = lot->GetOccupantWealth();
        const std::uint32_t developerType = h->DeveloperType(purpose, wealth);
        IDemandDeveloper* developer = h->Developer(developerType);
        if (!developer) return;
        const std::int16_t raw = developer->DesirabilityAt(static_cast<unsigned>(x), static_cast<unsigned>(z));
        float ratio = static_cast<float>(raw) / 100.0f;
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;
        float value = static_cast<float>(lot->GetCapacity(developerType, false)) * ratio;
        censusMap_[developerType + 1] += value;
    } else if (purpose == 1) {
        const std::int32_t wealth = lot->GetOccupantWealth();
        const std::uint32_t developerType = h->DeveloperType(purpose, wealth);
        IDemandDeveloper* developer = h->Developer(developerType);
        if (!developer) return;
        const std::int16_t raw = developer->DesirabilityAt(static_cast<unsigned>(x), static_cast<unsigned>(z));
        float ratio = static_cast<float>(raw) / 100.0f;
        if (ratio < 0.0f) ratio = 0.0f;
        if (ratio > 1.0f) ratio = 1.0f;
        const float capacity = static_cast<float>(lot->GetCapacity(developerType, false));
        // i386 0x00192b0c: the workforce share weighs only the EQ bucket; the wealth total takes capacity x desirability
        const float workforce = h->CellWorkforcePercent(static_cast<unsigned>(x), static_cast<unsigned>(z));
        const float lifeExpectancy = h->CellEQ(static_cast<unsigned>(x), static_cast<unsigned>(z));
        ++g_censusTrace.residential;
        if (workforce < 1.0f) ++g_censusTrace.partialWorkforce;
        if (lifeExpectancy > 0.0f) ++g_censusTrace.withEQ;
        const std::uint32_t byteValue = static_cast<std::uint32_t>(static_cast<std::int32_t>(lifeExpectancy)) & 0xffu;
        const float bucketFloat = static_cast<float>(byteValue) / kCensusLifeExpectancyStep + 1.0f;
        int bucket = static_cast<int>(bucketFloat);
        if (bucket < 1) bucket = 1;
        if (bucket > 4) bucket = 4;
        censusMap_[(static_cast<std::uint32_t>(wealth) << 4) + 0x2100u + static_cast<std::uint32_t>(bucket)] += workforce * ratio * capacity;
        censusMap_[(static_cast<std::uint32_t>(wealth) << 4) + 0x1001u] += ratio * capacity;
    }
}

void cSC4DemandSimulator::ApplyCensusDeltas() {
    if (censusMap_.empty()) return;
    auto previous = previousCensus_.begin();
    for (auto it = censusMap_.begin(); it != censusMap_.end(); ++it, ++previous) {
        const float value = it->second;
        const float previousValue = previous != previousCensus_.end() ? previous->second : 0.0f;
        const float delta = value - previousValue;
        if (delta != 0.0f || std::isnan(delta)) {
            cSC4Demand* demand = DemandAt(it->first);
            if (demand) {
                const std::int32_t regionUse = demand->GetRegionUse();
                if (regionUse == 2) demand->AddToDemandValue(delta);
                else if (regionUse == 1) demand->AddToSupplyValue(delta);
                previousCensus_[it->first] = value;
            }
        }
    }
}

// Windows 0x006a7020: residents, jobs and the salary average all read the supply (demand vslot 0x20 QuerySupplyValue), the
// workforce the demand (vslot 0x24).
void cSC4DemandSimulator::RecordChannelHistory() {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    struct JobHistory { std::uint32_t demandKey, series; };
    static const JobHistory kResidentialJobs[4] = {
        {0x1001, 0x2a4e2003}, {0x1011, 0x4a5e9485}, {0x1021, 0xea5e948a}, {0x1031, 0x2a5e948e},
    };
    static const JobHistory kCommercialJobs[5] = {
        {0x3111, 0x8a5e950e}, {0x3121, 0x0a5e9515}, {0x3131, 0x8a5e954a}, {0x3321, 0x8a5e9552}, {0x3331, 0xea5e9557},
    };
    static const JobHistory kIndustrialJobs[4] = {
        {0x4101, 0x2a5e95a1}, {0x4201, 0x6a5e95a7}, {0x4301, 0x0a5e95ac}, {0x4401, 0xaa5e95b1},
    };
    for (const JobHistory& entry : kResidentialJobs) {
        cSC4Demand* demand = DemandAt(entry.demandKey);
        if (demand) h->HistoryRecord(entry.series, static_cast<std::int32_t>(demand->QuerySupplyValue()));
    }
    std::int32_t job0 = static_cast<std::int32_t>(GetJobsBySensus(kCommercialJobs[0].demandKey));
    h->HistoryRecord(kCommercialJobs[0].series, job0);
    std::int32_t job1 = static_cast<std::int32_t>(GetJobsBySensus(kCommercialJobs[1].demandKey));
    h->HistoryRecord(kCommercialJobs[1].series, job1);
    std::int32_t job2 = static_cast<std::int32_t>(GetJobsBySensus(kCommercialJobs[2].demandKey));
    h->HistoryRecord(kCommercialJobs[2].series, job2);
    std::int32_t commercialTotal = job1 + job0 + job2;
    std::int32_t job3 = static_cast<std::int32_t>(GetJobsBySensus(kCommercialJobs[3].demandKey));
    h->HistoryRecord(kCommercialJobs[3].series, job3);
    std::int32_t job4 = static_cast<std::int32_t>(GetJobsBySensus(kCommercialJobs[4].demandKey));
    h->HistoryRecord(kCommercialJobs[4].series, job4);
    commercialTotal += job3;
    commercialTotal += job4;
    h->HistoryRecord(0x0a4e2056, commercialTotal);

    std::int32_t ind0 = static_cast<std::int32_t>(GetJobsBySensus(kIndustrialJobs[0].demandKey));
    h->HistoryRecord(kIndustrialJobs[0].series, ind0);
    std::int32_t ind1 = static_cast<std::int32_t>(GetJobsBySensus(kIndustrialJobs[1].demandKey));
    h->HistoryRecord(kIndustrialJobs[1].series, ind1);
    std::int32_t ind2 = static_cast<std::int32_t>(GetJobsBySensus(kIndustrialJobs[2].demandKey));
    h->HistoryRecord(kIndustrialJobs[2].series, ind2);
    std::int32_t ind3 = static_cast<std::int32_t>(GetJobsBySensus(kIndustrialJobs[3].demandKey));
    h->HistoryRecord(kIndustrialJobs[3].series, ind3);
    std::int32_t industrialTotal = ind0 + ind1 + ind2 + ind3;
    h->HistoryRecord(0x4a4e206b, industrialTotal);

    cSC4Demand* workforce = DemandAt(0x2000);
    const float workforceValue = workforce ? workforce->QueryDemandValue() : 0.0f;
    h->HistoryRecord(kDemandHistoryWorkforce, static_cast<std::int32_t>(workforceValue));
    float employment = workforceValue - static_cast<float>(commercialTotal);
    employment -= static_cast<float>(industrialTotal);
    if (employment < 0.0f) employment = 0.0f;
    h->HistoryRecord(kDemandHistoryEmployment, static_cast<std::int32_t>(employment));

    // salary average: weighted integer sum divided by the unsigned value sum (the original divides unsigned; each product
    // is a 32-bit one there, Windows 0x006a732b)
    std::uint64_t valueSum = 0;
    std::uint64_t weightedSum = 0;
    for (int i = 0; i < 12; ++i) {
        cSC4Demand* demand = DemandAt(kDemandSalaryKeys[i]);
        const std::int32_t value = demand ? static_cast<std::int32_t>(demand->QuerySupplyValue()) : 0;
        valueSum += static_cast<std::uint64_t>(static_cast<std::int64_t>(value));
        weightedSum += static_cast<std::uint32_t>(value) * static_cast<std::uint32_t>(salaryWeights_[i]);   // wraps, as the original's
    }
    const std::uint64_t average = valueSum == 0 ? 0 : weightedSum / valueSum;
    h->HistoryRecord(kDemandHistorySalary, static_cast<std::int32_t>(average & 0xffffffffu));
}

void cSC4DemandSimulator::DoIdle(std::uint32_t elapsedMs) {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    switch (state_) {
    case 0:
        UpdateTaxAndEconomyModifiers();
        ZeroCensusInfo(censusMap_);
        if (census_) {
            census_->x = 0;
            census_->z = 0;
            census_->state = 0;
            if (census_->xBase > 0 || census_->zBase > 0 || census_->maxX < 0 || census_->maxZ < 0)
                census_->state = 2;
        }
        state_ = 1;
        return;
    case 2:
        RecordChannelHistory();
        state_ = 3;
        return;
    case 3:
        return;
    default:
        break;
    }

    // state 1: walk every city cell within the elapsed-millisecond budget
    const std::uint64_t deadline =
        h->NowCycles() + static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<float>(static_cast<int>(elapsedMs)) *
                                                                              h->MillisecondsToCycles()));
    platform::SliceSteps steps;   // the original reads the clock at every cell (a counter stepping by 0x400 against a 0x3ff mask)
    CensusInfo* census = census_;
    if (!census) {
        state_ = 2;
        return;
    }
    for (;;) {
        // Windows 0x006a7020: out of time leaves the walk where it is; the next idle call goes on from that cell and
        // only a finished walk is applied
        if (steps.ReadClock() && h->NowCycles() > deadline) return;
        int x = 0;
        if (census->state == 0) {
            census->state = 1;
            x = census->x;
        } else if (census->state == 2) {
            break;
        } else {
            x = census->x + census->step;
            census->x = x;
            if (census->maxX < x) {
                x = census->xBase;
                census->x = x;
                const int z = census->z + census->step;
                census->z = z;
                if (census->maxZ < z) break;
            }
        }
        PerformCensus(x, census->z);
    }
    census->state = 2;
    ApplyCensusDeltas();
    if (std::getenv("SC4_DEMANDDEBUG"))
        std::fprintf(stderr, "demand: census residential cells %d workforce<1 %d eq>0 %d\n", g_censusTrace.residential,
                     g_censusTrace.partialWorkforce, g_censusTrace.withEQ);
    g_censusTrace = {};
    state_ = 2;
}

// ---------------------------------------------------------------------------------------------------------
// daily / monthly simulation
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::DoDailySimulation() {
    DoDemandIndexLinks();
    IDemandSimulatorHost* h = host();
    if (!h) return;
    for (const DemandChannel& channel : kDemandChannels) {
        cSC4Demand* demand = DemandAt(channel.demandId);
        if (!demand) continue;
        h->HistoryRecord(channel.dailyHistory, static_cast<std::int32_t>(demand->QueryActiveDemandValue()));
    }
}

void cSC4DemandSimulator::DoMonthlySimulation() {
    EvaluateConnectionUtilization();
    ExportDemand();
    CountShippedShares();
    if (state_ == 3) state_ = 0;
    if (std::getenv("SC4_DEMANDDEBUG")) {
        int shown = 0, nonzero = 0;
        for (const auto& [id, d] : demands_) {
            if (!d || (d->QuerySupplyValue() == 0.0f && d->QueryDemandValue() == 0.0f && d->QueryActiveDemandValue() == 0.0f)) continue;
            ++nonzero;
            if (shown++ < 25) std::fprintf(stderr, "demand: month %05x supply %g demand %g active %g [%g..%g] econ %g\n", id, d->QuerySupplyValue(),
                                           d->QueryDemandValue(), d->QueryActiveDemandValue(), d->QueryActiveDemandMin(), d->QueryActiveDemandMax(), d->QueryEconomyModifier());
        }
        std::fprintf(stderr, "demand: month: %d of %zu demands non-zero, state %d\n", nonzero, demands_.size(), state_);
    }
}

void cSC4DemandSimulator::SimulatorBegin() {
    for (auto& entry : demands_)
        if (entry.second) entry.second->SimulationBegin();
}

void cSC4DemandSimulator::ResetRegionalDemands(bool reset) {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    std::list<IDemandRegionCity*> allCities;
    h->AllConnectedCities(allCities);
    h->ConnectedCities(connectedCities_);
    IDemandRegionCity* current = h->CurrentRegionCity();
    for (auto& entry : demands_) {
        cSC4Demand* demand = entry.second;
        if (!demand) continue;
        const std::int32_t regionUse = demand->GetRegionUse();
        if (regionUse != 1 && regionUse != 2) continue;
        const std::uint32_t id = demand->GetId();
        auto it = demands_.find(id + 0x10000u);
        if (it == demands_.end() || !it->second) continue;
        cSC4Demand* other = it->second;
        float sumLocal = 0.0f;
        float sumAll = 0.0f;
        for (IDemandRegionCity* city : connectedCities_)
            if (city != current) sumLocal += static_cast<float>(city->GetExtrapolatedPopulation(id));
        for (IDemandRegionCity* city : allCities)
            if (city != current) sumAll += static_cast<float>(city->GetExtrapolatedPopulation(id));
        float value = sumAll - sumLocal;
        if (regionUse == 1) {
            if (reset) value = sumAll - (other->QuerySupplyValue() + other->QueryNewSupply());
            other->AddToSupplyValue(value);
        } else {
            if (reset) value = sumAll - (other->QueryDemandValue() + other->QueryNewDemand());
            other->AddToDemandValue(value);
        }
    }
    regionalCities_.swap(allCities);
}

// ---------------------------------------------------------------------------------------------------------
// connection utilization
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::EvaluateConnectionUtilization() {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    const float old130 = value130_;
    const float old134 = value134_;
    value130_ = 0.0f;
    value134_ = 0.0f;

    std::vector<IDemandConnection*> connections;
    h->AllConnections(connections);
    for (IDemandConnection* connection : connections) {
        const std::uint32_t type = connection->GetType();
        if (type < 0xd && ((0x150eu >> type) & 1u))
            value134_ += static_cast<float>(h->TrafficArrived(connection->PropertyHolder(), 3));
    }
    value134_ = connectionFactor_ * value134_;

    std::list<IDemandRegionCity*> connectedCities;
    h->ConnectedCities(connectedCities);   // the original asks for the list and drops it

    // Each count is the number of connections plus the number of different cities behind them, at least 1.
    std::vector<IDemandConnection*> list;
    auto gather = [&](std::uint32_t type, std::set<const void*>& cities) {
        list.clear();
        h->ConnectionsOfType(type, list);
        for (IDemandConnection* connection : list) cities.insert(connection->CityOnOtherSide());
        return list.size();
    };
    // A city is left out only when every one of the earlier sets has it.
    auto gatherNew = [&](std::uint32_t type, std::initializer_list<const std::set<const void*>*> earlier, std::set<const void*>& cities) {
        list.clear();
        h->ConnectionsOfType(type, list);
        for (IDemandConnection* connection : list) {
            const void* city = connection->CityOnOtherSide();
            if (!std::all_of(earlier.begin(), earlier.end(), [&](const std::set<const void*>* set) { return set->count(city) != 0; }))
                cities.insert(city);
        }
        return list.size();
    };
    auto count = [](std::size_t connectionCount, const std::set<const void*>& cities) {
        return static_cast<float>(std::max<std::size_t>(1, connectionCount + cities.size()));
    };

    std::set<const void*> setA, setB, setC, setD, setE, setF;
    const std::size_t connectionsA = gather(3, setA);
    gather(0xc, setA);   // its cities count, its connections do not
    const std::size_t connectionsB = gatherNew(8, {&setA}, setB);
    const std::size_t connectionsC = gatherNew(2, {&setA, &setB}, setC);
    const std::size_t connectionsD = gatherNew(0xa, {&setA, &setB, &setC}, setD);
    const std::size_t connectionsE = gather(1, setE);
    std::size_t connectionsF = gather(7, setF);
    gather(0xb, setF);   // as type 0xc above
    connectionsF += gather(6, setF);

    const float countA = count(connectionsA, setA);
    const float countB = count(connectionsB, setB);
    const float countC = count(connectionsC, setC);
    const float countD = count(connectionsD, setD);
    const float countE = count(connectionsE, setE);
    const float countF = count(connectionsF, setF);

    float sum = std::log(countA) * utilizationWeights_[2];
    sum = std::log(countB) * utilizationWeights_[6] + sum;
    sum = std::log(countC) * utilizationWeights_[0] + sum;
    sum = std::log(countD) * utilizationWeights_[11] + sum;
    sum = std::log(countE) * utilizationWeights_[1] + sum;
    value130_ = (std::log(countF) * utilizationWeights_[7] + sum) * kLog2 + value130_;

    const float airportTrips = static_cast<float>(h->AirportTrips());
    value130_ = airportFactor_ * airportTrips + value130_;
    value134_ = airportTrips * trafficFactor_ + value134_;
    const float seaportTrips = static_cast<float>(h->SeaportTrips());
    value134_ = seaportFactor_ * seaportTrips + value134_;
    value130_ = seaportTrips * seaConnectionFactor_ + value130_;

    cSC4Demand* utilizationSupply = DemandAt(0x4800);
    cSC4Demand* utilizationDemand = DemandAt(0x4900);
    cSC4Demand* utilizationOther = DemandAt(0x3800);
    if (utilizationSupply) utilizationSupply->AddToSupplyValue(value134_ - old134);
    if (utilizationDemand) utilizationDemand->AddToSupplyValue(value134_ - old134);
    if (utilizationOther) utilizationOther->AddToSupplyValue(value130_ - old130);
    if (std::getenv("SC4_DEMANDDEBUG"))
        std::fprintf(stderr, "demand: utilization connections %zu lists %zu/%zu/%zu/%zu/%zu/%zu cities %zu/%zu/%zu/%zu/%zu/%zu airport %g seaport %g -> 130 %g 134 %g\n",
                     connections.size(), connectionsA, connectionsB, connectionsC, connectionsD, connectionsE, connectionsF, setA.size(), setB.size(),
                     setC.size(), setD.size(), setE.size(), setF.size(), airportTrips,
                     seaportTrips, value130_, value134_);
}

// ---------------------------------------------------------------------------------------------------------
// regional export
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::ExtrapolateResidentialCensus(IDemandRegionCity* city, std::uint32_t demandType, float amount) {
    if (city == nullptr) return;
    if (demandType < 0x1010 || demandType > 0x1030) return;
    if ((static_cast<std::uint32_t>(demandType - 0x1010) & 0x1fu) != 0) return;   // 0x1010 / 0x1020 / 0x1030
    const int population = city->GetPopulation(demandType);
    const int nextPopulation = city->GetPopulation(demandType + 1);
    float ratio = 0.8f;
    if (population > 0) ratio = static_cast<float>(nextPopulation) / static_cast<float>(population);
    float scaled = ratio * city->WorkforcePercentage() * amount;

    const std::uint32_t key1 = demandType + 0x1101u;
    const std::uint32_t key2 = demandType + 0x1102u;
    const std::uint32_t key3 = demandType + 0x1103u;
    const std::uint32_t key4 = demandType + 0x1104u;
    int value1 = city->GetPopulation(key1);
    int value2 = city->GetPopulation(key2);
    int value3 = city->GetPopulation(key3);
    int value4 = city->GetPopulation(key4);
    int total = value2 + value1 + value3 + value4;
    const std::uint32_t addOn = total == 0 ? 1u : 0u;
    total += static_cast<int>(addOn);
    value1 += static_cast<int>(addOn);
    const float totalFloat = static_cast<float>(total);
    const float share1 = (static_cast<float>(value1) * scaled) / totalFloat;
    const float share2 = (static_cast<float>(value2) * scaled) / totalFloat;
    const float share3 = (static_cast<float>(value3) * scaled) / totalFloat;
    const float share4 = (static_cast<float>(value4) * scaled) / totalFloat;

    if (cSC4Demand* d = DemandAt(demandType + 0x11101u)) d->AddToSupplyValue(share1);
    if (cSC4Demand* d = DemandAt(demandType + 0x11102u)) d->AddToSupplyValue(share2);
    if (cSC4Demand* d = DemandAt(demandType + 0x11103u)) d->AddToSupplyValue(share3);
    if (cSC4Demand* d = DemandAt(demandType + 0x11104u)) d->AddToSupplyValue(share4);
    city->ExtrapolateGrowth(key1, share1);
    city->ExtrapolateGrowth(key2, share2);
    city->ExtrapolateGrowth(key3, share3);
    city->ExtrapolateGrowth(key4, share4);
}

void cSC4DemandSimulator::ExtrapolateBusinessCensus(IDemandRegionCity* city, std::uint32_t demandType, float amount) {
    if (city == nullptr) return;
    bool known = false;
    if (demandType < 0x3330) {
        if (demandType >= 0x3110 && demandType <= 0x3130 &&
            (((static_cast<std::uint32_t>(demandType - 0x3110) & 0x1fu) == 0) ||
             ((static_cast<std::uint32_t>(demandType - 0x3110) & 0x1fu) == 0x10) ||
             ((static_cast<std::uint32_t>(demandType - 0x3110) & 0x1fu) == 0x20)))
            known = true;
        if (demandType == 0x3320) known = true;
    } else if (demandType < 0x4200) {
        if (demandType == 0x3330 || demandType == 0x4100) known = true;
    } else if (demandType == 0x4200 || demandType == 0x4400 || demandType == 0x4300) {
        known = true;
    }
    if (!known) return;

    const std::uint32_t next = demandType + 1;
    const int population = city->GetPopulation(demandType);
    const int nextPopulation = city->GetPopulation(next);
    float ratio = 0.8f;
    if (population > 0) ratio = static_cast<float>(nextPopulation) / static_cast<float>(population);
    float scaled = ratio * amount;

    if (cSC4Demand* d = DemandAt(demandType + 0x10001u)) d->AddToSupplyValue(scaled);
    city->ExtrapolateGrowth(next, scaled);

    float jobs[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    CalculateJobsPerUnitOfDemand(jobs, next, 0);
    float commercial = jobs[1] * scaled;
    float industrial = jobs[2] * scaled;
    float other = scaled * jobs[3];
    if (cSC4Demand* d = DemandAt(0x12010u)) d->AddToDemandValue(commercial);
    city->ExtrapolateGrowth(0x2010u, commercial);
    if (cSC4Demand* d = DemandAt(0x12020u)) d->AddToDemandValue(industrial);
    city->ExtrapolateGrowth(0x2020u, industrial);
    if (cSC4Demand* d = DemandAt(0x12030u)) d->AddToDemandValue(other);
    city->ExtrapolateGrowth(0x2030u, other);
}

void cSC4DemandSimulator::ExportDemand() {
    IDemandSimulatorHost* h = host();
    if (!h) return;
    IDemandRegionCity* region = h->CurrentRegionCity();
    if (region) {
        int x = 0, z = 0;
        int width = 0, height = 0;
        region->GetPosition(x, z);
        region->GetCitySize(width, height);
    }
    std::vector<IDemandRegionCity*> cities(connectedCities_.begin(), connectedCities_.end());

    std::map<const IDemandRegionCity*, float> taxRates;
    std::vector<IDemandDeveloper*> developers;
    h->Developers(developers);

    std::int32_t residentialTotal = 0;
    std::int32_t commercialTotal = 0;
    std::int32_t industrialTotal = 0;
    const std::uint32_t today = h->CurrentDayNumber();

    for (IDemandDeveloper* developer : developers) {
        if (!developer) continue;
        const std::uint32_t developerType = developer->GetDeveloperType();
        const std::int32_t lastBuild = h->DayOfLastSuccessfulBuild(developerType);
        const auto lastBuildDay = static_cast<std::uint32_t>(lastBuild);
        if (today <= lastBuildDay || today - lastBuildDay < 0x42u) continue;   // 0x006a913c: not after the last build day, or within 65 days of it
        cSC4Demand* source = developer->GetSourceDemand();
        if (!source) continue;
        float remaining = source->QueryDemandValue() - source->QuerySupplyValue();
        if (!(remaining >= 10.0f)) continue;

        taxRates.clear();
        for (IDemandRegionCity* city : cities) {
            if (!city) continue;
            int x = 0, z = 0, width = 0, height = 0;
            city->GetPosition(x, z);
            city->GetCitySize(width, height);
            const float tax = city->GetTaxRate(developerType);
            taxRates[city] = tax * 3.0f;
        }
        // GOG 0x006a8ff0 sorts the one list in place for each developer (STLport's sort, 0x006a8f40), so each sort starts
        // from the order the one before left
        StlportSort(cities.begin(), cities.end(), [&taxRates](IDemandRegionCity* a, IDemandRegionCity* b) {
            return taxRates[a] < taxRates[b];
        });

        for (IDemandRegionCity* city : cities) {
            if (!city) continue;
            int allowed = city->GetAllowableExtrapolation(developerType);
            if (allowed > 1000) allowed = 1000;
            const int amount = static_cast<float>(allowed) <= remaining ? allowed : static_cast<int>(remaining);
            if (amount > 9) {
                remaining = remaining - static_cast<float>(amount);
                city->ExtrapolateGrowth(developerType, static_cast<float>(amount));
                if (cSC4Demand* d = DemandAt(developerType + 0x10000u))
                    d->AddToSupplyValue(static_cast<float>(amount));
                switch (developer->GetType()) {
                case 1: residentialTotal += amount; break;
                case 2: commercialTotal += amount; break;
                case 3: industrialTotal += amount; break;
                default: break;
                }
                ExtrapolateResidentialCensus(city, developerType, static_cast<float>(amount));
                ExtrapolateBusinessCensus(city, developerType, static_cast<float>(amount));
            }
            if (!(remaining >= 10.0f)) break;
        }
    }
    h->HistoryRecord(kDemandHistoryResidential, residentialTotal);
    h->HistoryRecord(kDemandHistoryCommercial, commercialTotal);
    h->HistoryRecord(kDemandHistoryIndustrial, industrialTotal);
}

// ---------------------------------------------------------------------------------------------------------
// per-cell jobs / area effects
// ---------------------------------------------------------------------------------------------------------

void cSC4DemandSimulator::CalculateJobsPerUnitOfDemand(float* out, std::uint32_t demandId, std::uint32_t kind) {
    out[1] = 0.0f;
    out[2] = 0.0f;
    out[3] = 0.0f;
    IDemandSimulatorHost* h = host();
    if (!h) return;
    cGZPersistResourceKey key{0x6534284a, 0xc7bb4816, demandId + kind};
    cISCPropertyHolder* holder = h->LoadExemplar(key);
    if (!holder) return;
    std::vector<std::uint32_t> values;
    if (cSCPropertyHelp::GetPropertyValue(holder, kDemandJobsProperty, values)) {
        for (std::size_t i = 0; i + 1 < values.size(); i += 2) {
            const std::uint32_t property = values[i];
            if (property == kind + 0x2010u) out[1] = static_cast<float>(values[i + 1]) * (1.0f / 100.0f);
            else if (property == kind + 0x2020u) out[2] = static_cast<float>(values[i + 1]) * (1.0f / 100.0f);
            else if (property == kind + 0x2030u) out[3] = static_cast<float>(values[i + 1]) * (1.0f / 100.0f);
        }
    }
    h->ReleaseExemplar(holder);
}

std::int64_t cSC4DemandSimulator::GetJobsBySensus(std::uint32_t demandKey) {
    if (demandKey >= 0x1011 && demandKey <= 0x1031 && ((demandKey - 0x1011) % 0x10) == 0) return 0;
    float jobs[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    CalculateJobsPerUnitOfDemand(jobs, demandKey, 0);
    const float perUnit = jobs[1] + jobs[2] + jobs[3];
    cSC4Demand* demand = DemandAt(demandKey);
    if (!demand) return 0;
    return static_cast<std::int64_t>(demand->QuerySupplyValue() * perUnit);   // Windows 0x006a3ead: demand vslot 0x20
}

void cSC4DemandSimulator::AddAgentEffect(std::uint32_t type, bool add, const SC4Percentage& scale) {
    auto it = g_agentEffectMap.find(type);
    if (it == g_agentEffectMap.end()) return;
    for (const DemandAgentEffect& effect : it->second) {
        cSC4Demand* demand = DemandAt(effect.id);
        if (!demand) continue;
        float value = effect.supply;
        if (value != 0.0f || std::isnan(value)) {
            value *= scale.value;
            if (!add) value = -value;
            demand->AddToSupplyValue(value);
        }
        value = effect.demand;
        if (value != 0.0f || std::isnan(value)) {
            value *= scale.value;
            if (!add) value = -value;
            demand->AddToDemandValue(value);
        }
    }
}

void cSC4DemandSimulator::UpdateOccupantEffects(std::uint32_t occupantType, const SC4Percentage& oldFunding,
                                                const SC4Percentage& newFunding) {
    if (oldFunding.value == newFunding.value) return;
    AddAgentEffect(occupantType, false, oldFunding);
    AddAgentEffect(occupantType, true, newFunding);
}

bool cSC4DemandSimulator::CapacityOf(std::uint32_t buildingType, std::uint32_t wealth, std::uint32_t& developerType, std::int32_t& total) const {
    IDemandSimulatorHost* h = host();
    const DemandBuildingProfile* profile = h ? h->BuildingProfile(buildingType) : nullptr;
    if (!profile || profile->purpose == 0) return false;
    developerType = h->DeveloperType(profile->purpose, static_cast<std::int32_t>(wealth));
    total = 0;
    for (const auto& capacities : profile->capacities) {
        auto it = capacities.find(developerType);
        if (it != capacities.end()) total += static_cast<std::int32_t>(it->second);
    }
    return true;
}

void cSC4DemandSimulator::UpdateCapacity(std::uint32_t buildingType, std::uint32_t wealth, bool add) {
    std::uint32_t developerType = 0;
    std::int32_t total = 0;
    if (!CapacityOf(buildingType, wealth, developerType, total)) return;
    cSC4Demand* demand = DemandAt(developerType);
    if (!demand) return;
    const std::int32_t delta = add ? total : -total;
    demand->AddToSupplyValue(static_cast<float>(delta));
}

std::map<std::uint32_t, cSC4DemandSimulator::ModShare> cSC4DemandSimulator::ModShares(bool withLinks) const {
    std::map<std::uint32_t, ModShare> shares;
    IDemandSimulatorHost* h = host();
    if (!h) return shares;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> buildings;
    h->CountedBuildings(buildings);
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> counts;
    for (const auto& building : buildings) ++counts[building];
    for (const auto& [building, count] : counts) {
        const auto [type, wealth] = building;
        cGZPersistResourceKey key;
        cISCPropertyHolder* exemplar = h->BuildingKeyFromType(type, key) ? h->LoadExemplar(key) : nullptr;
        if (!exemplar) continue;
        bool ignore = false;                        // such a lot changes no total (DoMessage)
        cSCPropertyHelp::GetPropertyValue(exemplar, kDemandPropBuildingIgnoreCapacity, ignore);
        std::vector<std::uint32_t> pairs;
        for (const EffectTable& table : kEffectTables) {   // what AddAgentEffect counts for the lot
            if (ignore || !h->PairsWithoutMods(key, table.pairs, pairs)) continue;
            std::vector<std::uint32_t> today;
            cSCPropertyHelp::GetPropertyValue(exemplar, table.pairs, today);
            for (const auto& [values, times] : {std::pair{&today, count}, std::pair{&pairs, -count}})
                for (const DemandAgentEffect& effect : EffectsOf(exemplar, table, *values)) {
                    shares[effect.id].changed += static_cast<float>(times) * effect.supply;
                    shares[effect.id].demand += static_cast<float>(times) * effect.demand;
                }
        }
        h->ReleaseExemplar(exemplar);
        std::uint32_t developerType = 0;
        std::int32_t capacity = 0;
        if (ignore || !CapacityOf(type, wealth, developerType, capacity)) continue;
        ModShare& share = shares[developerType];
        share.whole += static_cast<float>(count * capacity);
        if (!h->PairsWithoutMods(key, kDemandPropBuildingCapacities, pairs)) continue;
        std::int32_t without = 0;
        for (std::size_t i = 0; i + 1 < pairs.size(); i += 2)
            if (pairs[i] == developerType) without = static_cast<std::uint16_t>(pairs[i + 1]);   // as the building's profile reads them
        share.changed += static_cast<float>(count * (capacity - without));
    }
    for (const auto& [id, link] : links_) {   // a link whose percent a mod changes: what the other percent passed on
        if (!withLinks) break;
        const auto owner = link.percent == link.shipped ? demands_.end() : demands_.find(id);
        if (owner == demands_.end() || !owner->second) continue;
        if (link.type == kDemandPropLinkSupply) shares[link.targetId].demand += owner->second->QuerySupplyValue() * (link.percent - link.shipped);
        else if (link.type == kDemandPropLinkHi) shares[link.targetId].demand += owner->second->QueryDemandValue() * (link.percent - link.shipped);
    }
    return shares;
}

namespace {
constexpr std::uint32_t kCountedRecordVersion = 1;
bool PassesOnChanges(std::uint32_t linkType) { return linkType == 0x47bb3f30 || linkType == 0x47bb3f31 || linkType == 0x47bb3f32 || linkType == 0x47bb3f50; }
std::uint32_t FloatBits(float value) { std::uint32_t bits; std::memcpy(&bits, &value, 4); return bits; }
float BitsFloat(std::uint32_t bits) { float value; std::memcpy(&value, &bits, 4); return value; }
}  // namespace

// What the lots in use add to the totals with today's figures: the same sums as the lot-state message (DoMessage), without the
// share of a port that depends on its traffic.
DemandCounted cSC4DemandSimulator::Counted() const {
    DemandCounted out;
    IDemandSimulatorHost* h = host();
    if (!h) return out;
    h->LotsInUse([&](std::uint32_t buildingType, std::uint32_t wealth, cISCPropertyHolder* building) {
        bool ignore = false;
        if (building) cSCPropertyHelp::GetPropertyValue(building, kDemandPropBuildingIgnoreCapacity, ignore);
        if (buildingType == 0 || ignore) return;
        if (const auto effects = g_agentEffectMap.find(buildingType); effects != g_agentEffectMap.end())
            for (const DemandAgentEffect& effect : effects->second) {
                out.buildings[effect.id].supply += effect.supply;
                out.buildings[effect.id].demand += effect.demand;
            }
        const DemandBuildingProfile* profile = h->BuildingProfile(buildingType);
        if (!profile || profile->purpose == 0) return;
        const std::uint32_t developerType = h->DeveloperType(profile->purpose, static_cast<std::int32_t>(wealth));
        for (const auto& capacities : profile->capacities)
            if (const auto it = capacities.find(developerType); it != capacities.end()) out.buildings[developerType].supply += it->second;
    });
    for (const auto& [owner, link] : links_) {
        if (!PassesOnChanges(link.type)) continue;
        if (float& share = out.links[{owner, link.type, link.targetId}]; link.type == kDemandPropLinkSum) share = 1;
        else share += link.percent;
    }
    return out;
}

std::vector<std::uint32_t> cSC4DemandSimulator::CountedRecord() const {
    DemandCounted counted = Counted();
    // Write leaves the built-in mods' share out of the totals, so the record names the figures without it: the game without this
    // record then reads the city as its own, and a build that reads it adds the share of its own mods (CorrectTotals).
    for (const auto& [id, share] : ModShares(false)) {
        if (share.changed == 0.0f && share.demand == 0.0f) continue;
        counted.buildings[id].supply -= share.changed;
        counted.buildings[id].demand -= share.demand;
    }
    for (const auto& [owner, link] : links_)
        if (link.percent != link.shipped && (link.type == kDemandPropLinkSupply || link.type == kDemandPropLinkHi))
            counted.links[{owner, link.type, link.targetId}] += link.shipped - link.percent;
    std::vector<std::uint32_t> words{kCountedRecordVersion, static_cast<std::uint32_t>(counted.buildings.size())};
    for (const auto& [id, totals] : counted.buildings)
        words.insert(words.end(), {id, FloatBits(static_cast<float>(totals.supply)), FloatBits(static_cast<float>(totals.demand))});
    words.push_back(static_cast<std::uint32_t>(counted.links.size()));
    for (const auto& [link, share] : counted.links)
        words.insert(words.end(), {std::get<0>(link), std::get<1>(link), std::get<2>(link), FloatBits(share)});
    return words;
}

bool cSC4DemandSimulator::ReadCountedRecord(const std::vector<std::uint32_t>& words, DemandCounted& out) {
    out = {};
    if (words.size() < 3 || words[0] != kCountedRecordVersion) return false;
    std::size_t at = 2;
    const std::size_t buildings = words[1];
    if (buildings > (words.size() - 3) / 3) return false;
    for (std::size_t i = 0; i < buildings; ++i, at += 3)   // a key twice: damaged
        if (!out.buildings.try_emplace(words[at], DemandCounted::Totals{BitsFloat(words[at + 1]), BitsFloat(words[at + 2])}).second) return false;
    const std::size_t links = words[at++];
    if (words.size() - at != links * 4) return false;
    for (std::size_t i = 0; i < links; ++i, at += 4)
        if (!out.links.try_emplace({words[at], words[at + 1], words[at + 2]}, BitsFloat(words[at + 3])).second) return false;
    for (const auto& [id, totals] : out.buildings) if (!std::isfinite(totals.supply) || !std::isfinite(totals.demand)) return false;
    for (const auto& [link, share] : out.links) if (!std::isfinite(share)) return false;
    return true;
}

int cSC4DemandSimulator::CorrectTotals(const DemandCounted& saved) {
    const DemandCounted now = Counted();
    std::map<std::uint32_t, DemandCounted::Totals> change;
    // the sums go through the record as floats, so they are compared as floats
    const auto add = [&change](const std::map<std::uint32_t, DemandCounted::Totals>& totals, int sign) {
        for (const auto& [id, t] : totals) {
            change[id].supply += sign * static_cast<double>(static_cast<float>(t.supply));
            change[id].demand += sign * static_cast<double>(static_cast<float>(t.demand));
        }
    };
    add(now.buildings, 1);
    add(saved.buildings, -1);
    // what a link passed on so far is its share of the owner's total
    const auto addLinks = [&](const DemandCounted& counted, int sign) {
        for (const auto& [link, share] : counted.links) {
            const auto& [owner, type, target] = link;
            if (type == 0x47bb3f50) {   // the owner is the sum of its targets
                const cSC4Demand* part = DemandAt(target);
                if (!part) continue;
                change[owner].supply += sign * static_cast<double>(part->QuerySupplyValue());
                change[owner].demand += sign * static_cast<double>(part->QueryDemandValue());
                continue;
            }
            const cSC4Demand* source = DemandAt(owner);
            if (!source) continue;
            const double passed = sign * static_cast<double>(share) * (type == 0x47bb3f32 ? source->QueryDemandValue() : source->QuerySupplyValue());
            (type == 0x47bb3f31 ? change[target].supply : change[target].demand) += passed;
        }
    };
    addLinks(now, 1);
    addLinks(saved, -1);
    int changed = 0;
    for (const auto& [id, t] : change) {
        cSC4Demand* demand = DemandAt(id);
        const bool supply = std::fabs(t.supply) > 0.01, wanted = std::fabs(t.demand) > 0.01;
        if (!demand || (!supply && !wanted)) continue;
        if (supply) demand->AddToSupplyValue(static_cast<float>(t.supply));
        if (wanted) demand->AddToDemandValue(static_cast<float>(t.demand));
        ++changed;
    }
    if (changed) DoDemandIndexLinks();
    return changed;
}

// In a city nothing interfered with, industry's totals are its buildings' jobs, give or take a few. A total further off than that,
// or below zero, was counted with other figures than the buildings have now.
int cSC4DemandSimulator::CorrectIndustryTotals() {
    const DemandCounted now = Counted();
    int changed = 0;
    for (std::uint32_t id : {0x4100u, 0x4200u, 0x4300u, 0x4400u}) {
        cSC4Demand* demand = DemandAt(id);
        if (!demand) continue;
        const auto it = now.buildings.find(id);
        const double jobs = it == now.buildings.end() ? 0 : it->second.supply;
        const double total = demand->QuerySupplyValue() + demand->QueryNewSupply();
        if (!FarFromBuildings(total, jobs, std::fabs(total - jobs))) continue;
        demand->AddToSupplyValue(static_cast<float>(jobs - total));
        ++changed;
    }
    if (changed) DoDemandIndexLinks();
    return changed;
}

void cSC4DemandSimulator::GetLocalPopulationSummary(std::map<std::uint32_t, int>& out) const {
    out.clear();
    for (const auto& entry : demands_) {
        cSC4Demand* demand = entry.second;
        if (!demand) continue;
        const std::int32_t regionUse = demand->GetRegionUse();
        if (regionUse == 2) out[entry.first] = static_cast<int>(demand->QueryDemandValue());
        else if (regionUse == 1) out[entry.first] = static_cast<int>(demand->QuerySupplyValue());
    }
}

// ---------------------------------------------------------------------------------------------------------
// messages
// ---------------------------------------------------------------------------------------------------------

bool cSC4DemandSimulator::DoMessage(cIGZMessage2* message) {
    if (!message) return true;
    const std::uint32_t type = message->GetType();
    if (std::getenv("SC4_DEMANDDEBUG")) {
        static std::map<std::uint32_t, int> seen;
        const int n = ++seen[type];
        if (n <= 3 || n % 50 == 0) std::fprintf(stderr, "demand: message %08x #%d\n", type, n);
    }
    auto* payload = static_cast<cIGZMessage2Standard*>(message);
    switch (type) {
    case kDemandMessageInterval0:
        SimulatorBegin();
        break;
    case kDemandMessageDay:
        DoIdle(kDemandDefaultDayInterval);
        DoDailySimulation();
        break;
    case kDemandMessageMonth:
        DoMonthlySimulation();
        break;
    case kDemandMessageIdleTime:
        DoIdle(static_cast<std::uint32_t>(payload->GetData3()));
        break;
    case kDemandMessageConnectionCreated:
    case kDemandMessageConnectionDeleted:
        // The original reads all three payload words and discards them.
        (void)payload->GetData1();
        (void)payload->GetData2();
        (void)payload->GetData3();
        ResetRegionalDemands(false);
        break;
    case kDemandMessageReadTunables:
        ReadSimulatorTunableValues();
        break;
    case kDemandMessageIndexLinks:
        DoDemandIndexLinks();
        DoDemandIndexLinks();
        break;
    case kDemandMessageLotStateChanged: {
        cIGZUnknown* unknown = payload->GetIGZUnknown();
        if (!unknown) break;
        // The object is resolved through the host (the port's lot is a plain class, not the IDemandLotState view the cast assumed).
        std::uint32_t lotBuildingType = 0;
        cISCPropertyHolder* holder = nullptr;
        if (!g_host || !g_host->MessageLot(unknown, lotBuildingType, holder)) break;
        const std::uint64_t oldState = payload->GetData1();
        const std::uint64_t newState = payload->GetData2();
        std::uint32_t buildingType = static_cast<std::uint32_t>(payload->GetData3());
        const std::uint32_t wealth = static_cast<std::uint32_t>(payload->GetData4());   // the lot's wealth (GOG 0x006a9470)
        const bool oldOccupied = (oldState & 0xfeu) == 2u;
        const bool newOccupied = (newState & 0xfeu) == 2u;
        if (oldOccupied == newOccupied) break;
        if (buildingType == 0) {
            buildingType = lotBuildingType;
            if (buildingType == 0) break;
        }
        bool ignore = false;
        if (holder) {
            cSCPropertyHelp::GetPropertyValue(holder, kDemandPropBuildingIgnoreCapacity, ignore);
            if (ignore) break;
        }
        AddAgentEffect(buildingType, newOccupied, SC4Percentage(1.0f));
        UpdateCapacity(buildingType, wealth, newOccupied);
        break;
    }
    default:
        break;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------
// persistence
// ---------------------------------------------------------------------------------------------------------

namespace {
// The serializable view of one demand in a city file (class 0x8990c12d): cSC4Demand is plain C++ in the port and owned
// by the simulator's map, so the view only borrows it; the serializer's references keep the view alive through the save.
class DemandSerializable final : public cIGZSerializable {
public:
    DemandSerializable(const cSC4Demand* demand, float supplyShare, float demandShare, bool sliderCity)
        : demand_(const_cast<cSC4Demand*>(demand)), supplyShare_(supplyShare), demandShare_(demandShare), sliderCity_(sliderCity) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZSerializable) { *out = static_cast<cIGZSerializable*>(this); AddRef(); return true; }
        if (iid == kGZIID_PlainObject) { *out = demand_; return true; }
        *out = nullptr;
        return false;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { if (--refs_ == 0) { delete this; return 0; } return refs_; }
    bool Write(cIGZOStream& stream) const override { return demand_->WriteWithout(stream, supplyShare_, demandShare_, sliderCity_); }
    bool Read(cIGZIStream& stream) override { return demand_->Read(stream); }
    std::uint32_t GetGZCLSID() const override { return demand_->GetGZCLSID(); }
private:
    cSC4Demand* demand_;
    float supplyShare_, demandShare_;
    bool sliderCity_;
    std::uint32_t refs_ = 0;
};
}  // namespace

bool cSC4DemandSimulator::Write(cIGZOStream& stream) const {
    if (stream.GetError()) return false;
    stream.SetUint16(2);
    stream.SetFloat32(value128_);
    stream.SetFloat32(value12c_);
    stream.SetFloat32(value130_);
    stream.SetFloat32(value134_);
    stream.SetUint32(static_cast<std::uint32_t>(demands_.size()));
    void* dbStream = nullptr;
    const bool references = stream.QueryInterface(kGZIID_cISC4DBSegmentOStream, &dbStream) && dbStream;
    if (dbStream) static_cast<cIGZUnknown*>(dbStream)->Release();
    const std::map<std::uint32_t, ModShare> shares = ModShares();   // empty while no built-in mod changes what buildings count for
    const bool sliderCity = host() && host()->SliderCity();
    for (const auto& entry : demands_) {
        stream.SetUint32(entry.first);
        if (!entry.second) return false;
        const auto it = shares.find(entry.first);
        const ModShare share = it == shares.end() ? ModShare{} : it->second;
        const bool mark = sliderCity && entry.first == demands_.begin()->first;   // the city's one mark stands in its first record
        if (references) {   // a city file: each demand is its own object, referenced here (as Read reads it)
            cRZAutoRefCount<cIGZSerializable> view(new DemandSerializable(entry.second, share.changed, share.demand, mark));
            if (!SC4WriteGZSerializable(stream, view.get())) return false;
        } else if (!entry.second->WriteWithout(stream, share.changed, share.demand, mark)) {
            return false;
        }
    }
    stream.SetUint32(static_cast<std::uint32_t>(previousCensus_.size()));
    for (const auto& entry : previousCensus_) {
        stream.SetUint32(entry.first);
        stream.SetFloat32(entry.second);
    }
    return !stream.GetError();
}

bool cSC4DemandSimulator::Read(cIGZIStream& stream) {
    if (stream.GetError()) return false;
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version >= 3) return false;
    readFromStream_ = true;
    if (version != 2) {
        std::uint32_t legacy = 0;
        stream.GetUint32(legacy);
        stream.GetUint32(legacy);
        stream.GetUint32(legacy);
        stream.GetUint32(legacy);
    }
    stream.GetFloat32(value128_);
    stream.GetFloat32(value12c_);
    stream.GetFloat32(value130_);
    stream.GetFloat32(value134_);
    std::uint32_t demandCount = 0;
    stream.GetUint32(demandCount);
    // In a city file every demand is its own object of class 0x8990c12d and the simulator stores a reference to it (id + class id);
    // plain streams (the unit tests) carry the demand inline.
    void* dbStream = nullptr;
    const bool references = stream.QueryInterface(kGZIID_cISC4DBSegmentIStream, &dbStream) && dbStream;
    if (dbStream) static_cast<cIGZUnknown*>(dbStream)->Release();
    for (std::uint32_t i = 0; i < demandCount; ++i) {
        std::uint32_t id = 0;
        stream.GetUint32(id);
        auto* demand = new cSC4Demand(this);
        if (references) {
            void* raw = nullptr;
            if (!SC4ReadGZSerializable(stream, kGZIID_cIGZSerializable, &raw, false)) {
                delete demand;
                return false;
            }
            // The referenced object's own record may come later in the file (the original keeps the object itself, so it
            // sees the values whenever they arrive); the state is copied once the city is loaded, in Init.
            auto* object = static_cast<cIGZSerializable*>(raw);
            if (object) pendingDemandObjects_.emplace_back(demand, object);   // keeps the reference SC4ReadGZSerializable gave
        } else if (!demand->Read(stream)) {
            delete demand;
            return false;
        }
        demands_[id] = demand;
    }
    std::uint32_t censusCount = 0;
    stream.GetUint32(censusCount);
    for (std::uint32_t i = 0; i < censusCount; ++i) {
        std::uint32_t key = 0;
        float value = 0.0f;
        stream.GetUint32(key);
        stream.GetFloat32(value);
        previousCensus_[key] = value;
    }
    return !stream.GetError();
}

}  // namespace sc4
