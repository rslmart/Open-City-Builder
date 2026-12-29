#include <vector>
#include "platform/LiveCount.h"
#include "platform/Unwired.h"
#include "sc4/PoliceSimulator.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cmath>

#include "gz/cIGZIStream.h"
#include "gz/cIGZOStream.h"
#include "sc4/AircraftDispatchSource.h"
#include "sc4/DBSegment.h"

namespace sc4 {

namespace {
inline int RoundEven(float v) { return static_cast<int>(std::nearbyint(v)); }
inline IPoliceOccupant* Police(IProtectionStation* station) { return static_cast<IPoliceOccupant*>(station); }

template <class List, class T>
typename List::iterator FindIn(List& list, T* value) { return std::find(list.begin(), list.end(), value); }
}  // namespace

cSC4PoliceSimulator::cSC4PoliceSimulator(IPoliceHost* host) : host_(host), protection_(this, 2, 40) {
    OCB_LIVE_INC("cSC4PoliceSimulator");
    ReadSimulatorTunableValues(nullptr);
}

cSC4PoliceSimulator::~cSC4PoliceSimulator() { OCB_LIVE_DEC("cSC4PoliceSimulator"); }

// ---- identity -------------------------------------------------------------------------------------------

bool cSC4PoliceSimulator::QueryInterface(std::uint32_t iid, void** out) {
    if (iid == 0xe4fda3d4) *out = static_cast<cIGZSerializable*>(this);                     // +0x18
    else if (iid == 0x452294aa) *out = static_cast<cIGZMessageTarget2*>(this);              // +0x8
    else if (iid == kGZIID_cISC4ProtectionDispatchSimulator) *out = static_cast<cISC4ProtectionDispatchSimulator*>(this);  // +0x10
    else if (iid == 1 || iid == kGZIID_cISC4PoliceSimulator) *out = static_cast<cISC4PoliceSimulator*>(this);  // +0
    else return false;
    AddRef();
    return true;
}

std::uint32_t cSC4PoliceSimulator::Release() {
    if (refCount_ < 2) {
        Shutdown();
        delete this;
        return 0;
    }
    return --refCount_;
}

namespace {
// cSC4ProtectionSimulator::ProtectionInit's notifications, plus the police simulator's own 0x0a159d95.
constexpr std::uint32_t kPoliceNotifications[] = {0x99ef1142, 0x99ef1143, 0xc8dac052, 0x08dac3e7, 0xe94671eb,
                                                  0x894671f6, 0xe94671ec, 0xe94671ed, 0xc53d10aa, 0x0a159d95};
constexpr std::uint32_t kPoliceTuningInstance = 0x28dfcf89;
}  // namespace

// ProtectionInit: the coverage grids (police's instance ids), the sweep, the daily and monthly agents, the notifications.
// The simulator registers as the police cars' dispatch source through the host, then makes its helicopter dispatch source
// (unless a city file named one) and initializes it. The police and jail departments are made when the city has none; the
// crime simulator is reached through the host when needed rather than held.
bool cSC4PoliceSimulator::Init() {
    if (running_) return true;
    running_ = true;
    ReadSimulatorTunableValues(host_->SimulatorExemplar());
    protection_.CreateGrids(0, 0);
    if (auto* grid = protection_.AdjustedGrid()) grid->SetInstanceID(0x49d5bbb9);
    if (auto* grid = protection_.UnadjustedGrid()) grid->SetInstanceID(0x49d5bbce);
    static const char* const kName = "cSC4ProtectionSimulator";
    host_->AddAgent(this, 4, kName, 2);
    host_->AddAgent(this, 6, kName, 2);
    for (std::uint32_t message : kPoliceNotifications) host_->AddNotification(this, message);
    host_->RegisterDispatchSource(true);
    if (!helicopterSource_) helicopterSource_ = new cSC4PoliceHelicopterDispatchSource();
    if (helicopterSource_) helicopterSource_->Init();
    // the police and jail departments (i386 0x00077b50 / 0x00077bd6), each with its line item 1, capped at the tuned funding
    host_->EnsureDepartment(0xa2963983, 0xaa493855, tunables_.value1c8);
    host_->EnsureDepartment(0xa2963984, 0x4a4fc955, tunables_.value1c8);
    return true;
}

bool cSC4PoliceSimulator::Shutdown() {
    if (!running_) return true;
    running_ = false;
    if (helicopterSource_) {   // @ 0x000766e2: the helicopter source shuts down and is let go first
        helicopterSource_->Shutdown();
        helicopterSource_ = nullptr;
    }
    host_->RemoveAgent(this);
    for (std::uint32_t message : kPoliceNotifications) host_->RemoveNotification(this, message);
    host_->RegisterDispatchSource(false);
    for (IPoliceOccupant* jail : jailbreakBuildings_)   // Windows 0x006e0310 lets go of the three occupant lists
        if (cIGZUnknown* object = jail->Object()) object->Release();
    jailbreakBuildings_.clear();
    return true;
}

// cSC4ProtectionSimulator::DoMessage @ 0x0007cace, then the police simulator's own messages (0x0a159d95: a crime, DoCrimeEvent).
bool cSC4PoliceSimulator::DoMessage(cIGZMessage2* message) {
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    const auto station = [&]() -> IPoliceOccupant* {
        IPoliceOccupant* occupant = host_->PoliceOccupant(standard->GetVoid1());
        cISCPropertyHolder* holder = occupant ? occupant->PropertyHolder() : nullptr;
        return holder && !holder->HasProperty(0x029244db) ? occupant : nullptr;
    };
    switch (message->GetType()) {
    case 0x99ef1142: if (IPoliceOccupant* o = station()) DoOccupantInserted(o); break;
    case 0x99ef1143:   // whatever its exemplar says today: a listed station (a city file's too) must leave the lists
        if (IPoliceOccupant* o = host_->PoliceOccupant(standard->GetVoid1())) DoOccupantRemoved(o);
        break;
    case 0xc8dac052: if (IPoliceOccupant* o = station()) DoOccupantChanged(o); break;
    case 0xe94671ec: case 0xe94671ed:   // a dispatch became active / inactive
        if (static_cast<std::uint32_t>(standard->GetData1()) == 0u) protection_.DoDispatchActivated(static_cast<std::uint32_t>(standard->GetData2()));
        break;
    case 0x894671f6:   // a police dispatch ended: its unit goes home (cSC4ProtectionSimulator::DoMessage -> DoDispatchEnd)
        if (static_cast<std::uint32_t>(standard->GetData1()) == 0u) protection_.DoDispatchEnd(static_cast<std::uint32_t>(standard->GetData2()));
        break;
    case 0x66956814: DoDailySimulation(); break;
    case 0x66956816: DoMonthlySimulation(); break;
    case 0x08dac3e7:
        if (!protection_.Stations().empty()) protection_.UpdateUnadjustedProtectionGrid();
        break;
    case 0xc53d10aa:
        if (static_cast<std::uint32_t>(standard->GetData1()) == 0xe7e2c2db && static_cast<std::uint32_t>(standard->GetData3()) == kPoliceTuningInstance)
            ReadSimulatorTunableValues(host_->SimulatorExemplar());
        break;
    case 0x0a159d95:   // a crime happened (the crime simulator's event; the message's object is the lot)
        DoCrimeEvent(standard->GetIGZUnknown());
        break;
    default: break;
    }
    return true;
}

// ---- streams ---------------------------------------------------------------------------------------------

bool cSC4PoliceSimulator::Write(cIGZOStream& stream) const {
    stream.SetUint16(8);
    if (!protection_.Write(stream)) return false;
    filePowerGrid_.Write(stream);                                         // +0x128 police power grid (unrecovered)
    void* dbStream = nullptr;
    const bool cityFile = stream.QueryInterface(kGZIID_cISC4DBSegmentOStream, &dbStream) && dbStream;
    if (dbStream) static_cast<cIGZUnknown*>(dbStream)->Release();
    // In a city file each jail is a reference: the jails the host hands out as objects (the others are left out, so the count
    // always matches the references that follow).
    const auto writeJails = [&](const std::list<IPoliceOccupant*>& jails) {
        std::vector<cIGZUnknown*> objects;
        for (IPoliceOccupant* jail : jails)
            if (cIGZUnknown* object = jail ? jail->Object() : nullptr) objects.push_back(object);
        stream.SetUint32(std::uint32_t(objects.size()));
        for (cIGZUnknown* object : objects) SC4WriteGZSerializable(stream, object);
    };
    // Both lists are the live ones (Windows 0x006e03f0 writes +0xe8 and +0xc4 through 0x005daff0).
    if (cityFile) {                                                       // +0x168
        writeJails(fundedJails_);
    } else {
        stream.SetUint32(std::uint32_t(fundedJails_.size()));
        for (IPoliceOccupant* jail : fundedJails_) host_->WriteOccupant(stream, jail);
    }
    if (cityFile) {                                                       // +0x130
        writeJails(jails_);
    } else {
        stream.SetUint32(std::uint32_t(jails_.size()));
        for (IPoliceOccupant* jail : jails_) host_->WriteOccupant(stream, jail);
    }
    stream.SetSint32(jailCapacity_);                                      // +0x148
    stream.SetSint32(jailPopulation_);                                    // +0x14c
    stream.SetSint32(criminals_);                                         // +0x150
    stream.SetSint32(arrestsPrev_);                                       // +0x154
    stream.SetSint32(arrestsThisMonth_);                                  // +0x15c
    stream.SetSint32(unjailedAdded_);                                     // +0x164
    stream.SetSint32(crimesPrev_);                                        // +0x158
    stream.SetSint32(crimesThisMonth_);                                   // +0x160
    // +0x118 the helicopter dispatch source (its serializable view; null before Init).
    SC4WriteGZSerializable(stream, helicopterSource_ ? static_cast<const cIGZSerializable*>(helicopterSource_.get()) : nullptr);
    return !stream.GetError();
}

bool cSC4PoliceSimulator::Read(cIGZIStream& stream) {
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version > 8) return false;
    if (!protection_.Read(stream)) return false;
    protection_.AdoptFileStations([this](cIGZUnknown* object) -> IProtectionStation* {   // QI cISC4Occupant (the host's station key)
        void* occupant = nullptr;
        if (!object || !object->QueryInterface(0x26bb767e, &occupant) || !occupant) return nullptr;
        static_cast<cIGZUnknown*>(occupant)->Release();   // the file reference keeps the occupant
        return host_->PoliceOccupant(occupant);
    });
    filePowerGrid_ = cRetainedReference();
    filePowerGrid_.Read(stream);                                          // +0x128 police power grid
    // In a city file each jail is an object reference. Windows 0x006e04e0 reads both lists through 0x005db3c0: every entry as a
    // cISC4Occupant (0x26bb767e) straight into the live list. Here the reference is kept and the occupant's jail view joins the list.
    void* dbStream = nullptr;
    const bool references = stream.QueryInterface(kGZIID_cISC4DBSegmentIStream, &dbStream) && dbStream;
    if (dbStream) static_cast<cIGZUnknown*>(dbStream)->Release();
    const auto readJail = [&](std::list<IPoliceOccupant*>& into) {
        IPoliceOccupant* jail = nullptr;
        if (references) {
            cRetainedReference reference;
            reference.Read(stream);
            void* occupant = nullptr;
            cIGZUnknown* object = reference.get();
            if (!object || !object->QueryInterface(0x26bb767e, &occupant) || !occupant) return;
            static_cast<cIGZUnknown*>(occupant)->Release();   // the file reference keeps the occupant
            jail = host_->PoliceOccupant(occupant);
            if (!jail || FindIn(into, jail) != into.end()) return;
            (&into == &fundedJails_ ? fundedJailReferences_ : jailReferences_).push_back(reference);
            into.push_back(jail);
        } else if (host_->ReadOccupant(stream, &jail) && jail) {
            into.push_back(jail);
        }
    };
    std::uint32_t count = 0;
    stream.GetUint32(count);                                              // +0x168 funded jails
    fundedJails_.clear();
    fundedJailReferences_.clear();
    jailReferences_.clear();
    for (std::uint32_t i = 0; i < count && count < 10000000u; ++i) readJail(fundedJails_);
    stream.GetUint32(count);                                              // +0x130 jails
    jails_.clear();
    for (std::uint32_t i = 0; i < count && count < 10000000u; ++i) readJail(jails_);
    stream.GetSint32(jailCapacity_);                                      // +0x148
    stream.GetSint32(jailPopulation_);                                    // +0x14c
    stream.GetSint32(criminals_);                                         // +0x150
    stream.GetSint32(arrestsPrev_);                                       // +0x154
    stream.GetSint32(arrestsThisMonth_);                                  // +0x15c
    stream.GetSint32(unjailedAdded_);                                     // +0x164
    stream.GetSint32(crimesPrev_);                                        // +0x158
    stream.GetSint32(crimesThisMonth_);                                   // +0x160
    if (version >= 8) {                                                   // +0x118: the file's helicopter source replaces the held one
        helicopterSource_ = nullptr;
        void* raw = nullptr;
        SC4ReadGZSerializable(stream, kGZIID_cISC4DispatchSource, &raw, false);
        if (auto* source = static_cast<IDispatchSource*>(raw)) {
            helicopterSource_ = dynamic_cast<cSC4PoliceHelicopterDispatchSource*>(source);
            source->Release();   // the read's reference (helicopterSource_ holds its own)
        }
    }
    if (std::getenv("SC4_DEBUG"))
        std::fprintf(stderr, "police: record version %u, helicopter source from the file: %s\n", version, helicopterSource_ ? "yes" : "no");
    return !stream.GetError();
}

