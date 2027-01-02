// The traffic automata's city services (sc4::ITrafficAutomatonHost: the traffic network map, the city's cells, their automata
// manager, saved network occupant references) and the car's view of its automata manager (ITrafficAutomataManager over
// cSC4TrafficAutomataManager). In the original the car calls its manager directly.
#include <cmath>
#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <string>

#include "app/NativeAudio.h"
#include "app/NativeLighting.h"
#include "app/NativeAutomataViews.h"
#include "app/NativeDemolition.h"   // CityNeighborsSimulator
#include "sc4/CellKey.h"
#include "sc4/NeighborConnection.h"
#include "sc4/NeighborsSimulator.h"
#include "app/NativeCity.h"
#include "sc4/LightingManager.h"
#include "sc4/AutomataManager.h"
#include "sc4/DBSegment.h"
#include "sc4/DynamicParticleEffect.h"
#include "sc4/DynamicParticleSystem.h"
#include "sc4/Pedestrian.h"
#include "app/NativeMods.h"
#include "sc4/PedestrianManager.h"
#include "sc4/TrafficAutomataManager.h"
#include "sc4/TrafficAutomaton.h"
#include "sc4/SCPropertyHelp.h"
#include "sc4/ServiceLocator.h"
#include "sc4audio/AEMSEvents.h"
#include "sc4/TrafficNetworkMap.h"
#include "sc4/TrafficSimulator.h"
#include "sc4/SpecialVehicles.h"
#include "sc4/Train.h"
#include "sc4/PathInfo.h"
#include "sc4/Vehicle.h"
#include "sc4/VehicleManager.h"
#include "sc4/OccupantManager.h"
#include "sc4/FloraOccupant.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/PowerPoleOccupant.h"
#include "sc4/cSC4SimGrid.h"
#include "sc4/cSTETerrain.h"
#include "sc4/Lot.h"
#include "sc4/ZoneDeveloper.h"
#include "sc4/VisualEffect.h"
#include "sc4/EffectsManager.h"
#include "sc4/cSC4City.h"


namespace native {
sc4::ITrafficSimulatorApi* NativeTrafficSimulatorApi();   // below
}  // namespace native

namespace native {
const sc4::tAutomataPlayerDriveParams* NativePlayerDriveParams(sc4::cSC4Automaton* automaton);   // app/NativePlayerDrive.cpp
// app/NativeCrime.cpp: the crime simulator's incident list as the crime layer reads it.
bool NativeCrimeIncidents(std::vector<sc4::ITrafficNetworkManagerApi::CrimeIncidentCell>& out);
void NativeSetCrimeVisualsCreated(std::uint32_t index, bool created);
}
namespace native {
sc4::ITrafficAutomatonOccupant* NativeTrafficPiece(sc4::cISC4Occupant* occupant);   // app/NativeTrafficNetworkMap.cpp
sc4::ITrafficNetworkMapLot* NativeTrafficLotAt(int cellX, int cellZ);
float NativeVolcanoLavaAt(float x, float z);                                           // app/NativeRiot.cpp                 // app/NativeTrafficNetworkMap.cpp
void NativeOccupantsInBox(const float* lo, const float* hi, std::uint32_t type, int count, std::vector<sc4::cISC4Occupant*>& out);
int NativeZipperPieceType(sc4::ITrafficAutomatonOccupant* occupant);                   // app/NativeTrafficNetworkMap.cpp
bool NativeLotBuildingInGroup(void* lot, std::uint32_t group);
void NativePostCityMessage(std::uint32_t type, std::uint32_t data1, std::uint32_t data2);
bool NativeDisasterOngoing();                                                         // app/NativeRiot.cpp
bool NativeStartArson(sc4::cISC4Occupant* building);                                 // app/NativeDisasters.cpp
bool NativeProjectToViewport(const float* xyz, float out[3]);                         // app/NativeAutomataManagerHost.cpp

namespace {
using namespace sc4;

// The driven vehicle's body in the dynamic particle system (i386 0x000cf428..0x000cf493): a kinematic 2 x 2 x 2 box
// (inverse mass 1e-7) at the vehicle, which the vehicle moves itself through the body's float record.
class DrivenParticle final : public ITrafficParticle {
public:
    explicit DrivenParticle(cSC4DynamicParticle* particle) : particle_(particle) {}
    float* Fields() override { return particle_ ? particle_->Fields() : nullptr; }
    cSC4DynamicParticle* Particle() const { return particle_; }
private:
    cSC4DynamicParticle* particle_;
};
class DrivenParticleSystem final : public ITrafficParticleSystem {
public:
    ITrafficParticle* AddParticle(const cS3DVector3& position) override {
        cSC4DynamicParticleSystem* system = cSC4DynamicParticleEffect::DynamicSystem();
        if (!system) return nullptr;
        cSC4RigidBodySimulator2D::ObjectDesc desc;
        desc.x = position.x;
        desc.y = position.z;
        desc.height = position.y;
        desc.halfX = 1.0f;
        desc.halfY = 1.0f;
        desc.halfHeight = 1.0f;
        const std::uint32_t inverseMassBits = 0x33d6bf95u;   // 1e-7: kinematic
        std::memcpy(&desc.inverseMass, &inverseMassBits, sizeof desc.inverseMass);
        return new DrivenParticle(system->AddParticle(desc, nullptr));
    }
    void DeleteParticle(ITrafficParticle* particle) override {   // HandleExitState (i386 0x000cf331)
        auto* driven = static_cast<DrivenParticle*>(particle);
        if (!driven) return;
        cSC4DynamicParticleSystem* system = cSC4DynamicParticleEffect::DynamicSystem();
        if (system && driven->Particle()) system->DeleteParticle(driven->Particle());
        delete driven;
    }
    void Shutdown() override {   // ShutdownDynamicParticleSystem (i386 0x000cf33d); the automaton drops its pointer
        cSC4DynamicParticleEffect::ShutdownDynamicParticleSystem();
        delete this;
    }
};

// The car's view of its automata manager (the slots cSC4TrafficAutomaton calls).
class ManagerFace final : public ITrafficAutomataManager {
public:
    explicit ManagerFace(cSC4TrafficAutomataManager* manager) : manager_(manager) {}
    bool IsTrafficAutomaton(cSC4Automaton* automaton) const override { return manager_->IsTrafficAutomaton(AutomatonView(automaton)); }
    void SetCurrentLayer(std::uint32_t layer) override { layer_ = layer; }
    // The original reads the layer's clock (vslot 0x180) and asks for the edge density (vslot 0x270) with it.
    void ComputeEdgeWeights(ITrafficAutomatonOccupant* occupant, TrafficTileInfo* tile, std::uint32_t layer, float* weights) override {
        const auto populate = static_cast<PopulateLayer>(layer);
        manager_->GetEdgeDensity(occupant, tile, populate, manager_->GetClockMultiplier(populate), reinterpret_cast<float(*)[4]>(weights));
    }
    std::uint32_t GetTravelType(cSC4Automaton* automaton) override {   // vslot 0x250
        return std::uint32_t(manager_->GetDefaultPathType(TrafficAutomatonView(AutomatonView(automaton))));
    }
    double GetLayerDensity(std::uint32_t layer) override { return manager_->GetEdgeDensityMultiplier(static_cast<PopulateLayer>(layer)); }
    cSC4TrafficEffectManager* EffectManager() override { return &manager_->EffectManager(); }
    cSC4Automaton* CreateAutomaton(std::uint32_t group, const cS3DVector3& position, std::uint32_t flags, std::uint8_t priority) override {
        IAutomataAutomaton* made = manager_->CreateAutomaton(group, position, flags, cGZPersistResourceKey{}, nullptr, priority, nullptr);
        return made ? AutomatonOf(made) : nullptr;
    }
private:
    cSC4TrafficAutomataManager* manager_;
    std::uint32_t layer_ = 0;
};

template <class T> T* Component(CityComponent c) {
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(c) : nullptr;
    return object ? dynamic_cast<T*>(object) : nullptr;
}

// One host per automata manager kind; Base is the automaton class's host interface (the pedestrian's adds four services).
template <class Base> class TrafficHostOf : public Base {
public:
    explicit TrafficHostOf(CityComponent manager) : manager_(manager) {}
    cSC4TrafficNetworkMap* TrafficNetworkMap() override { return Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork); }
    float CitySizeX() override { cSC4City* c = HostCity(); return c ? float(c->CellCountX()) * 16.0f : 0.0f; }
    float CitySizeZ() override { cSC4City* c = HostCity(); return c ? float(c->CellCountZ()) * 16.0f : 0.0f; }
    void PositionToCell(float x, float z, int& cellX, int& cellZ) override {
        cellX = int(x / 16.0f);
        cellZ = int(z / 16.0f);
    }
    int CityCellsX() override { cSC4City* c = HostCity(); return c ? c->CellCountX() : 0; }
    int CityCellsZ() override { cSC4City* c = HostCity(); return c ? c->CellCountZ() : 0; }
    ITrafficAutomataManager* TrafficAutomataManager() override {
        auto* manager = Component<cSC4TrafficAutomataManager>(manager_);
        if (!manager) return nullptr;
        auto& face = faces_[manager];
        if (!face) face = std::make_unique<ManagerFace>(manager);
        return face.get();
    }
    cISC4PathFinder* PathFinder() override {   // SL::spTrafficSim CreatePathFinder (one reference)
        ITrafficSimulatorApi* simulator = NativeTrafficSimulatorApi();
        return simulator ? simulator->CreatePathFinder() : nullptr;
    }
    void NeighborConnectionCells(std::vector<std::int32_t>& cells) override {
        cells.clear();
        sc4::cSC4NeighborsSimulator* neighbors = CityNeighborsSimulator();
        if (!neighbors) return;
        for (std::uint32_t kind : {3u, 0xcu, 8u, 2u, 10u}) {
            sc4::ConnectionList connections;
            neighbors->GetConnectionsOfType(kind, connections);
            for (const auto& connection : connections) {
                if (!connection) continue;
                int x = 0, z = 0;
                connection->GetConnectionCell(x, z);
                cells.push_back(x);
                cells.push_back(z);
            }
        }
    }
    void StartAudioEvent(std::uint32_t event) override {
        if (cISC4AEMSEvents* events = AemsEvents()) events->StartSound(static_cast<cISC4AEMSEvents::AEMSEventType>(event));
    }
    void StopAudioEvent(std::uint32_t event) override {
        if (cISC4AEMSEvents* events = AemsEvents()) events->EndSound(static_cast<cISC4AEMSEvents::AEMSEventType>(event));
    }
    void SetAudioWobble(float percentage) override {
        if (cISC4AEMSEvents* events = AemsEvents()) events->SetParamWobble(sc4::SC4Percentage(percentage));
    }
    void PlaySoundAt(std::uint32_t soundId, const cS3DVector3& position) override {   // cSC4AudioSoundManager StartSound + SetSoundPosition
        if (!SoundSystemAvailable()) return;
        const std::uint32_t instance = NewSoundInstanceId();
        PostSoundSystemEvent(0xea451903, soundId, instance);
        auto coordinate = [](float v) {   // truncated through a 64-bit integer, as SetSoundPosition sends them
            return (v > -9.2e18f && v < 9.2e18f) ? static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int64_t>(v))) : 0u;
        };
        PostSoundSystemEvent(0xca45190f, instance, coordinate(position.x), coordinate(position.y), coordinate(position.z));
    }
    static cISC4AEMSEvents* AemsEvents() {   // SL::AEMS(); nothing without an audio event system
        cIGZUnknown* service = SL::AEMS();
        void* raw = nullptr;
        if (!service || !service->QueryInterface(kGZIID_cISC4AEMSEvents, &raw) || !raw) return nullptr;
        auto* events = static_cast<cISC4AEMSEvents*>(raw);
        events->Release();   // SL::AEMS() keeps the service
        return events;
    }
    // cSC4TrafficAutomaton::HandleEnterState (i386 0x000cf41c): the player-driven vehicle joins the dynamic particle system.
    ITrafficParticleSystem* CreateParticleSystem() override {
        return sc4::cSC4DynamicParticleEffect::InitDynamicParticleSystem() ? new DrivenParticleSystem() : nullptr;
    }
    // A saved car's network occupant reference, as the map's view of the piece (one reference).
    ITrafficAutomatonOccupant* ReadNetworkOccupant(cIGZIStream& stream) override {
        void* raw = nullptr;
        SC4ReadGZSerializable(stream, kGZIID_cIGZSerializable, &raw, false);
        if (!raw) return nullptr;
        auto* object = static_cast<cIGZUnknown*>(raw);
        void* occupant = nullptr;
        ITrafficAutomatonOccupant* piece = nullptr;
        if (object->QueryInterface(0x26bb767e, &occupant) && occupant) {   // cISC4Occupant
            piece = NativeTrafficPiece(static_cast<cISC4Occupant*>(occupant));
            static_cast<cISC4Occupant*>(occupant)->Release();
        }
        object->Release();
        return piece;
    }
    // The automata managers' tuning (AutomataTuning(), filled by ReadTuningParameters from the tuning exemplar).
    const TrafficAutomatonTuning* Tuning() override {
        const AutomataTuningGlobals& t = AutomataTuning();
        tuning_.desiredLookaheadCount = t.f21a64;   // 0x100b21a64
        tuning_.lookaheadPenalty = t.f21a68;        // 0x100b21a68
        tuning_.junctionDuration = t.f219a4;        // 0x100b219a4
        tuning_.fadeDuration = t.f219b4;            // 0x100b219b4
        tuning_.dispatchDistance = t.f219f4;        // 0x100b219f4
        return &tuning_;
    }