void cSC4PoliceSimulator::ReadSimulatorTunableValues(const cISCPropertyHolder* exemplar) {
    tunables_ = PoliceTunables();
    // default curves: station and jail efficiency saturate at 110% for 120% funding; strike / jailbreak chance
    // rise linearly from 20% at 0 funding... as in the original constants
    const std::vector<SC4Point> efficiency{{0.0f, 0.0f}, {100.0f, 100.0f}, {120.0f, 110.0f}};
    stationEfficiency_.SetResponseCurveData(efficiency);
    jailEfficiency_.SetResponseCurveData(efficiency);
    const std::vector<SC4Point> chance{{0.0f, 20.0f}, {100.0f, 100.0f}};
    strikeChance_.SetResponseCurveData(chance);
    jailbreakChance_.SetResponseCurveData(chance);
    if (!exemplar) return;
    SC4Percentage percentage;
    auto readFraction = [&](std::uint32_t id, float& out) {
        if (cSCPropertyHelp::GetPropertyValue(exemplar, id, percentage)) out = percentage.value;
    };
    auto loadCurve = [&](cSC4ResponseCurve& curve, std::uint32_t id) {
        std::vector<float> values;
        if (exemplar->HasProperty(id) && cSCPropertyHelp::GetPropertyValue(exemplar, id, values))
            curve.SetResponseCurveData(values.data(), values.size());
    };
    readFraction(0x68ddae92, tunables_.unjailedFraction);
    loadCurve(stationEfficiency_, 0x68ddae93);
    loadCurve(jailEfficiency_, 0x68ddaea0);
    readFraction(0x68ddae95, tunables_.value1c8);
    readFraction(0x68ddae97, tunables_.rehabilitationRate);
    readFraction(0x68ddae9a, tunables_.strikeEfficiency);
    std::int32_t integer = 0;
    if (cSCPropertyHelp::GetPropertyValue(exemplar, 0x68ddae9b, integer)) tunables_.strikeMinDays = static_cast<std::uint32_t>(integer);
    readFraction(0x68ddae9c, tunables_.strikeEndFunding);
    if (cSCPropertyHelp::GetPropertyValue(exemplar, 0x68ddae9f, integer)) tunables_.value200 = integer;
    loadCurve(strikeChance_, 0x68ddae9e);
    loadCurve(jailbreakChance_, 0xea614f63);
    std::vector<float> range;
    if (exemplar->HasProperty(0xea614f64) && cSCPropertyHelp::GetPropertyValue(exemplar, 0xea614f64, range) && range.size() > 1) {
        tunables_.jailbreakMin = range[0] * 0.01f;
        tunables_.jailbreakMax = range[1] * 0.01f;
    }
    readFraction(0xea614f65, tunables_.jailbreakEndThreshold);
}