private:
    CityComponent manager_;
    TrafficAutomatonTuning tuning_;
    std::map<cSC4TrafficAutomataManager*, std::unique_ptr<ManagerFace>> faces_;
};

// cISC4TrafficSimulator as the traffic automata managers read it: a cell's 4x4 edge counts (GetTrafficEdgeDensity's last table;
// the evening direction for a negative clock).
class SimulatorApi final : public ITrafficSimulatorApi {
public:
    std::uint32_t AddRef() override { return 2; }   // the city keeps the simulator
    std::uint32_t Release() override { return 1; }
    const std::uint16_t* GetEdgeCountTable(ITrafficNetworkMapOccupant*, unsigned cellX, unsigned cellZ, unsigned travelType, bool evening) override {
        auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
        return simulator ? simulator->GetTrafficEdgeDensity(int(cellX), int(cellZ), int(travelType), evening).last.data() : nullptr;
    }
    float GetCapacity(int simNetworkType, int cellX, int cellZ) override {
        auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
        return simulator ? simulator->GetCapacity(simNetworkType, cellX, cellZ) : 0.0f;
    }
    cISC4PathFinder* CreatePathFinder() override {
        auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
        return simulator ? simulator->CreatePathFinder() : nullptr;
    }
} g_simulatorApi;

// The traffic network map as the traffic automata managers' population pass reads it, with the per-occupant accumulators.
class NetworkApi final : public ITrafficNetworkManagerApi {
public:
    TrafficTileInfo* GetTileInfoAtCell(int x, int z) override { cSC4TrafficNetworkMap* m = Map(); return m ? m->SafeGetTileInfoAtCell(x, z) : nullptr; }
    TrafficTileInfo* GetFirstTileInfoAtCell(int x, int z) override { return GetTileInfoAtCell(x, z); }
    ITrafficNetworkMapOccupant* FindNetworkOccupant(int x, int z) override { cSC4TrafficNetworkMap* m = Map(); return m ? m->FindNetworkOccupant(x, z) : nullptr; }
    void GetVisibleCellRect(int rect[4]) override {   // the managers' view rectangle in cells (set by NativeAutomataManagerHost)
        for (int i = 0; i < 4; ++i) rect[i] = visible_[i];
    }
    bool GetResponseOccupants(cISC4Occupant* occupant, int maxCells, int minCells, std::uint32_t mask,
                              std::vector<ITrafficNetworkMapOccupant*>& out) override {
        cSC4TrafficNetworkMap* m = Map();
        return m && m->GetSurroundingRoads(out, occupant, maxCells, minCells, mask);
    }
    // The figures are the map's own tile records: they go with the road piece and with the city.
    float& OccupantAutosPerSecond(ITrafficNetworkMapOccupant* o, std::uint32_t type) override {
        cSC4TrafficNetworkMap* m = Map();
        return m ? *m->GetAutosPerSecond(o, type) : NoFigure();
    }
    float& SpawnAccumulator(ITrafficNetworkMapOccupant* o, std::uint32_t layer, std::uint32_t type, std::uint8_t entry, std::uint8_t exit) override {
        cSC4TrafficNetworkMap* m = Map();
        return m ? *m->GetLaneTick(o, layer, type, entry, exit) : NoFigure();
    }
    std::uint32_t LaneAutomataCount(ITrafficNetworkMapOccupant* o, std::uint32_t layer, std::uint32_t key) override {
        cSC4TrafficNetworkMap* m = Map();
        return m ? *m->GetAutomataCount(o, layer, key) : 0;
    }
    std::uint32_t OccupantAutomataCount(ITrafficNetworkMapOccupant* o, std::uint32_t pathType) override {
        cSC4TrafficNetworkMap* m = Map();
        return m ? *m->GetAutomataCount(o, pathType) : 0;
    }
    bool OccupantIsIntersection(ITrafficNetworkMapOccupant* o) override {
        cSC4TrafficNetworkMap* m = Map();
        return m && m->IsIntersection(o);
    }
    int LaneCount(ITrafficNetworkMapOccupant* o, std::uint32_t type, std::uint8_t entry, std::uint8_t exit) override {
        cISC4PathInfo* info = Info(o);
        return info ? info->GetLaneCount(type, entry, exit) : 0;
    }
    bool PathStart(ITrafficNetworkMapOccupant* o, std::uint32_t key, cS3DVector3& out) override {
        cISC4PathInfo* info = Info(o);
        const tPath* path = info ? info->GetPath(key, nullptr) : nullptr;
        if (!path || path->points.empty()) return false;
        out = path->points.front();
        return true;
    }
    bool RandomPathPoint(ITrafficNetworkMapOccupant* o, std::uint32_t type, cRZRandomSuper* random, std::uint32_t& key, cS3DVector3& out) override {
        cISC4PathInfo* info = Info(o);
        return info && info->GetRandomPathWildcard(type, 0xff, 0xff, random, &key, nullptr) && info->GetRandomPathPoint(key, out);
    }
    bool RandomPathKey(ITrafficNetworkMapOccupant* o, std::uint32_t type, cRZRandomSuper* random, std::uint32_t& key) override {
        cISC4PathInfo* info = Info(o);
        return info && info->GetRandomPathWildcard(type, 0xff, 0xff, random, &key, nullptr);
    }
    bool CrimeIncidents(std::vector<CrimeIncidentCell>& out) override { return NativeCrimeIncidents(out); }
    void SetCrimeVisualsCreated(std::uint32_t index, bool created) override { NativeSetCrimeVisualsCreated(index, created); }
    void SetVisibleCells(int x0, int z0, int x1, int z1) { visible_[0] = x0; visible_[1] = z0; visible_[2] = x1; visible_[3] = z1; }
private:
    static cSC4TrafficNetworkMap* Map() { return Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork); }
    static cISC4PathInfo* Info(ITrafficNetworkMapOccupant* o) {
        auto* piece = dynamic_cast<ITrafficAutomatonOccupant*>(o);
        return piece ? piece->GetPathInfoObject() : nullptr;
    }
    static float& NoFigure() {
        static float none = 0.0f;
        none = 0.0f;
        return none;
    }
    int visible_[4] = {0, 0, -1, -1};
} g_networkApi;

// The vehicles' city services (sc4::IVehicleHost). The tuning comes from the automata managers' globals (AutomataTuning(), the
// original's sTuningParams at 0x100b21880: +0x04/+0x08 speed range, +0x1ac/+0x1b0 path offsets, +0x158 network speeds,
// +0x138 curve factor, +0x1b4/+0x1b8 turn limits). The services the native game does not have yet (player drive, accidents,
// effects, disasters) answer as the stub does.
// A visual effect as the vehicle uses it (cISC4VisualEffect slots: 0x18 Start, 0x20 Stop, 0x40 the effect transform).
class VehicleEffectView final : public IVehicleEffect {
public:
    explicit VehicleEffectView(cSC4VisualEffect* effect) : effect_(effect) {}
    ~VehicleEffectView() { effect_->Release(); }
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override { if (--refs_ != 0) return refs_; delete this; return 0; }
    void SetTransform(const float* m) override {
        cS3DTransform t;
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) t.rotation[r][c] = m[r * 4 + c];
        t.translation[0] = m[12]; t.translation[1] = m[13]; t.translation[2] = m[14];
        t.flags = 1;
        effect_->SetEffectTransform(t);
    }
    void SetFlag(bool on) override { effect_->Start(on ? 1 : 0); }
    void Detach(bool final) override { effect_->Stop(final ? 1 : 0); }
private:
    cSC4VisualEffect* effect_;
    std::uint32_t refs_ = 0;
};