// ---- efficiency -----------------------------------------------------------------------------------------

float cSC4PoliceSimulator::GetStationEfficiency(IPoliceOccupant* station) {
    float fraction = 0.0f;
    if (!host_->FundingFraction(station, kPoliceStationFundingProperty, fraction)) fraction = 0.0f;
    float efficiency = stationEfficiency_.GetOutputValue(fraction * 100.0f) * 0.01f;
    if (IsStationOnStrike(station)) efficiency *= tunables_.strikeEfficiency;
    return efficiency;
}

float cSC4PoliceSimulator::CalculateJailEfficiency(IPoliceOccupant* jail) {
    float percent = 100.0f;
    float fraction = 0.0f;
    if (host_->FundingFraction(jail, kPoliceJailFundingProperty, fraction)) percent = fraction * 100.0f;
    return jailEfficiency_.GetOutputValue(percent) * 0.01f;
}

bool cSC4PoliceSimulator::ProtectionGetStationEffect(IPoliceOccupant* station, ProtectionEffect& effect) {
    cISCPropertyHolder* holder = station->PropertyHolder();
    effect.peak = 0;
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationEffectPeak, effect.peak);
    if (effect.peak == 0) return false;
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationEffectEdge, effect.edge);
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationRadius, effect.radius);
    float position[3];
    station->Position(position);
    effect.x = position[0];
    effect.z = position[2];
    effect.capacity = effect.peak;
    float factor;
    if (station->IsPropOccupant())
        factor = stationEfficiency_.GetOutputValue(host_->DepartmentBudgetFraction() * 100.0f) * (1.0f / 100.0f);
    else
        factor = GetStationEfficiency(station);
    cSC4ProtectionSimulator::AdjustProtectionEffect(effect, factor);
    return true;
}