class VehicleHost final : public IVehicleHost {
public:
    const VehicleTuning* Tuning() override {
        const AutomataTuningGlobals& t = AutomataTuning();
        tuning_.defaultSpeedMin = static_cast<std::int32_t>(t.f21884);
        tuning_.defaultSpeedMax = static_cast<std::int32_t>(t.f21888);
        tuning_.pathOffsetMin = t.f21a2c;
        tuning_.pathOffsetMax = t.f21a30;
        for (std::size_t i = 0; i < 13; ++i) tuning_.networkSpeed[i] = i < t.f219d8.size() ? t.f219d8[i] : 1.0f;
        tuning_.pathCurveFactor = t.f219b8;
        tuning_.turnDivisor = t.f21a34;
        tuning_.turnMax = t.f21a38;
        tuning_.freightCarsMin = t.f21a42;
        tuning_.freightCarsMax = t.f21a43;
        tuning_.passengerCarsMin = t.f21a44;
        tuning_.passengerCarsMax = t.f21a45;
        tuning_.trainSpeedMin = t.f21a48;
        tuning_.trainSpeedMax = t.f21a4c;
        static const bool show = std::getenv("SC4_TRAFFICSPEED") != nullptr;   // asked once: this is several times a car and step
        static bool printed = false;
        if (show && !printed && tuning_.defaultSpeedMax > 0) {   // the tuning the vehicles drive by, once
            printed = true;
            std::fprintf(stderr, "traffic tuning: speed %d..%d, curve factor %.3f, turn %.3f / %.3f, sim speed x%.2f x%.2f x%.2f (drive x%.2f), network:",
                         tuning_.defaultSpeedMin, tuning_.defaultSpeedMax, tuning_.pathCurveFactor, tuning_.turnDivisor, tuning_.turnMax, t.f21a54,
                         t.f21a58, t.f21a5c, t.f21a60);
            for (float v : t.f219d8) std::fprintf(stderr, " %.2f", v);
            std::fprintf(stderr, "\n");
        }
        return &tuning_;
    }
    // cSC4VehicleManager::sbDefaultCollide (cars follow their leaders) / sbDefaultHeadlights (off until the cheat).
    bool DefaultCollide() override { return true; }
    bool DefaultHeadlights() override { return false; }
    bool SceneLightsOn() override { sc4::cSC4LightingManager* lighting = LightingManager(); return lighting && lighting->IsNight(); }   // SL::spLightingManager slot 0x48
    void ManagerRecalculateLeaders(cSC4Automaton* automaton) override {
        auto* manager = Component<cSC4TrafficAutomataManager>(CityComponent::VehicleManager);
        if (manager && automaton && automaton->FollowerCount() != 0) manager->RecalculateLeaders(TrafficAutomatonView(AutomatonView(automaton)));
    }
    bool IsOccupantGroup(cISC4Occupant* occupant, std::uint32_t group) override { return occupant && occupant->IsOccupantGroup(group); }
    // The automata group chain (GetAutomataGroup, then the parents) up to the first group with player-drive parameters.
    bool FindPlayerDriveParams(cSC4Automaton* a, const tAutomataPlayerDriveParams** out) override {
        *out = nullptr;
        if (!a || !a->GetAutomataGroup()) return false;
        *out = NativePlayerDriveParams(a);
        return true;
    }
    // DoPullOverTick (Windows 0x0055e550): SL::spTrafficSim vslot 0x64 GetConnectionCount(type, x, z)
    int CellAutomatonCount(int travelType, int cellX, int cellZ) override {
        auto* sim = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
        return sim ? sim->GetConnectionCount(travelType, cellX, cellZ) : 0;
    }
    // The traffic network map's tile list of a cell (slot 0x70) through the +0x88 next links: each tile's network occupant
    // (the map keeps the references).
    void OccupantsInCell(int cellX, int cellZ, std::vector<ITrafficAutomatonOccupant*>& out) override {
        auto* map = Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork);
        for (TrafficTileInfo* tile = map ? map->SafeGetTileInfoAtCell(cellX, cellZ) : nullptr; tile; tile = tile->next)
            if (tile->occupant) out.push_back(static_cast<ITrafficAutomatonOccupant*>(tile->occupant));
    }
    // CanDriveOnCell (Windows 0x00561a30): off the city, a water cell, a power pole on the cell or a landfill refuse; a network
    // piece decides alone (a raised one, IsSupportPylonPresent, refuses where it stands over 1 m above the terrain); otherwise a
    // lot in state 2..4 refuses unless it is a farm (zone 7) whose building's bounding box spans at most 10 m.
    bool CanDriveOnCell(int cellX, int cellZ, float x, float z) override {
        cSC4City* city = HostCity();
        if (!city || cellX < 0 || cellZ < 0 || cellX >= city->CellCountX() || cellZ >= city->CellCountZ()) return false;
        cIGZUnknown* terrainObject = city->GetComponent(CityComponent::Terrain);
        void* raw = nullptr;
        if (!terrainObject || !terrainObject->QueryInterface(0xab953253, &raw) || !raw) return false;
        auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
        static_cast<cIGZSerializable*>(raw)->Release();
        if (terrain->CellHasWater(static_cast<std::uint32_t>(cellX), static_cast<std::uint32_t>(cellZ))) return false;
        raw = nullptr;
        cIGZUnknown* occupantsObject = city->GetComponent(CityComponent::OccupantManager);
        if (!occupantsObject || !occupantsObject->QueryInterface(kGZIID_cISC4OccupantManager, &raw) || !raw) return true;
        auto* occupants = static_cast<cISC4OccupantManager*>(raw);
        occupants->Release();
        const int cell[2] = {cellX, cellZ};
        OccupantList poles;
        bool pole = false;
        if (occupants->GetOccupantsByStandardCityCells(poles, cell, cell, kOccupantTypePowerPole, 0xffffffffu)) {
            for (cISC4Occupant* occupant : poles) {
                auto* p = dynamic_cast<cSC4PowerPoleOccupant*>(occupant);
                int px = -1, pz = -1;
                if (p) p->GetCell(px, pz);
                if (px == cellX && pz == cellZ) pole = true;
            }
            occupants->ReleaseOccupantList(poles);
        }
        if (pole) return false;
        auto* map = Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork);
        TrafficTileInfo* tile = map ? map->SafeGetTileInfoAtCell(cellX, cellZ) : nullptr;
        cISC4Occupant* pieceOccupant = tile && tile->occupant ? tile->occupant->AsOccupant() : nullptr;
        auto* piece = dynamic_cast<cSC4NetworkOccupant*>(pieceOccupant);
        if (piece && piece->HasAnyNetworkFlag(0x1f4f)) {
            if (!piece->IsSupportPylonPresent()) return true;
            return !(terrain->GetAltitude(x, z) + 1.0f < piece->GetAltitude(x, z));
        }
        cISC4Occupant* landfill = nullptr;
        if (occupants->GetFirstOccupantByStandardCityCell(landfill, cellX, cellZ, 0x6a11bd2bu) && landfill) {
            landfill->Release();
            return false;
        }
        auto* developer = Component<cSC4ZoneDeveloper>(CityComponent::ZoneDeveloper);
        cSC4Lot* lot = developer ? developer->GetLot(cellX, cellZ, false) : nullptr;
        if (!lot || lot->GetState() <= 1 || lot->GetState() >= 5) return true;
        if (lot->GetZoneType() != 7) return false;
        cIGZUnknown* building = lot->GetBuilding();
        raw = nullptr;
        if (!building || !building->QueryInterface(kGZIID_cISC4Occupant, &raw) || !raw) return true;
        auto* buildingOccupant = static_cast<cISC4Occupant*>(raw);
        float lo[3] = {}, hi[3] = {};
        buildingOccupant->GetBoundingBox(lo, hi);
        buildingOccupant->Release();
        const float dx = hi[0] - lo[0], dy = hi[1] - lo[1], dz = hi[2] - lo[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz) <= 10.0f;
    }
    bool IsInsideCity(float x, float z) override {
        cSC4City* c = HostCity();
        return c && x >= 0.0f && z >= 0.0f && x < float(c->CellCountX()) * 16.0f && z < float(c->CellCountZ()) * 16.0f;
    }
    // DoPlummetTick (Windows 0x0055e1f0): SL::spTerrain vslot 0x78 GetWaterLevel(x, z)
    float SurfaceHeight(float x, float z) override {
        cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(CityComponent::Terrain) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return 0.0f;
        auto* terrain = static_cast<cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
        const float level = terrain->GetWaterLevel(x, z);
        static_cast<cIGZSerializable*>(raw)->Release();
        return level;
    }
    void CellToWorld(int cellX, int cellZ, float& x, float& z) override { x = float(cellX) * 16.0f; z = float(cellZ) * 16.0f; }
    // the lot of the cell (lot manager vslot 0x18) and its bounding cells (lot vslot 0x70)
    bool LotBoundingRectAtCell(int cellX, int cellZ, std::int32_t rect[4]) override {
        auto* developer = Component<cSC4ZoneDeveloper>(CityComponent::ZoneDeveloper);
        cSC4Lot* lot = developer ? developer->GetLot(cellX, cellZ, false) : nullptr;
        if (!lot) return false;
        lot->GetBoundingRect(rect);
        return true;
    }
    // SL::spEffectsManager vslot 0x30 CreateVisualEffect(name): the vehicle's splash, crash and injured effects
    IVehicleEffect* CreateNamedEffect(const char* name) override {
        auto* effects = dynamic_cast<cSC4EffectsManager*>(SL::spEffectsManager);
        cSC4VisualEffect* effect = nullptr;
        if (!effects || !effects->CreateVisualEffect(name, &effect) || !effect) return nullptr;
        auto* view = new VehicleEffectView(effect);   // takes the creation reference
        view->AddRef();
        return view;
    }
    // cSC4TrafficAutomataManager::CreateAccident: the manager keeps the accident (the port's traffic effect is not a COM object,
    // so the vehicle holds no reference to it)
    cIGZUnknown* CreateAccident(cISC4Occupant* o, std::int32_t type, std::uint32_t duration) override {
        if (auto* manager = Component<cSC4TrafficAutomataManager>(CityComponent::VehicleManager)) manager->CreateAccident(o, type, duration);
        return nullptr;
    }
    // SL::spOccupantManager vslot 0x90 GetOccupantsByBBox(list, lo, hi, type, count); the references go to the caller. The
    // automata are in the occupant manager as in the original (cSC4Automaton::PlaceInOccupantManager).
    void OccupantsInBox(const float* lo, const float* hi, std::uint32_t type, int count, std::vector<cISC4Occupant*>& out) override {
        NativeOccupantsInBox(lo, hi, type, count, out);
    }
    bool DisasterOngoing() override { return NativeDisasterOngoing(); }
    bool CheckRailAccident(int cellX, int cellZ) override {
        auto* sim = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
        return sim && sim->CheckRailAccident(cellX, cellZ);
    }
    void PostRailAccidentMessage(int cellX, int cellZ) override { NativePostCityMessage(0x0c05e4cd, std::uint32_t(cellX), std::uint32_t(cellZ)); }
    int ZipperPieceType(ITrafficAutomatonOccupant* occupant) override { return NativeZipperPieceType(occupant); }
    bool IsLotAtCell(int cellX, int cellZ) override { return NativeTrafficLotAt(cellX, cellZ) != nullptr; }
    bool IsLotBuildingInGroup(void* lot, std::uint32_t group) override { return NativeLotBuildingInGroup(lot, group); }
    // port (mod "realistic"): with realistic.slowcars=0 the cars keep their speed, and `slowcars` still counts the jammed cells
    float PassingCarShare(ITrafficAutomatonOccupant* piece, bool& jammed) override {
        jammed = false;
        auto* simulator = BuiltinModOn("realistic") ? Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator) : nullptr;
        if (!simulator) return 1.0f;
        std::uint32_t x = 0, z = 0;
        piece->GetOccupiedCell(x, z);
        const float load = simulator->PeakLoad(static_cast<int>(x), static_cast<int>(z));
        jammed = load > 1.5f;
        const float floor = NativeSlowCarFloor();
        return floor < 0.0f ? 1.0f : simulator->RoadSpeedShare(load, floor);
    }
    float PlayerDriveDisasterDamage(float x, float z) override { return NativeVolcanoLavaAt(x, z); }
    cSC4Automaton* CollidingAutomaton(cSC4Automaton* automaton, float distance) override {
        auto* manager = Component<cSC4TrafficAutomataManager>(CityComponent::VehicleManager);
        IAutomataAutomaton* hit = manager && automaton ? manager->GetCollidingAutomaton(AutomatonView(automaton), distance) : nullptr;
        return hit ? AutomatonOf(hit) : nullptr;
    }
    void PostCollisionMessage() override { NativePostCityMessage(0x49e64802u, 0, 0); }   // SC4PostMessage2(0x49e64802, 0, ...) in HandleCollision
private:
    VehicleTuning tuning_;
};

// The pedestrians' host: the traffic services on the pedestrian manager plus the four the pedestrian reaches itself.
class PedestrianHost final : public TrafficHostOf<IPedestrianHost> {
public:
    PedestrianHost() : TrafficHostOf<IPedestrianHost>(CityComponent::PedestrianManager) {}
    // The occupant manager's box query (slot 0x120); the references go to the caller.
    void OccupantsInBox(const float* lo, const float* hi, std::uint32_t type, int count, std::vector<cISC4Occupant*>& out) override {
        NativeOccupantsInBox(lo, hi, type, count, out);
    }
    // The arsonist's ignite state (Mac i386 0x000b2670): the city's disaster layer, its fire manager (0x621cda33, interface
    // 0x49b43f57), IgniteOccupant(the controller's building), then SetCause(2), the same call as an arson crime.
    void IgniteOccupant(cISC4Occupant* occupant) override { NativeStartArson(occupant); }
    ITrafficNetworkMapLot* LotAt(int cellX, int cellZ) override { return NativeTrafficLotAt(cellX, cellZ); }
    const PedestrianTuning* PedestrianTuningTable() override {
        const AutomataTuningGlobals& t = AutomataTuning();
        pedestrianTuning_.speedMin = static_cast<std::int32_t>(t.f21898);   // 0x100b21898
        pedestrianTuning_.speedMax = static_cast<std::int32_t>(t.f2189c);
        pedestrianTuning_.pathOffsetMin = t.f21a24;                         // 0x100b21a24
        pedestrianTuning_.pathOffsetMax = t.f21a28;
        pedestrianTuning_.oneShotAnimMin = t.f21a40;                        // 0x100b21a40 (property 0x6a09f630)
        pedestrianTuning_.oneShotAnimMax = t.f21a41;
        return &pedestrianTuning_;
    }
private:
    PedestrianTuning pedestrianTuning_;
};

TrafficHostOf<ITrafficAutomatonHost> g_vehicles(CityComponent::VehicleManager);
VehicleHost g_vehicleHost;
PedestrianHost g_pedestrians;

}  // namespace