bool cSC4PoliceSimulator::ProtectionGetDispatchEffect(IPoliceOccupant* station, ProtectionEffect& effect) {
    cISCPropertyHolder* holder = station->PropertyHolder();
    effect.x = effect.z = 0.0f;
    effect.peak = 0;
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceDispatchPeak, effect.peak);
    if (effect.peak == 0) return false;
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceDispatchEdge, effect.edge);
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceDispatchRadius, effect.radius);
    effect.capacity = effect.peak;
    cSC4ProtectionSimulator::AdjustProtectionEffect(effect, GetStationEfficiency(station));
    return true;
}

bool cSC4PoliceSimulator::GetStationDispatchRadius(IPoliceOccupant* station, float& radius) {
    ProtectionEffect effect;
    if (!ProtectionGetStationEffect(station, effect)) {
        radius = 0.0f;
        return false;
    }
    radius = effect.radius;
    return true;
}

// How much of the station's service the city asks for: `share` of its capacity is in use; below the edge
// strength the full effect applies, above the peak none, in between it falls off linearly.
bool cSC4PoliceSimulator::GetOccupantCoverage(IPoliceOccupant* station, const SC4Percentage& share, float& covered,
                                              float& strength) {
    ProtectionEffect effect;
    if (!ProtectionGetStationEffect(station, effect)) return false;
    strength = effect.radius;
    const std::uint32_t used = static_cast<std::uint32_t>(static_cast<long>(static_cast<float>(effect.capacity) * share.value));
    const std::uint32_t peak = static_cast<std::uint32_t>(effect.peak), edge = static_cast<std::uint32_t>(effect.edge);
    if (peak < used)
        covered = 0.0f;
    else if (used < edge)
        covered = effect.radius;
    else
        covered = (static_cast<float>(peak - used) * effect.radius) / static_cast<float>(peak - edge);
    return true;
}

// ---- criminals ------------------------------------------------------------------------------------------

// Spreads the criminals over the jails: each jail holds capacity * efficiency * (criminals / total capacity),
// everything above the total capacity stays on the streets.
void cSC4PoliceSimulator::RecalculateCriminalStatistics() {
    jailCapacity_ = 0;
    jailPopulation_ = 0;
    float fraction = 0.0f;
    if (!jails_.empty()) {
        for (IPoliceOccupant* jail : jails_) jailCapacity_ += GetJailCapacity(jail);
        if (jailCapacity_ > 0) fraction = jailCapacity_ < criminals_ ? 1.0f : static_cast<float>(criminals_) / static_cast<float>(jailCapacity_);
    }
    for (IPoliceOccupant* jail : jails_) {
        cISCPropertyHolder* holder = jail->PropertyHolder();
        std::uint32_t capacity = 0;
        cSCPropertyHelp::GetPropertyValue(holder, kPoliceJailCapacity, capacity);
        const std::uint32_t effective = static_cast<std::uint32_t>(RoundEven(static_cast<float>(capacity) * CalculateJailEfficiency(jail)));
        const std::uint32_t inmates = static_cast<std::uint32_t>(RoundEven(static_cast<float>(effective) * fraction));
        cSCPropertyHelp::SetPropertyValue(holder, kPoliceJailPopulation, inmates);
        jailPopulation_ += static_cast<int>(inmates);
    }
}

void cSC4PoliceSimulator::DoMonthlyCriminalRehabilitation() {
    const int released = RoundEven(static_cast<float>(criminals_) * tunables_.rehabilitationRate);
    if (released == 0) return;
    criminals_ = std::max(criminals_ - released, 0);
    RecalculateCriminalStatistics();
}

void cSC4PoliceSimulator::UpdatePoliceStationCrimeStats(IPoliceOccupant* station, UpdateCrimeType type) {
    std::vector<std::uint32_t> stats;
    if (!cSCPropertyHelp::GetPropertyValue(station->PropertyHolder(), kPoliceStationCrimeStats, stats)) stats.assign(4, 0);
    if (stats.size() < 4) stats.resize(4, 0);
    if (type == kRollover) {
        stats[1] = stats[3];
        stats[0] = stats[2];
        stats[2] = stats[3] = 0;
    } else if (type == kCrime || type == kArrest) {
        if (type == kArrest) ++stats[3];
        ++stats[2];
    }
    cSCPropertyHelp::SetPropertyValue(station->PropertyHolder(), kPoliceStationCrimeStats, stats);
}