// The pedestrians inside a box for the other hosts (the crime simulator's figures are pedestrians); one reference each.
// The occupant manager's count of a type over the whole city, beside the count the pedestrian and vehicle managers keep
// (the scenario command occupantcount).
void NativeOccupantCensus(std::uint32_t type, int& inOccupantManager, int& inAutomataManagers) {
    const float lo[3] = {-3.4e38f, -3.4e38f, -3.4e38f}, hi[3] = {3.4e38f, 3.4e38f, 3.4e38f};
    std::vector<cISC4Occupant*> found;
    NativeOccupantsInBox(lo, hi, type, -1, found);
    inOccupantManager = static_cast<int>(found.size());
    for (cISC4Occupant* o : found) o->Release();
    inAutomataManagers = 0;
    for (CityComponent c : {CityComponent::PedestrianManager, CityComponent::VehicleManager}) {
        auto* manager = c == CityComponent::PedestrianManager ? static_cast<cSC4AutomataManager*>(Component<cSC4AutomataManager>(c))
                                                             : static_cast<cSC4AutomataManager*>(Component<cSC4TrafficAutomataManager>(c));
        if (!manager) continue;
        for (IAutomataAutomaton* view : manager->Automata()) {
            cSC4Automaton* automaton = view ? AutomatonOf(view) : nullptr;
            if (automaton && automaton->GetType() == type) ++inAutomataManagers;
        }
    }
}

sc4::ITrafficAutomatonHost* NativeVehicleTrafficHost() { return &g_vehicles; }
sc4::IVehicleHost* NativeVehicleHost() { return &g_vehicleHost; }
sc4::ITrafficSimulatorApi* NativeTrafficSimulatorApi() { return &g_simulatorApi; }

}  // namespace native
namespace sc4 { class ISituationAutomaton; class ISituationOccupant; }
namespace native {
sc4::cSC4Automaton* SituationEngineAutomaton(sc4::ISituationAutomaton* automaton);   // NativeSituationAutomata.cpp
sc4::ISituationOccupant* SituationViewOfOccupant(void* engineOccupant);

// The escape mission's target: the driven car's best neighbor connection (cSC4TrafficAutomaton::FindBestNeighborConnection) and
// the occupant of that network piece.
sc4::ISituationOccupant* NativeEscapeConnectionTarget(sc4::ISituationAutomaton* automaton) {
    auto* car = dynamic_cast<cSC4TrafficAutomaton*>(SituationEngineAutomaton(automaton));
    ITrafficAutomatonOccupant* piece = car ? car->FindBestNeighborConnection() : nullptr;
    void* raw = nullptr;
    if (!piece || !piece->QueryInterface(kGZIID_cISC4Occupant, &raw) || !raw) return nullptr;
    auto* occupant = static_cast<cISC4Occupant*>(raw);
    sc4::ISituationOccupant* view = SituationViewOfOccupant(occupant);
    occupant->Release();
    return view;
}
sc4::ITrafficNetworkManagerApi* NativeTrafficNetworkApi() { return &g_networkApi; }
void NativeSetTrafficVisibleCells(int x0, int z0, int x1, int z1) { g_networkApi.SetVisibleCells(x0, z0, x1, z1); }
sc4::IPedestrianHost* NativePedestrianHost() { return &g_pedestrians; }

// Kit command `trains [N]`: where the city has track (network types 1 rail, 8 elevated rail, 9 monorail, 7 subway), the
// vehicle manager's trains and buses, and the first N engines with their cars.
void NativeTrainReport(int limit) {
    auto* map = Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork);
    cSC4City* city = HostCity();
    if (map && city) {
        const std::uint32_t kinds[4] = {1, 8, 9, 7};
        const char* names[4] = {"rail", "elevated", "monorail", "subway"};
        for (int k = 0; k < 4; ++k) {
            int count = 0, x0 = 1 << 30, z0 = 1 << 30, x1 = -1, z1 = -1, firstX = -1, firstZ = -1;
            for (int z = 0; z < city->CellCountZ(); ++z)
                for (int x = 0; x < city->CellCountX(); ++x) {
                    ITrafficNetworkMapOccupant* piece = map->FindNetworkOccupant(x, z);
                    if (!piece || !piece->IsOfType(kinds[k])) continue;
                    if (count++ == 0) { firstX = x; firstZ = z; }
                    x0 = std::min(x0, x); z0 = std::min(z0, z); x1 = std::max(x1, x); z1 = std::max(z1, z);
                }
            if (count) std::printf("trains: %d %s cells, %d,%d..%d,%d, first %d,%d\n", count, names[k], x0, z0, x1, z1, firstX, firstZ);
            else std::printf("trains: no %s cells\n", names[k]);
        }
    }
    // The track as the traffic simulator holds it (its own network records, what trips are searched over): the cells with a
    // network record of the track's network (2 rail, 4 elevated, 5 monorail, 3 subway), and of those the cells whose connection
    // masks let the track's traveller (3 passenger train, 7 el train, 8 monorail, 6 subway) through at all.
    if (auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator); simulator && city) {
        const int networks[4] = {2, 4, 5, 3}, travellers[4] = {3, 7, 8, 6};
        const char* names[4] = {"rail", "elevated", "monorail", "subway"};
        for (int k = 0; k < 4; ++k) {
            int count = 0, linked = 0, x0 = 1 << 30, z0 = 1 << 30, x1 = -1, z1 = -1;
            for (int z = 0; z < city->CellCountZ(); ++z)
                for (int x = 0; x < city->CellCountX(); ++x) {
                    if (!simulator->GetNetworkInfo(networks[k], x, z)) continue;
                    ++count;
                    if (simulator->CellConnections(x, z).masks[std::size_t(travellers[k])]) ++linked;
                    x0 = std::min(x0, x); z0 = std::min(z0, z); x1 = std::max(x1, x); z1 = std::max(z1, z);
                }
            if (count) std::printf("trains: traffic network: %d %s cells, %d,%d..%d,%d, %d with type-%d connections\n", count, names[k], x0, z0, x1, z1, linked, travellers[k]);
            else std::printf("trains: traffic network: no %s cells\n", names[k]);
        }
    }
    // the traffic simulator's edge volumes per travel type (both directions), summed over the city: what the layers spawn from
    if (auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator); simulator && city) {
        std::printf("trains: edge volume by travel type:");
        for (int type = 0; type < 9; ++type) {
            long volume = 0, cells = 0;
            for (int z = 0; z < city->CellCountZ(); ++z)
                for (int x = 0; x < city->CellCountX(); ++x)
                    for (int evening = 0; evening < 2; ++evening) {
                        long sum = 0;
                        for (std::uint16_t v : simulator->GetTrafficEdgeDensity(x, z, type, evening != 0).last) sum += v;
                        volume += sum;
                        if (sum) ++cells;
                    }
            std::printf(" %d: %ld in %ld cells;", type, volume, cells);
        }
        std::printf("\n");
    }
    auto* manager = Component<cSC4TrafficAutomataManager>(CityComponent::VehicleManager);
    if (!manager) { std::printf("trains: no manager\n"); return; }
    int engines = 0, transit = 0, loose = 0, cars = 0, buses = 0, shown = 0;
    for (IAutomataAutomaton* view : manager->Automata()) {
        cSC4Automaton* automaton = view ? AutomatonOf(view) : nullptr;
        if (!automaton) continue;
        if (dynamic_cast<cSC4Bus*>(automaton)) { ++buses; continue; }
        auto* engine = dynamic_cast<cSC4Train*>(automaton);
        if (!engine) {
            if (dynamic_cast<cSC4TrainCar*>(automaton)) ++loose;
            continue;
        }
        ++engines;
        if (dynamic_cast<cSC4MassTransitTrain*>(engine)) ++transit;
        cars += static_cast<int>(engine->GetNumCars());
        if (shown >= limit) continue;
        ++shown;
        float p[3] = {0, 0, 0}, s[3] = {0, 0, 0};
        engine->GetPosition(p);
        NativeProjectToViewport(p, s);
        std::printf("trains: engine group %04x on screen (%.0f, %.0f) at (%.1f, %.1f, %.1f) heading (%.2f, %.2f) nose (%.1f, %.1f) back (%.1f, %.1f) radius %.1f opacity %.2f speed %.1f behavior %x flags %08x model %p pulls %u of %u (car group %04x)",
                    engine->AutomataGroupId(), s[0], s[1], p[0], p[1], p[2], engine->Orientation().x, engine->Orientation().z, engine->GetPathPos().x, engine->GetPathPos().z,
                    engine->BackPoint().x, engine->BackPoint().z, engine->GetRadius(), engine->GetOpacity(), engine->GetCurrentSpeed() * 3600.0f,
                    engine->GetBehavior(), engine->AutomataFlags(), static_cast<void*>(engine->GetModelInstance()), engine->GetNumCars(),
                    static_cast<unsigned>(engine->GetDesiredNumCars()), engine->CarGroup());
        for (cSC4TrainCar* car : engine->Cars()) {
            float c[3] = {0, 0, 0}, cs[3] = {0, 0, 0};
            car->GetPosition(c);
            NativeProjectToViewport(c, cs);
            std::printf("; car %04x on screen (%.0f, %.0f) at (%.1f, %.1f, %.1f) radius %.1f opacity %.2f model %p", car->AutomataGroupId(), cs[0], cs[1], c[0], c[1], c[2], car->GetRadius(),
                        car->GetOpacity(), static_cast<void*>(car->GetModelInstance()));
        }
        std::printf("\n");
    }
    std::printf("trains: %d engines (%d mass transit), %d cars in trains, %d cars in the manager, %d buses\n", engines, transit, cars, loose, buses);
}

// Kit command `slowcars [LABEL]` (mod "realistic"): the passing cars there are now and those in view; what their steps on cells loaded
// above 1.5 times covered of what their own speed would have (the step asked for, before the path's own interpolation); cars put on the
// road, taken away from crowded pieces (all, and those in view) and refused at the city's maximum (the refusals count every kind the
// vehicle manager makes). All but the cars there are now: since the last `slowcars`.
void NativeSlowCarsReport(const char* label) {
    auto* manager = Component<cSC4TrafficAutomataManager>(CityComponent::VehicleManager);
    if (!manager) {
        std::printf("slowcars %s: no vehicle manager\n", label);
        return;
    }
    int cars = 0, shown = 0;
    for (IAutomataAutomaton* view : manager->Automata()) {
        auto* car = view ? dynamic_cast<cSC4Vehicle*>(AutomatonOf(view)) : nullptr;
        if (!car || car->GetMarkedForRemove() || !car->IsPassingCar()) continue;
        ++cars;
        if (manager->IsAutomatonOnscreen(view)) ++shown;
    }
    PassingCarSteps& jam = JammedPassingCarSteps();
    const unsigned spawned = manager->TakeSpawned(), recalled = manager->TakeRecalled(),
                   seen = manager->TakeRecalledInView(), refused = manager->TakeRefusedAtMaximum();
    std::printf("slowcars %s: passing cars %d, in view %d | above 1.5: mean step %.1f%% of full speed over %llu steps | new %u, taken away %u (in view %u), "
                "refused at the maximum %u | floor %.2f\n",
                label, cars, shown, jam.full > 0.0 ? 100.0 * jam.driven / jam.full : 0.0, static_cast<unsigned long long>(jam.steps),
                spawned, recalled, seen, refused, static_cast<double>(NativeSlowCarFloor()));
    jam = {};
}

// port (mod "realistic"): what kind of junction the road of a cell is, for the road query and netconn: with the mod on only a highway
// ramp, merge, exit or bridge, or "Roundabout"; else from the visible cars' lights and stop signs; "" for no junction.
std::string NativeJunctionKind(int x, int z) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    auto* map = Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork);
    cSC4City* city = HostCity();
    if (!simulator || !map || !city || x < 0 || z < 0 || x >= city->CellCountX() || z >= city->CellCountZ()) return {};
    if (std::string highway = simulator->HighwayKind(x, z); !highway.empty()) return highway;
    unsigned entries = 0;
    for (int side = 0; side < 4; ++side)
        if ((simulator->CellConnections(x, z).masks[1] >> (4 * side)) & 0xf) entries |= 1u << side;
    const std::string kind = map->JunctionKind(x, z, entries, simulator->GetConnectionCount(1, x, z) > 2);
    // a ring just laid through a traffic circle: a circle until the next traffic step, as its capacity, lights and look are
    return kind != "Traffic circle" && simulator->Roundabout(x, z) ? "Roundabout" : kind;
}

// Kit command `roadcells X0 Z0 X1 Z1` (read-only): every road junction of a rectangle (of one cell: the cell whatever it is), with its
// capacity, its traffic, its pothole, the cars on it now, the plants on it and on the cells round it, and whether it is a traffic circle.
void NativeRoadCellReport(int x0, int z0, int x1, int z1) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    auto* map = Component<cSC4TrafficNetworkMap>(CityComponent::TrafficNetwork);
    cISC4OccupantManager* occupants = Component<cISC4OccupantManager>(CityComponent::OccupantManager);
    if (!simulator || !map || !occupants) { std::printf("roadcells: no city\n"); return; }
    const auto plants = [&](int x, int z, int round) {
        const int a[2] = {x - round, z - round}, b[2] = {x + round, z + round};
        OccupantList found;
        if (!occupants->GetOccupantsByStandardCityCells(found, a, b, kOccupantTypeFlora, 0xffffffffu)) return 0;
        const int count = int(std::distance(found.begin(), found.end()));
        occupants->ReleaseOccupantList(found);
        return count;
    };
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            ITrafficNetworkMapOccupant* view = map->FindNetworkOccupant(x, z, 0x1c49u, false);
            cSC4NetworkOccupant* piece = view ? view->AsOccupant()->AsNetworkOccupant() : nullptr;
            const int links = simulator->GetConnectionCount(1, x, z);
            if (!piece || (links < 3 && (x0 != x1 || z0 != z1))) continue;
            const TrafficTileInfo* tile = map->GetTileInfoByNetwork(view);
            std::printf("roadcell %d,%d links %d capacity %ld traffic %ld pothole %d cars %zu flora %d round %d circle %s\n", x, z, links,
                        std::lround(simulator->GetCapacity(1, x, z)), std::lround(simulator->GetVolumeMap(1)->GetCellValue(x, z)),
                        simulator->IsRoadDamaged(x, z) ? 1 : 0, tile ? tile->automata.size() : 0, plants(x, z, 0), plants(x, z, 1),
                        piece->IsTrafficCircle() ? "is" : piece->CanBeTrafficCircle() ? "can" : "no");
        }
}

// Kit command `netconn X0 Z0 X1 Z1` (read-only): what the traffic simulator holds for each cell, after `netcells` printed the
// network pieces: its network records (network n: 0 walk, 1 road, 2 rail, 3 subway, 4 elevated, 5 monorail), the connection
// masks for travel types 0 walk, 1 car, 2 bus, 3 passenger train, 5 freight train, 7 el train, 8 monorail as entry>exits
// (sides W N E S; "S>N" = a traveller that came in from the south side may leave through the north side, "N>N" a
// turn-around), the type switches on the way out ("sw 0@E>3": a walker leaving through the east side becomes a passenger
// train), and the transit switch over the cell (its id), with every switch met listed once at the end with its rules.
void NativeNetworkConnectionReport(int x0, int z0, int x1, int z1) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    cSC4City* city = HostCity();
    if (!simulator || !city) { std::printf("netconn: no traffic simulator\n"); return; }
    static const char kSide[4] = {'W', 'N', 'E', 'S'};
    static const int kTypes[7] = {0, 1, 2, 3, 5, 7, 8};
    std::map<std::uint32_t, int> switches;
    for (int z = std::max(0, z0); z <= std::min(z1, city->CellCountZ() - 1); ++z)
        for (int x = std::max(0, x0); x <= std::min(x1, city->CellCountX() - 1); ++x) {
            std::string line, nets;
            for (int n = 0; n < 6; ++n)
                if (const NetworkInfo* info = simulator->GetNetworkInfo(n, x, z))
                    nets += " " + std::to_string(n) + "(piece " + std::to_string(info->pieceType) + " links " + std::to_string(info->connectionCount) +
                            " capacity " + std::to_string(std::lround(simulator->GetCapacity(n, x, z))) + ")";
            const TrafficCellConnections& c = simulator->CellConnections(x, z);
            for (int t : kTypes) {
                std::string part;
                for (int entry = 0; entry < 4; ++entry) {
                    const unsigned exits = (c.masks[std::size_t(t)] >> (4 * entry)) & 0xf;
                    if (!exits) continue;
                    part += std::string(" ") + kSide[entry] + ">";
                    for (int exit = 0; exit < 4; ++exit)
                        if (exits & (1u << exit)) part += kSide[exit];
                }
                for (int exit = 0; exit < 4; ++exit) {
                    const unsigned to = (c.switches[std::size_t(t)] >> (4 * exit)) & 0xf;
                    if (to != 0xf) part += " sw " + std::to_string(t) + "@" + kSide[exit] + ">" + std::to_string(to);
                }
                if (!part.empty()) line += " | t" + std::to_string(t) + part;
            }
            if (const std::string kind = NativeJunctionKind(x, z); !kind.empty()) line += " | kind " + kind;
            if (const NetworkInfo* road = simulator->GetNetworkInfo(1, x, z); road && road->highway != HighwayCell::None && road->highway != HighwayCell::Bridge)
                line += " | cars " + std::to_string(std::lround(simulator->GetVolumeMap(1)->GetCellValue(x, z))) + " of " +
                        std::to_string(std::lround(1.0f / road->inverseCapacity));
            if (const auto* levels = simulator->BridgeLevels(x, z))
                for (int a = 0; a < 2; ++a) {
                    const BridgeLevel& level = (*levels)[std::size_t(a)];
                    line += std::string(a ? ", N-S" : " | levels W-E") + " piece " + std::to_string(level.pieceType) + " cars " +
                            std::to_string(std::lround(level.volume)) + " of " + std::to_string(std::lround(1.0f / level.inverseCapacity));
                }
            const std::uint32_t id = simulator->SwitchIdAt(x, z);
            if (id) { line += " | switch " + std::to_string(id); ++switches[id]; }
            if (nets.empty() && line.empty()) continue;
            std::printf("netconn %d,%d: nets%s%s\n", x, z, nets.empty() ? " none" : nets.c_str(), line.c_str());
        }
    for (const auto& [id, cells] : switches) {
        auto it = simulator->TransitSwitches().find(id);
        if (it == simulator->TransitSwitches().end()) { std::printf("netconn: switch %u on %d cells: no entry\n", id, cells); continue; }
        const auto& sw = it->second;
        std::printf("netconn: switch %u on %d cells: flags %02x capacity %.0f cost %.3f traffic %.0f rules", id, cells, sw.flags, sw.capacity, sw.cost, sw.traffic);
        for (const auto& rule : sw.rules) {
            std::string sides;
            for (int k = 0; k < 4; ++k) if (rule.side[k]) sides += kSide[k];
            std::printf(" %s %u>%u on %s;", rule.kind ? "out" : "in", rule.from, rule.to, sides.c_str());
        }
        std::printf("\n");
    }
}