void cSC4PoliceSimulator::ProcessMonthlyCrimeStats() {
    if (arrestsThisMonth_ > 0) {
        criminals_ = std::max(criminals_ + arrestsThisMonth_, 0);
        RecalculateCriminalStatistics();
    }
    arrestsPrev_ = arrestsThisMonth_;
    arrestsThisMonth_ = 0;
    crimesPrev_ = crimesThisMonth_;
    crimesThisMonth_ = 0;
    for (IProtectionStation* station : protection_.Stations()) UpdatePoliceStationCrimeStats(Police(station), kRollover);
    host_->AddHistory(kPoliceHistoryCrimes, crimesPrev_);
    host_->AddHistory(kPoliceHistoryArrests, arrestsPrev_);
}

int cSC4PoliceSimulator::ResetUnjailedCriminals() {
    const int allowed = static_cast<int>(static_cast<float>(jailCapacity_) * tunables_.unjailedFraction);
    int result;
    if (criminals_ < allowed) {
        result = unjailedAdded_;
    } else {
        result = (criminals_ - allowed) + unjailedAdded_;
        criminals_ = allowed;
    }
    unjailedAdded_ = 0;
    return result;
}

int cSC4PoliceSimulator::GetJailCapacity(IPoliceOccupant* jail) {
    cISCPropertyHolder* holder = jail->PropertyHolder();
    const float efficiency = CalculateJailEfficiency(jail);
    std::uint32_t capacity = 0;
    cSCPropertyHelp::GetPropertyValue(holder, kPoliceJailCapacity, capacity);
    return RoundEven(static_cast<float>(capacity) * efficiency);
}

// The station's budget record for the station funding purpose (this+0xa8 = 0x0a567baa): its cost and local funding.
bool cSC4PoliceSimulator::GetStationFunding(IPoliceOccupant* station, int* cost, SC4Percentage* fraction) const {
    int c = 0;
    float f = 0.0f;
    if (!host_->FundingInfo(station, kPoliceStationFundingProperty, c, f)) return false;
    if (fraction) fraction->value = f;
    if (cost) *cost = c;
    return true;
}

bool cSC4PoliceSimulator::SetStationFunding(IPoliceOccupant* station, const SC4Percentage& fraction) {
    return host_->SetFundingFraction(station, kPoliceStationFundingProperty, fraction);
}

long cSC4PoliceSimulator::GetJailCurrentUpkeepCost(IPoliceOccupant* jail, long maintenance) {
    float fraction = 0.0f;
    if (!host_->FundingFraction(jail, kPoliceJailFundingProperty, fraction)) return 0;
    return static_cast<long>(fraction * static_cast<float>(maintenance));
}

float cSC4PoliceSimulator::GetJailedPercentage() const {
    if (jailCapacity_ < criminals_) return 1.0f;
    return static_cast<float>(criminals_) / static_cast<float>(jailCapacity_);
}

int cSC4PoliceSimulator::GetPoliceStationArrestCount(IPoliceOccupant* station) {
    std::vector<std::uint32_t> stats;
    return cSCPropertyHelp::GetPropertyValue(station->PropertyHolder(), kPoliceStationCrimeStats, stats) && stats.size() > 1
               ? static_cast<int>(stats[1]) : 0;
}

int cSC4PoliceSimulator::GetPoliceStationCrimeCount(IPoliceOccupant* station) {
    std::vector<std::uint32_t> stats;
    return cSCPropertyHelp::GetPropertyValue(station->PropertyHolder(), kPoliceStationCrimeStats, stats) && !stats.empty()
               ? static_cast<int>(stats[0]) : 0;
}

// ---- strikes --------------------------------------------------------------------------------------------

bool cSC4PoliceSimulator::IsStationOnStrike(IPoliceOccupant* station) {
    std::uint32_t start = 0;
    return cSCPropertyHelp::GetPropertyValue(station->PropertyHolder(), kPoliceStrikeStartDate, start) && start != 0;
}

// A station strikes with a chance from the strike curve of its funding; once striking it stays out at least
// `strikeMinDays` and then returns when funding recovered to the end threshold. True when the state changed.
bool cSC4PoliceSimulator::UpdateStrikingState(IPoliceOccupant* station) {
    const std::uint32_t date = static_cast<std::uint32_t>(host_->CurrentDay());
    std::uint32_t start = 0;
    cSCPropertyHelp::GetPropertyValue(station->PropertyHolder(), kPoliceStrikeStartDate, start);
    std::uint32_t next;
    float fraction = 0.0f;
    if (start == 0) {
        const bool found = host_->FundingFraction(station, kPoliceStationFundingProperty, fraction);
        const float chance = strikeChance_.GetOutputValue(found ? fraction * 100.0f : 100.0f) * 0.01f;
        next = static_cast<float>(random_.RandomDoubleUniform()) < chance ? date : 0;
    } else {
        next = 0;
        if (date - start <= tunables_.strikeMinDays) {
            if (!host_->FundingFraction(station, kPoliceStationFundingProperty, fraction)) fraction = 1.0f;
            next = start;
            if (tunables_.strikeEndFunding <= fraction) next = 0;
        }
    }
    if (next == start) return false;
    cSCPropertyHelp::SetPropertyValue(station->PropertyHolder(), kPoliceStrikeStartDate, next);
    host_->SetStrikerGroup(station, next != 0);
    return true;
}

float cSC4PoliceSimulator::GetChanceOfStrike() {
    if (onStrike_) return 1.0f;
    float chance = 0.0f;
    for (IProtectionStation* station : protection_.Stations()) {
        float fraction = 0.0f;
        const bool found = host_->FundingFraction(Police(station), kPoliceStationFundingProperty, fraction);
        const float c = strikeChance_.GetOutputValue(found ? fraction * 100.0f : 100.0f) * 0.01f;
        chance = (chance + c) - c * chance;
    }
    return chance;
}