// A new path finder over the city's traffic simulator (the caller owns the reference); null without a simulator.
sc4::cISC4PathFinder* NativeCreatePathFinder() { return g_simulatorApi.CreatePathFinder(); }

// Kit command `subwayroute X0 Z0 X1 Z1 ALLOWED START` (hex travel-type masks): one search of the traffic simulator's path finder
// (cISC4TrafficSimulator::CreatePathFinder, as the route query uses it) from a cell to a cell, the travel types allowed and the
// ones a trip may start with; prints the trip's cost and the travel types of its legs (6 = subway). It changes nothing.
void NativeSubwayRouteReport(int x0, int z0, int x1, int z1, std::uint32_t allowed, std::uint32_t start) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    cISC4PathFinder* finder = simulator ? simulator->CreatePathFinder() : nullptr;
    if (!finder) {
        std::printf("subway route: no traffic simulator\n");
        return;
    }
    finder->SetTripDestinationFilter(3);
    finder->SetStartRect(SC4RectInt32{x0, z0, x0, z0});
    finder->SetEndRect(SC4RectInt32{x1, z1, x1, z1});
    finder->ClearAllFlags();
    finder->ClearAllTravelTypeFlags();
    finder->SetTravelTypeFlag(static_cast<std::uint16_t>(allowed), false);
    finder->SetTravelTypeFlag(static_cast<std::uint16_t>(start), true);
    finder->SetMaxTripLength(simulator->GetTripScale());   // as SetupTrip does
    const int found = finder->FindPath();
    std::vector<std::uint8_t> route;
    std::uint32_t types = 0;
    if (found == 1) finder->GetCompressedRoute(route, types);
    std::printf("subway route: %d,%d -> %d,%d allowed %x start %x: %s, cost %.2f, travel types %x (subway %s), legs:", x0, z0, x1, z1,
                allowed, start, found == 1 ? "found" : "none", found == 1 ? finder->GetTripLength() : 0.0f, types,
                (types & 0x40) ? "yes" : "no");
    // the compressed route: {type, x, z}, then runs of {type | 0x40, steps, packed directions}
    if (route.size() >= 3) {
        std::size_t at = 1;
        const int sx = sc4::GetRouteCellValue(route, at), sz = sc4::GetRouteCellValue(route, at);
        std::printf(" start type %u at %d,%d%s", route[0] & 0x3f, sx, sz, (route[0] & 0x80) ? " (ferry)" : "");
        for (std::size_t i = at; i + 1 < route.size();) {
            const std::uint8_t type = route[i] & 0x3f, steps = route[i + 1];
            std::printf("; %u x%u%s", type, steps, (route[i] & 0x80) ? " (after a ferry or off-map hop)" : "");
            i += 2 + (steps + 3) / 4;
        }
    }
    std::printf(" | raw");
    for (std::uint8_t b : route) std::printf(" %02x", b);
    std::printf("\n");
    finder->Release();
}

}  // namespace native

namespace native {

// Kit command `modesplit [LABEL]`: the commute mode split of the traffic simulator's current trips (CommuteModeSplit). Read-only.
void NativeModeSplitReport(const char* label) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("modesplit %s: no traffic simulator\n", label);
        return;
    }
    const cSC4TrafficSimulator::ModeSplit s = simulator->CommuteModeSplit();
    const auto pct = [&](std::uint64_t v) { return s.routed ? 100.0 * double(v) / double(s.routed) : 0.0; };
    std::printf("modesplit %s: commuters %llu routed %llu unrouted %llu freight %llu | car %llu (%.1f%%) walk %llu (%.1f%%) walk-only %llu (%.1f%%) "
                "bus %llu (%.1f%%) train %llu (%.1f%%) subway %llu (%.1f%%) el %llu (%.1f%%) mono %llu (%.1f%%) any-transit %llu (%.1f%%)\n",
                label, (unsigned long long)s.commuters, (unsigned long long)s.routed, (unsigned long long)s.unrouted, (unsigned long long)s.freight,
                (unsigned long long)s.byType[1], pct(s.byType[1]), (unsigned long long)s.byType[0], pct(s.byType[0]), (unsigned long long)s.walkOnly,
                pct(s.walkOnly), (unsigned long long)s.byType[2], pct(s.byType[2]), (unsigned long long)s.byType[3], pct(s.byType[3]),
                (unsigned long long)s.byType[6], pct(s.byType[6]), (unsigned long long)s.byType[7], pct(s.byType[7]), (unsigned long long)s.byType[8],
                pct(s.byType[8]), (unsigned long long)s.transit, pct(s.transit));
    static const char* kStrategy[3] = {"transit-pref", "car-pref", "neutral"};
    for (int i = 0; i < 3; ++i)
        std::printf("modesplit %s: strategy %s routed %llu any-transit %llu car %llu\n", label, kStrategy[i], (unsigned long long)s.byStrategy[i][0],
                    (unsigned long long)s.byStrategy[i][1], (unsigned long long)s.byStrategy[i][2]);
    const auto& roads = simulator->RoadLoads();   // 0 cells until the first whole traffic pass after opening the city
    const auto share = [&](std::size_t k) { return roads[0] ? 100.0 * roads[k] / roads[0] : 0.0; };
    const auto part = [&](std::uint64_t v) { return s.commuters ? 100.0 * double(v) / double(s.commuters) : 0.0; };
    std::printf("modesplit %s: roads %u cells, above capacity %.2f%%, 1.5 times %.2f%%, 2 times %.2f%%, 3 times %.2f%% | commuters routed %.2f%% failed or waiting "
                "%.2f%%, mean commute %.3f of at most %g minutes\n", label, roads[0], share(1), share(2), share(3), share(4), part(s.routed), part(s.unrouted),
                s.routed ? s.minutes / double(s.routed) : 0.0, double(simulator->GetTripScale()));
}

}  // namespace native

namespace native {

void NativeParkCountReport(const char* label) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (simulator) simulator->ReportParkCount(stdout, label);
    else std::printf("parkcount %s: no traffic simulator\n", label);
}

void NativeTruckLoadReport(const char* label) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (simulator) simulator->ReportTruckLoad(stdout, label);
    else std::printf("truckload %s: no traffic simulator\n", label);
}

void NativeParkProbeReport(const char* label, bool walkCar, bool exact) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (simulator) simulator->ReportParkProbe(stdout, label, walkCar, exact);
    else std::printf("parkprobe %s: no traffic simulator\n", label);
}

void NativeShopProbeReport(const char* label, bool check, int centrePercent, bool kept) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (simulator) simulator->ReportShopProbe(stdout, label, check, centrePercent, kept);
    else std::printf("shopprobe %s: no traffic simulator\n", label);
}

// Kit command `outofwork [X0 Z0 X1 Z1]` (cSC4TrafficSimulator::ReportOutOfWork). Read-only.
void NativeOutOfWorkReport(int year, const int* homes) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("outofwork: no traffic simulator\n");
        return;
    }
    SC4RectInt32 rect{};
    if (homes) rect = SC4RectInt32{homes[0], homes[1], homes[2], homes[3]};
    simulator->ReportOutOfWork(stdout, year, homes ? &rect : nullptr);
}

// Kit command `routeparity [N]`: the first N routed commuter trips searched again toward their own destinations
// (cSC4TrafficSimulator::RouteParity); right after loading a city these are the routes the original computed. Changes nothing.
void NativeRouteParityReport(int limit) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("routeparity: no traffic simulator\n");
        return;
    }
    const cSC4TrafficSimulator::RouteParityResult r = simulator->RouteParity(limit > 0 ? std::uint32_t(limit) : 0xffffffffu);
    std::printf("routeparity: compared %u not found %u same travel types %u same route %u; walk-only stored %u ours %u; mean |length diff| %.4f, mean signed diff (same types) %.4f\n",
                r.compared, r.notFound, r.sameTypes, r.sameRoute, r.savedWalkOnly, r.oursWalkOnly, r.compared ? r.lengthDiff / r.compared : 0.0,
                r.sameTypes ? r.signedDiffSame / r.sameTypes : 0.0);
    for (const std::string& line : r.mismatches) std::printf("routeparity: mismatch %s\n", line.c_str());
}

}  // namespace native

namespace native {

// Kit command `triprect X0 Z0 X1 Z1`: the trips the traffic simulator holds for every lot touching the rectangle. Read-only.
void NativeTripRectReport(int x0, int z0, int x1, int z1) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("triprect: no traffic simulator\n");
        return;
    }
    simulator->ReportTripsInRect(stdout, x0, z0, x1, z1);
}