bool cSC4PoliceSimulator::BeginStrike(IPoliceOccupant* station) {
    if (onStrike_) return false;
    onStrike_ = true;
    strikeStart_ = host_->CurrentDay();
    host_->PostMessage(kPoliceMessageStrikeBegin, station);
    return true;
}

bool cSC4PoliceSimulator::EndStrike() {
    if (!onStrike_) return false;
    onStrike_ = false;
    strikeStart_ = 0;
    host_->PostMessage(kPoliceMessageStrikeEnd, nullptr);
    return true;
}

int cSC4PoliceSimulator::GetStrikeLength() { return strikeStart_ == 0 ? -1 : host_->CurrentDay() - strikeStart_; }

int cSC4PoliceSimulator::GetStrikingStations(std::list<IPoliceOccupant*>& out) {
    int count = 0;
    if (!onStrike_) return 0;
    for (IProtectionStation* station : protection_.Stations()) {
        if (IsStationOnStrike(Police(station))) {
            out.push_back(Police(station));
            ++count;
        }
    }
    return count;
}

// Original quirk kept: once one station changed state, every later striking station (re)starts the city-wide
// strike because the "changed" flag is sticky across the loop.
void cSC4PoliceSimulator::CheckForStrikeStartOrEnd() {
    if (protection_.Stations().empty()) return;
    int striking = 0;
    bool changed = false;
    for (IProtectionStation* station : protection_.Stations()) {
        IPoliceOccupant* police = Police(station);
        if (UpdateStrikingState(police)) changed = true;
        if (IsStationOnStrike(police)) {
            ++striking;
            if (changed) BeginStrike(police);
        }
    }
    if (changed) {
        if (striking == 0 && IsOnStrike()) EndStrike();
        protection_.UpdateUnadjustedProtectionGrid();
    }
}

// ---- jailbreaks -----------------------------------------------------------------------------------------

bool cSC4PoliceSimulator::IsInJailbreak(IPoliceOccupant* jail) const {
    if (!jail || !IsJail(jail)) return false;
    return std::find(jailbreakBuildings_.begin(), jailbreakBuildings_.end(), jail) != jailbreakBuildings_.end();
}

float cSC4PoliceSimulator::GetChanceOfJailbreak(IPoliceOccupant* jail) {
    if (!jail || !IsJail(jail) || jailPopulation_ < 1) return 0.0f;
    if (IsInJailbreak(jail)) return 0.0f;
    return jailbreakChance_.GetOutputValue(GetJailedPercentage() * 100.0f) * 0.01f;
}

bool cSC4PoliceSimulator::BeginJailbreak(IPoliceOccupant* jail) {
    if (!jail || !IsJail(jail) || IsInJailbreak(jail)) return false;
    jailbreakBuildings_.push_back(jail);
    if (cIGZUnknown* object = jail->Object()) object->AddRef();   // Windows 0x006e1b62: held until the jailbreak ends, demolished or not
    const float fraction = static_cast<float>(random_.RandomDoubleRangeUniform(tunables_.jailbreakMin, tunables_.jailbreakMax));
    const int escaped = RoundEven(static_cast<float>(GetJailCapacity(jail)) * fraction);
    if (escaped != 0) {
        criminals_ = std::max(criminals_ - escaped, 0);
        RecalculateCriminalStatistics();
    }
    host_->PostMessage(kPoliceMessageJailbreakBegin, jail);
    host_->SetJailbreakGroup(jail, true);
    return true;
}

// Quirk kept: always reports false even when the jailbreak ended.
bool cSC4PoliceSimulator::EndJailbreak(IPoliceOccupant* jail) {
    if (!jail || !IsJail(jail)) return false;
    host_->SetJailbreakGroup(jail, false);
    auto it = FindIn(jailbreakBuildings_, jail);
    if (it == jailbreakBuildings_.end()) return false;
    host_->PostMessage(kPoliceMessageJailbreakEnd, jail);
    jailbreakBuildings_.erase(it);
    if (cIGZUnknown* object = jail->Object()) object->Release();
    return false;
}

void cSC4PoliceSimulator::CheckForJailbreakEnd() {
    for (auto it = jailbreakBuildings_.begin(); it != jailbreakBuildings_.end();) {
        IPoliceOccupant* jail = *it++;
        if (GetJailedPercentage() < tunables_.jailbreakEndThreshold) EndJailbreak(jail);
    }
}

void cSC4PoliceSimulator::CheckForJailbreakStart() {
    for (IPoliceOccupant* jail : std::list<IPoliceOccupant*>(jails_)) {
        const float chance = GetChanceOfJailbreak(jail);
        if (0.0f < chance && static_cast<float>(random_.RandomDoubleUniform()) < chance) BeginJailbreak(jail);
    }
}

// Windows 0x006e08a0: with no jailbreak the caller's list is left as it is and the answer is 0; otherwise the list is
// replaced (CopyOccupantList) and its length answered.
int cSC4PoliceSimulator::GetJailbreakBuildings(std::list<IPoliceOccupant*>& out) const {
    if (jailbreakBuildings_.empty()) return 0;
    out.assign(jailbreakBuildings_.begin(), jailbreakBuildings_.end());
    return static_cast<int>(out.size());
}

// ---- buildings ------------------------------------------------------------------------------------------

bool cSC4PoliceSimulator::IsPoliceStation(IPoliceOccupant* occupant) { return occupant->PropertyHolder()->HasProperty(kPoliceStationRadius); }
bool cSC4PoliceSimulator::IsJail(IPoliceOccupant* occupant) { return occupant->PropertyHolder()->HasProperty(kPoliceJailCapacity); }

// The three occupant hooks post 0xa949569a (data: the simulator) only for police stations: vslot 0xb0 is
// IsPoliceStation(occupant); the decompile drops the occupant argument (it is in RSI, checked against the disassembly).
void cSC4PoliceSimulator::DoOccupantInserted(IPoliceOccupant* occupant) {
    protection_.DoOccupantInserted(occupant);
    if (occupant->OccupantType() != kProtectionBuildingOccupantType) return;
    if (IsPoliceStation(occupant)) host_->PostMessage(kPoliceMessageStationsChanged, nullptr);
    if (!IsJail(occupant)) return;
    jails_.push_back(occupant);
    cSC4ProtectionSimulator::HoldReference(jailReferences_, occupant->Object());
    // Windows 0x006e1db0: with a budget item for the jail's funding whose department exists, the funded list and the department
    if (host_->FundingDepartmentExists(occupant, kPoliceJailFundingProperty)) {
        if (FindIn(fundedJails_, occupant) == fundedJails_.end()) {
            fundedJails_.push_back(occupant);
            cSC4ProtectionSimulator::HoldReference(fundedJailReferences_, occupant->Object());
        }
        host_->RegisterFundedStation(occupant, kPoliceJailFundingProperty, true);
    }
    RecalculateCriminalStatistics();
}

bool cSC4PoliceSimulator::ReconcileWithCity(const std::vector<IPoliceOccupant*>& buildings, int counts[4]) {
    int stationsDropped = 0, stationsAdded = 0, jailsDropped = 0, jailsAdded = 0;
    protection_.ReconcileStations(std::vector<IProtectionStation*>(buildings.begin(), buildings.end()), &stationsDropped, &stationsAdded);
    const auto inCity = [&](IPoliceOccupant* jail) { return std::find(buildings.begin(), buildings.end(), jail) != buildings.end(); };
    for (auto it = fundedJails_.begin(); it != fundedJails_.end();) {
        if (inCity(*it)) { ++it; continue; }
        cIGZUnknown* const object = (*it)->Object();
        it = fundedJails_.erase(it);
        cSC4ProtectionSimulator::DropReference(fundedJailReferences_, object);
    }
    for (auto it = jails_.begin(); it != jails_.end();) {
        if (inCity(*it)) { ++it; continue; }
        // versions up to 0.1.7 left a demolished jail of a loaded city in the budget too: the city paid for it
        host_->RegisterFundedStation(*it, kPoliceJailFundingProperty, false);
        cIGZUnknown* const object = (*it)->Object();
        it = jails_.erase(it);
        cSC4ProtectionSimulator::DropReference(jailReferences_, object);
        ++jailsDropped;
    }
    for (IPoliceOccupant* building : buildings) {
        if (!building || building->OccupantType() != kProtectionBuildingOccupantType || !IsJail(building)) continue;
        if (FindIn(jails_, building) == jails_.end()) {
            jails_.push_back(building);
            cSC4ProtectionSimulator::HoldReference(jailReferences_, building->Object());
            ++jailsAdded;
        }
        if (FindIn(fundedJails_, building) == fundedJails_.end() && host_->FundingDepartmentExists(building, kPoliceJailFundingProperty)) {
            fundedJails_.push_back(building);
            cSC4ProtectionSimulator::HoldReference(fundedJailReferences_, building->Object());
        }
    }
    if (jailsDropped != 0 || jailsAdded != 0) RecalculateCriminalStatistics();
    if (counts) { counts[0] = stationsDropped; counts[1] = stationsAdded; counts[2] = jailsDropped; counts[3] = jailsAdded; }
    return stationsDropped != 0 || stationsAdded != 0 || jailsDropped != 0 || jailsAdded != 0;
}

void cSC4PoliceSimulator::DoOccupantRemoved(IPoliceOccupant* occupant) {
    if (occupant->OccupantType() != kProtectionBuildingOccupantType) return;
    const cRetainedReference keep(occupant->Object());   // the lists below may hold the last references
    auto funded = FindIn(fundedJails_, occupant);
    if (funded != fundedJails_.end()) {
        fundedJails_.erase(funded);
        cSC4ProtectionSimulator::DropReference(fundedJailReferences_, occupant->Object());
    }
    auto jail = FindIn(jails_, occupant);
    if (jail != jails_.end()) {
        jails_.erase(jail);
        cSC4ProtectionSimulator::DropReference(jailReferences_, occupant->Object());
        float fraction = 0.0f;
        if (host_->FundingFraction(occupant, kPoliceJailFundingProperty, fraction))
            host_->RegisterFundedStation(occupant, kPoliceJailFundingProperty, false);
        RecalculateCriminalStatistics();
    }
    protection_.DoOccupantRemoved(occupant);
    if (IsPoliceStation(occupant)) host_->PostMessage(kPoliceMessageStationsChanged, nullptr);
}

void cSC4PoliceSimulator::DoOccupantChanged(IPoliceOccupant* occupant) {
    protection_.DoOccupantChanged(occupant);
    if (IsPoliceStation(occupant)) host_->PostMessage(kPoliceMessageStationsChanged, nullptr);
}

// 0x1000a5826: a null cost succeeds without asking the budget; otherwise the budget record's cost (+0x10).
bool cSC4PoliceSimulator::ProtectionGetStationFunding(IPoliceOccupant* station, int* cost) const {
    if (!cost) return true;
    int c = 0;
    float f = 0.0f;
    if (!host_->FundingInfo(station, kPoliceStationFundingProperty, c, f)) return false;
    *cost = c;
    return true;
}