// Kit command `tripprobe X0 Z0 X1 Z1 [DESTFLAG]`: commuter searches from a lot rect as SetupTrip configures a first search
// (destination filter 0, destination flag DESTFLAG (7 = any job, as an empty lot's probe trip), travel types 0x1cf, start types
// walk + car, the trip scale as the limit), once per travel strategy's starting costs and once with none, then walk-only. Prints
// where each ends, its length and its route. Changes nothing.
void NativeTripProbeReport(int x0, int z0, int x1, int z1, int destinationFlag) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("tripprobe: no traffic simulator\n");
        return;
    }
    std::printf("tripprobe: trip scale %.2f, destination bytes around the rect:", simulator->GetTripScale());
    for (int z = z0 - 1; z <= z1 + 1; ++z)
        for (int x = x0 - 1; x <= x1 + 1; ++x) std::printf(" %d,%d=%x", x, z, simulator->DestinationByte(x, z));
    std::printf("\n");
    auto search = [&](const char* label, std::uint16_t allowed, std::uint16_t start, int strategy) {
        cISC4PathFinder* finder = simulator->CreatePathFinder();
        if (!finder) return;
        finder->SetTrafficDensity(1);
        finder->SetTripDestinationFilter(0);
        finder->ClearAllDestinationFlags();
        finder->SetDestinationFlag(static_cast<std::uint8_t>(destinationFlag));
        finder->SetMaxWorkTime(0);
        finder->SetStartRect(SC4RectInt32{x0, z0, x1, z1});
        finder->ClearAllFlags();
        finder->ClearAllTravelTypeFlags();
        finder->SetStartingCostArray(strategy >= 0 ? simulator->StrategyStartingCosts(strategy) : nullptr);
        finder->SetMaxTripLength(simulator->GetTripScale());
        finder->SetTravelTypeFlag(allowed, false);
        finder->SetTravelTypeFlag(start, true);
        const int found = finder->FindPath();
        std::printf("tripprobe: from %d,%d..%d,%d %s (allowed %x start %x strategy %d): %s", x0, z0, x1, z1, label, allowed, start, strategy,
                    found == 1 ? "found" : "none");
        if (found == 1) {
            int ex = 0, ez = 0;
            finder->GetEndCell(ex, ez);
            std::vector<std::uint8_t> route;
            std::uint32_t types = 0;
            finder->GetCompressedRoute(route, types);
            std::printf(" end %d,%d length %.3f arrived %u reversible %d types %x raw", ex, ez, finder->GetTripLength(), finder->GetTrafficArrived(),
                        finder->WasTripReversible() ? 1 : 0, types);
            for (std::size_t i = 0; i < route.size() && i < 48; ++i) std::printf(" %02x", route[i]);
        }
        std::printf("\n");
        finder->Release();
    };
    for (int strategy = -1; strategy < 3; ++strategy) search("commute", 0x1cf, 0x3, strategy);
    search("walk only", 0x1, 0x1, -1);
    search("car only", 0x2, 0x2, -1);
}

// Kit command `cellconn X0 Z0 X1 Z1`: the traffic simulator's connection words of every cell of a rectangle that has any: per
// travel type the exits by entry side (4 bits per entry side, sides west north east south) and the type changes by exit side,
// the wormhole bits and the transit switch id. Read-only.
void NativeCellConnectionReport(int x0, int z0, int x1, int z1) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("cellconn: no traffic simulator\n");
        return;
    }
    for (int z = z0; z <= z1; ++z)
        for (int x = x0; x <= x1; ++x) {
            const int last = sc4::CityTableSide() - 1;   // the connection table's side
            if (x < 0 || z < 0 || x > last || z > last) continue;
            const auto& cell = simulator->CellConnections(x, z);
            const std::uint32_t id = simulator->SwitchIdAt(x, z);
            bool any = id != 0 || cell.wormhole != 0;
            for (int t = 0; t < 9; ++t) any = any || cell.masks[std::size_t(t)] != 0;
            if (!any) continue;
            std::printf("cellconn: %d,%d switch %u wormhole %x", x, z, id, cell.wormhole);
            for (int t = 0; t < 9; ++t)
                if (cell.masks[std::size_t(t)] != 0 || cell.switches[std::size_t(t)] != 0xffff)
                    std::printf(" | type %d exits %04x changes %04x", t, cell.masks[std::size_t(t)], cell.switches[std::size_t(t)]);
            std::printf("\n");
            // the prior-connection words (traffic-network.md §4.4: cars, and with NAM.dll's vertical path separation the rail types too)
            const auto& prior = cell.priorCar;
            if (prior[0] != 0xffff || prior[1] != 0xffff || prior[2] != 0xffff || prior[3] != 0xffff)
                std::printf("cellprior: %d,%d %04x %04x %04x %04x\n", x, z, prior[0], prior[1], prior[2], prior[3]);
        }
}

// Kit command `freightprobe X0 Z0 X1 Z1`: where the traffic simulator's freight trips may end (cells whose destination byte has the
// freight bit 8, border cells included, and the border connections that carry freight types), then one search with SetupTrip's
// freight settings (destination filter 0, destination flag 8, flag 1, travel types 0x30) from the lot rect, and one aimed (filter 3)
// at each freight destination cell. Changes nothing.
void NativeFreightReport(int x0, int z0, int x1, int z1) {
    auto* simulator = Component<cSC4TrafficSimulator>(CityComponent::TrafficSimulator);
    if (!simulator) {
        std::printf("freightprobe: no traffic simulator\n");
        return;
    }
    std::vector<std::pair<int, int>> cells;
    const auto& flags = simulator->CellTripFlags();
    for (std::size_t row = 0; row < flags.size(); ++row)
        for (std::size_t column = 0; column < flags[row].size(); ++column)
            if (flags[row][column] & 8) cells.emplace_back(int(row) - 1, int(column) - 1);
    std::printf("freightprobe: %zu freight destination cells:", cells.size());
    for (const auto& [x, z] : cells) std::printf(" %d,%d (byte %x)", x, z, simulator->DestinationByte(x, z));
    std::printf("\n");
    const auto& connections = simulator->NeighborConnections();
    static const char* kSide[4] = {"west", "north", "east", "south"};
    for (int side = 0; side < 4; ++side)
        for (std::size_t i = 0; i < connections[std::size_t(side)].size(); ++i)
            if (connections[std::size_t(side)][i].types)
                std::printf("freightprobe: border %s %zu types %x pool %u cost %.2f\n", kSide[side], i, connections[std::size_t(side)][i].types,
                            connections[std::size_t(side)][i].pool, connections[std::size_t(side)][i].cost);
    auto search = [&](int filter, int ex, int ez) {
        cISC4PathFinder* finder = simulator->CreatePathFinder();
        if (!finder) return;
        finder->SetTrafficDensity(1);
        finder->SetTripDestinationFilter(filter);
        if (filter == 3) {
            finder->SetEndRect(SC4RectInt32{ex, ez, ex, ez});
        } else {
            finder->ClearAllDestinationFlags();
            finder->SetDestinationFlag(8);
        }
        finder->SetMaxWorkTime(0);
        finder->SetStartRect(SC4RectInt32{x0, z0, x1, z1});
        finder->ClearAllFlags();
        finder->ClearAllTravelTypeFlags();
        finder->SetStartingCostArray(nullptr);
        finder->SetMaxTripLength(simulator->GetTripScale());
        finder->SetFlag(1);
        finder->SetTravelTypeFlag(0x30, true);
        const int found = finder->FindPath();
        int cx = 0, cz = 0;
        if (found == 1) finder->GetEndCell(cx, cz);
        std::printf("freightprobe: from %d,%d..%d,%d filter %d%s: %s", x0, z0, x1, z1, filter, filter == 3 ? " to" : "", found == 1 ? "found" : "none");
        if (filter == 3) std::printf(" (target %d,%d)", ex, ez);
        if (found == 1) std::printf(" end %d,%d length %.2f", cx, cz, finder->GetTripLength());
        std::printf("; walk-and-car search to the same target: ");
        finder->ClearAllFlags();
        finder->ClearAllTravelTypeFlags();
        finder->SetTravelTypeFlag(0x3, true);
        std::printf("%s\n", finder->FindPath() == 1 ? "found" : "none");
        finder->Release();
    };
    search(0, 0, 0);
    for (std::size_t i = 0; i < cells.size() && i < 4; ++i) search(3, cells[i].first, cells[i].second);
}

}  // namespace native

namespace native {
// The automata tuning's boolean 0x49be9565 (the original's sTuningParams + 0xf9), read by the regional city's connection pass.
bool NativeDriveSideFlag() { return sc4::AutomataTuning().f219fd; }
// cSC4TrafficSimulator::CheckForAccident's accident: the vehicle manager's (SL::spCity vslot 0xac) CreateAccident on the network
// piece the traffic map holds at the cell (tile occupant, as a city occupant); false when the cell has none.
bool NativeCreateTrafficAccidentAtCell(int x, int z, int type, std::uint32_t milliseconds) {
    auto* map = Component<sc4::cSC4TrafficNetworkMap>(sc4::CityComponent::TrafficNetwork);
    sc4::TrafficTileInfo* tile = map ? map->SafeGetTileInfoAtCell(x, z) : nullptr;
    if (!tile || !tile->occupant) return false;
    auto* vehicles = Component<sc4::cSC4TrafficAutomataManager>(sc4::CityComponent::VehicleManager);
    if (!vehicles) return false;
    vehicles->CreateAccident(tile->occupant->AsOccupant(), type, milliseconds);
    return true;
}

}  // namespace native