IPoliceOccupant* cSC4PoliceSimulator::GetNearestStation(int cellX, int cellZ) {
    float x = 0.0f, z = 0.0f;
    host_->CellCenterToPosition(cellX, cellZ, x, z);
    return GetNearestStation(x, z);
}

// A crime on a lot: with police coverage at the lot's cell above the tunable threshold (property 0x68ddae9f, default 16) it
// counts as an arrest for the month (and the nearest station's arrests), otherwise the criminal stays at large (and the
// station's crimes count it); either way the month's crimes grow by one.
void cSC4PoliceSimulator::DoCrimeEvent(cIGZUnknown* lot) {
    int x = 0, z = 0;
    if (!host_->MessageLotCell(lot, x, z)) return;
    const cSC4SimGrid<std::uint8_t>* coverage = protection_.AdjustedGrid();
    const int covered = coverage ? coverage->GetCellValue(x, z) : 0;   // the coverage grid's vslot 0x1c
    IPoliceOccupant* station = GetNearestStation(x, z);
    if (tunables_.value200 < covered) {
        ++arrestsThisMonth_;
        if (station) UpdatePoliceStationCrimeStats(station, kArrest);
    } else {
        ++unjailedAdded_;
        if (station) UpdatePoliceStationCrimeStats(station, kCrime);
    }
    ++crimesThisMonth_;
}

IPoliceOccupant* cSC4PoliceSimulator::GetNearestStation(float x, float z) {
    IPoliceOccupant* best = nullptr;
    float bestDistance = 3.4028235e+38f;
    for (IProtectionStation* station : protection_.Stations()) {
        float position[3];
        station->Position(position);
        const float distance = std::sqrt((position[0] - x) * (position[0] - x) + (position[2] - z) * (position[2] - z));
        if (distance < bestDistance) {
            bestDistance = distance;
            best = Police(station);
        }
    }
    return best;
}

int cSC4PoliceSimulator::GetTotalDispatchCount() {
    int total = 0;
    for (IProtectionStation* station : protection_.Stations()) {
        std::uint32_t count = 0;
        total += cSCPropertyHelp::GetPropertyValue(Police(station)->PropertyHolder(), kPoliceStationDispatchCount, count)
                     ? static_cast<int>(count) : 0;
    }
    return total;
}

bool cSC4PoliceSimulator::GetDispatchesAtStation(IPoliceOccupant* station, std::uint32_t* mask, std::uint32_t* baseCall,
                                                 std::uint32_t* count) {
    cISCPropertyHolder* holder = station->PropertyHolder();
    std::uint32_t total = 0;
    if (!cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationDispatchCount, total)) return false;
    if (count) *count = total;
    if (mask) {
        std::uint32_t flags = 0;
        if (!cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationAvailability, flags)) return false;
        *mask = ((1u << (total & 31)) - 1u) & flags;
    }
    if (baseCall) {
        std::uint32_t base = 0;
        if (!cSCPropertyHelp::GetPropertyValue(holder, kPoliceStationBaseCallNumber, base)) return false;
        *baseCall = base;
    }
    return true;
}

// ---- schedule and protection hooks --------------------------------------------------------------------------

void cSC4PoliceSimulator::DoMonthlySimulation() {
    DoMonthlyCriminalRehabilitation();
    CheckForStrikeStartOrEnd();
    CheckForJailbreakEnd();
    CheckForJailbreakStart();
}

// The original resets the funding scale to 1.0 every day before the base sweep (efficiency is applied to the
// station effects instead).
void cSC4PoliceSimulator::DoDailySimulation() {
    protection_.scale = 1.0f;
    protection_.DoDailySimulation();
}

void cSC4PoliceSimulator::ProtectionEndOfCycle() {
    host_->AddHistory(kPoliceHistoryPercentCoverage, static_cast<int>(protection_.CoverageShare() * 100.0f));
    host_->AddHistory(kPoliceHistoryAverageCoverage, static_cast<int>(protection_.AverageProtection()));
    host_->PostMessage(kPoliceMessageCoverage, nullptr);
}

bool cSC4PoliceSimulator::GetStationEffect(IProtectionStation* station, ProtectionEffect& effect) {
    return ProtectionGetStationEffect(Police(station), effect);
}

void cSC4PoliceSimulator::SetStationDispatchMask(IProtectionStation* station, std::uint32_t mask) {
    cSCPropertyHelp::SetPropertyValue(Police(station)->PropertyHolder(), kPoliceStationAvailability, mask);
}

void cSC4PoliceSimulator::SetStationDispatchOffset(IProtectionStation* station, std::uint32_t offset) {
    cSCPropertyHelp::SetPropertyValue(Police(station)->PropertyHolder(), kPoliceStationBaseCallNumber, offset);
}

void cSC4PoliceSimulator::GetStationInfo(IProtectionStation* station, int* available, std::uint32_t* offset,
                                         std::uint32_t* count) {
    std::uint32_t mask = 0, base = 0, total = 0;
    const bool ok = GetDispatchesAtStation(Police(station), available ? &mask : nullptr, offset ? &base : nullptr, count ? &total : nullptr);
    if (available) *available = ok ? static_cast<int>(mask) : 0;
    if (offset) *offset = ok ? base : 0;
    if (count) *count = ok ? total : 0;
}

void cSC4PoliceSimulator::RegisterStationProperty(IProtectionStation* station, bool add) {
    host_->RegisterFundedStation(Police(station), kPoliceStationFundingProperty, add);
}

void cSC4PoliceSimulator::GetDispatchEffect(const ProtectionDispatchInfo& info, ProtectionEffect& effect) {
    if (info.origin) ProtectionGetDispatchEffect(Police(info.origin), effect);
}

}  // namespace sc4
