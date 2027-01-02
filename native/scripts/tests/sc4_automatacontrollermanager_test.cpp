#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <list>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include <unistd.h>

#include "rz/PortMemoryStreams.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AutomataControllerManager.h"
#include "sc4/DBSegment.h"
#include "sc4/PlaceRevisions.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)
using namespace sc4;

namespace {
struct Occ final : cSC4Occupant {
    float pos[3], lo[3], hi[3];
    Occ(float x, float z) : pos{x, 0, z}, lo{x - 8, 0, z - 8}, hi{x + 8, 10, z + 8} {}
    void GetPosition(float* p) override { for (int i = 0; i < 3; ++i) p[i] = pos[i]; }
    void GetBoundingBox(float* a, float* b) override { for (int i = 0; i < 3; ++i) { a[i] = lo[i]; b[i] = hi[i]; } }
};
Occ* NewOcc(float x, float z) { auto* o = new Occ(x, z); o->AddRef(); return o; }

struct Ctl : cSC4AutomataController {
    std::uint32_t type = kControllerTypeGenerator;
    int shutdowns = 0, ticks = 0, timeChecks = 0, sourceChanges = 0, effectChecks = 0, viewChanges = 0, removals = 0;
    bool tickable = true, expired = false;
    void Spawned(IControllerAutomaton* a) { Keep(a); a->AddRef(); ++automataCount_; }   // as a generator adds one
    bool HandleRemoveAutomaton(IControllerAutomaton* a) override { ++removals; return cSC4AutomataController::HandleRemoveAutomaton(a); }
    std::uint32_t GetControllerType() const override { return type; }
    bool Shutdown() override { ++shutdowns; return cSC4AutomataController::Shutdown(); }
    bool IsTickable() const override { return tickable; }
    bool IsExpired() const override { return expired; }
    void DoAnimationTick(float, std::uint32_t, const ControllerTime&) override { ++ticks; }
    void CheckTimeOfDay(const ControllerTime&, const ControllerTime&) override { ++timeChecks; }
    void NotifySourceDataChanged() override { ++sourceChanges; }
    void CheckEffectTriggers() override { ++effectChecks; }
    void UpdateInView(const float*, const float*) override { ++viewChanges; }
};
struct Att : cSC4AutomataAttractor {
    static inline std::vector<Att*> order;   // the manager's own, taken with "an hour passed", which goes to each and changes none
    int id = -1;
    cSC4AutomataControllerManager* manager = nullptr;
    std::uint32_t GetControllerType() const override { return kControllerTypeAttractor; }
    void CheckTimeOfDay(const ControllerTime&, const ControllerTime&) override { order.push_back(this); }
};

struct Automaton final : IControllerAutomaton {
    int refs = 1;
    IControllerAutomaton* leader = reinterpret_cast<IControllerAutomaton*>(1);
    int removedFrom = 0;
    void AddRef() override { ++refs; }
    void Release() override { --refs; }
    void SetController(void*) override {}
    void SetPosition(const float*) override {}
    IControllerLeader* GetLeader() override { return nullptr; }
    void SetLeader(IControllerAutomaton* l) override { leader = l; }
};

struct Unk : cIGZUnknown {
    int refs = 1;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
};
struct Clock final : IControllerClock {
    int refs = 1, hour = 6, minute = 30;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    int Hour() override { return hour; }
    int Minute() override { return minute; }
};
struct GroupTemplate final : IOccupantGroupTemplate {
    std::list<tControllerTemplate*> templates;
    float chance = 1.0f;
    cISC4Occupant* matching = nullptr;
    bool Matches(cISC4Occupant* o) override { return o == matching; }
    float SpawnChance() override { return chance; }
    const std::list<tControllerTemplate*>& ControllerTemplates() override { return templates; }
};
struct Script final : IControllerScriptSystem {
    int refs = 1;
    std::list<IOccupantGroupTemplate*> groups;
    std::map<std::string, IOccupantGroupTemplate*> byName;
    std::map<std::uint32_t, IOccupantGroupTemplate*> byId;
    std::map<std::string, tControllerTemplate*> templates;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    const std::list<IOccupantGroupTemplate*>& OccupantGroupTemplates() override { return groups; }
    IOccupantGroupTemplate* FindGroupTemplate(const cIGZString& n) override { auto it = byName.find(n.ToChar()); return it == byName.end() ? nullptr : it->second; }
    IOccupantGroupTemplate* FindGroupTemplate(std::uint32_t id) override { auto it = byId.find(id); return it == byId.end() ? nullptr : it->second; }
    tControllerTemplate* FindControllerTemplate(const cIGZString& n) override { auto it = templates.find(n.ToChar()); return it == templates.end() ? nullptr : it->second; }
};
struct Server final : cIGZMessageServer2 {
    std::vector<std::uint32_t> added, removed, sent;
    std::vector<void*> sentVoid;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool MessageSend(cIGZMessage2* m) override { sent.push_back(m->GetType()); sentVoid.push_back(static_cast<cIGZMessage2Standard*>(m)->GetVoid1()); return true; }
    bool MessagePost(cIGZMessage2*, bool) override { return true; }
    bool AddNotification(cIGZMessageTarget2*, std::uint32_t t) override { added.push_back(t); return true; }
    bool RemoveNotification(cIGZMessageTarget2*, std::uint32_t t) override { removed.push_back(t); return true; }
    bool GeneralMessagePostToTarget(cIGZMessage2*, cIGZMessageTarget2*) override { return true; }
    bool CancelGeneralMessagePostsToTarget(cIGZMessageTarget2*) override { return true; }
    bool OnTick(std::uint32_t) override { return true; }
    std::uint32_t GetMessageQueueSize() override { return 0; }
    void SetAlwaysClearQueueOnTick(bool) override {}
    std::uint32_t GetRefCount() const override { return 1; }
    bool CreateMessage(std::uint32_t, std::uint32_t, void**) override { return false; }
};

// An automaton in a save: the stream writes and reads this object and asks it for the automaton, one reference with it.
constexpr std::uint32_t kSavedClass = 0x51a7ed01, kAutomatonIid = 0xa9b40f05;
struct Saved final : cIGZSerializable {
    Automaton* who;
    std::uint32_t refs = 1;
    explicit Saved(Automaton* a) : who(a) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIGZSerializable) { ++refs; *out = static_cast<cIGZSerializable*>(this); return true; }
        if (iid != kAutomatonIid) return false;
        who->AddRef();
        *out = static_cast<IControllerAutomaton*>(who);
        return true;
    }
    std::uint32_t AddRef() override { return ++refs; }
    std::uint32_t Release() override { return --refs; }
    bool Write(cIGZOStream&) const override { return true; }
    bool Read(cIGZIStream&) override { return true; }
    std::uint32_t GetGZCLSID() const override { return kSavedClass; }
};
struct SavedFactory final : ISerializableFactory {
    Saved* object;
    explicit SavedFactory(Saved* o) : object(o) {}
    cIGZSerializable* CreateSerializable(std::uint32_t id) override {
        if (id != kSavedClass) return nullptr;
        object->AddRef();
        return object;
    }
};
// What `write` puts into a save, then read back by `read`.
template <class Write, class Read>
void SaveAndRead(Saved& object, Write write, Read read) {
    const char* tmp = std::getenv("TMPDIR");
    const std::string path = std::string(tmp ? tmp : "/tmp") + "/sc4_automatacontrollermanager_test_" + std::to_string(getpid()) + ".sc4";
    const cGZPersistResourceKey key{0x10101010, 0x20202020, 7};
    {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true) && seg->OpenOStream(key, &os, true));
        write(*os);
        CHECK(seg->CloseOStream(os));
        os->Release();
        CHECK(seg->SaveClassObjects() && seg->Close());
    }
    SavedFactory factory(&object);
    SetSerializableFactory(&factory);
    {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        cISC4DBSegmentIStream* is = nullptr;
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(true, false) && seg->LoadClassObjects(0) && seg->OpenIStream(key, &is));
        read(*is);
        CHECK(seg->CloseIStream(is));
        is->Release();
        CHECK(seg->Close());
    }
    SetSerializableFactory(nullptr);
    unlink(path.c_str());
}

struct CtrlHost final : IAutomataControllerHost {
    Unk city;
    bool network = true;
    std::vector<std::pair<int, int>> networkQueries;
    std::uint32_t rnd = 0;
    bool hasLot = false;
    SC4CellRect lot{0, 0, 1, 1};
    std::uint32_t facing = 0;
    cIGZUnknown* CityContext() override { return &city; }
    bool GetOccupantLot(cISC4Occupant*, SC4CellRect& r, std::uint32_t& f) override { if (!hasLot) return false; r = lot; f = facing; return true; }
    bool PointInCity(float, float) override { return true; }
    float TerrainHeight(float, float) override { return 0; }
    float CityTerrainHeight(float, float) override { return 0; }
    float GroundHeight(float, float) override { return 0; }
    float CityWidth() override { return 1024.0f; }
    float CityDepth() override { return 1024.0f; }
    IControllerQueue* queue = nullptr;
    IControllerQueue* GetQueue(cISC4Occupant*, bool) override { return queue; }
    // as the real host: an automaton has a link once somebody was handed one (here: it is in `linked`)
    std::set<void*> linked;
    IControllerAutomaton* ExistingAutomatonLink(void* object) override {
        return linked.count(object) ? static_cast<IControllerAutomaton*>(object) : nullptr;
    }
    std::map<const IControllerAutomaton*, const cIGZSerializable*> saved;   // what is written for an automaton
    const cIGZSerializable* AutomatonObject(IControllerAutomaton* link) override { return saved.count(link) ? saved[link] : nullptr; }
    int linksAsked = 0;
    IControllerAutomaton* AutomatonLink(void* object) override { ++linksAsked; return static_cast<IControllerAutomaton*>(object); }
    void RegisterActiveController(void*) override {}
    bool BeginEffectQuery() override { return false; }
    bool IsEffectActive(std::uint32_t) override { return false; }
    void EndEffectQuery() override {}
    bool SoundAvailable() override { return false; }
    void PostSound(std::uint32_t, std::uint32_t, std::int64_t, std::int64_t, std::int64_t) override {}
    std::uint32_t RandomBelow(std::uint32_t) override { return rnd; }
    bool ViewAvailable() override { return false; }
    bool IsPointInViewFrustum(const float*) override { return false; }
    int CityCellsX() override { return 64; }
    int CityCellsZ() override { return 64; }
    bool HasNetworkAt(int x, int z) override { networkQueries.push_back({x, z}); return network; }
};

struct MgrHost final : IControllerManagerHost {
    Clock clock;
    Script script;
    Server server;
    std::vector<std::string> cheats, reports;
    bool cheatMgr = true, debug = true, layers = true;
    int tickAdds = 0, tickRemoves = 0, cheatListenerAdds = 0, cheatListenerRemoves = 0;
    float view[3] = {0, 0, 0};
    int zoom = 0;
    double random = 0.0;
    std::map<const cISC4Occupant*, const void*> lots;
    std::vector<Ctl*> made;
    IControllerClock* AcquireClock() override { return &clock; }
    IControllerScriptSystem* AcquireScriptSystem() override { return &script; }
    cIGZMessageServer2* MessageServer() override { return &server; }
    void AddTickNotification(cIGZMessageTarget2*, int) override { ++tickAdds; }
    void RemoveTickNotification(cIGZMessageTarget2*, int) override { ++tickRemoves; }
    bool CheatManagerAvailable() override { return cheatMgr; }
    bool DebugFunctionalityEnabled() override { return debug; }
    void RegisterCheat(std::uint32_t, const char* n) override { cheats.push_back(n); }
    void UnregisterCheat(std::uint32_t) override { cheats.push_back("-"); }
    void AddCheatListener(cIGZMessageTarget*) override { ++cheatListenerAdds; }
    void RemoveCheatListener(cIGZMessageTarget*) override { ++cheatListenerRemoves; }
    bool AutomataLayersRunning() override { return layers; }
    const float* ViewPosition() override { return view; }
    int ViewZoom() override { return zoom; }
    cSC4AutomataController* CreateController(std::uint32_t key) override {
        Ctl* c;
        if (key == kControllerTypeAttractor) { auto* a = new Att(); a->AddRef(); return a; }
        c = new Ctl();
        c->AddRef();
        made.push_back(c);
        return c;
    }
    int lotAsks = 0;
    const void* LotOf(cISC4Occupant* o) override { ++lotAsks; auto it = lots.find(o); return it == lots.end() ? nullptr : it->second; }
    double RandomDouble() override { return random; }
    void Report(const std::string& m) override { reports.push_back(m); }
};

tControllerTemplate* NewTemplate(const char* name, std::uint32_t type = kControllerTypeGenerator) {
    auto* t = new tGeneratorTemplate();
    t->name.AssignFromCString(name);
    t->classKey = type;
    t->controllerType = type;
    t->radius = 20.0f;
    return t;
}
[[maybe_unused]] std::string S(const cIGZString& s) { return std::string(s.ToChar(), s.Strlen()); }

cRZMessage2Standard* Msg(std::uint32_t type) {
    auto* m = new cRZMessage2Standard();
    m->AddRef();
    m->SetType(type);
    return m;
}

// ---- the walk over every active controller (UpdateControllers), on a hilly city with lots and a view of a part of it. The city's
// parts are looked up by a cast, as the application's host does.
struct Hills final : Unk {
    float At(float x, float z) const { return 40.0f * std::sin(x * 0.01f) + 25.0f * std::cos(z * 0.013f); }
};
struct Lots final : Unk {
    bool At(float x, float z, SC4CellRect& r) const {
        const int cx = static_cast<int>(x) / 16, cz = static_cast<int>(z) / 16;
        if ((cx / 3 + cz / 2) % 3 == 0) return false;
        r = {cx / 3 * 3, cz / 2 * 2, cx / 3 * 3 + 2, cz / 2 * 2 + 1};
        return true;
    }
};
struct WalkHost : IAutomataControllerHost {
    Unk city;
    Hills hills;
    Lots lots;
    cIGZUnknown* parts[2] = {&hills, &lots};
    Hills* ground = nullptr;
    Lots* plots = nullptr;
    float side = 1024.0f, view[6] = {300, 700, -20, 30, 200, 500};   // the view: x, height and z from .. to
    int walks = 0;
    Hills* Ground() { return ground ? ground : dynamic_cast<Hills*>(parts[0]); }
    void BeginWalk() override { ++walks; ground = dynamic_cast<Hills*>(parts[0]); plots = dynamic_cast<Lots*>(parts[1]); }
    void EndWalk() override { ground = nullptr; plots = nullptr; }
    cIGZUnknown* CityContext() override { return &city; }
    bool GetOccupantLot(cISC4Occupant* o, SC4CellRect& r, std::uint32_t& facing) override {
        float p[3];
        o->GetPosition(p);
        facing = 0;
        return (plots ? plots : dynamic_cast<Lots*>(parts[1]))->At(p[0], p[2], r);
    }
    bool PointInCity(float x, float z) override { return x >= 0 && z >= 0 && x < side && z < side; }
    float TerrainHeight(float x, float z) override { return Ground()->At(x, z); }
    float CityTerrainHeight(float x, float z) override { return Ground()->At(x, z); }
    float GroundHeight(float x, float z) override { return Ground()->At(x, z); }
    float CityWidth() override { return side; }
    float CityDepth() override { return side; }
    IControllerQueue* GetQueue(cISC4Occupant*, bool) override { return nullptr; }
    void RegisterActiveController(void*) override {}
    bool BeginEffectQuery() override { return false; }
    bool IsEffectActive(std::uint32_t) override { return false; }
    void EndEffectQuery() override {}
    bool SoundAvailable() override { return false; }
    void PostSound(std::uint32_t, std::uint32_t, std::int64_t, std::int64_t, std::int64_t) override {}
    std::uint32_t RandomBelow(std::uint32_t) override { return 0; }
    bool ViewAvailable() override { return true; }
    bool IsPointInViewFrustum(const float* p) override {
        return p[0] >= view[0] && p[0] <= view[1] && p[1] >= view[2] && p[1] <= view[3] && p[2] >= view[4] && p[2] <= view[5];
    }
    int CityCellsX() override { return static_cast<int>(side) / 16; }
    int CityCellsZ() override { return static_cast<int>(side) / 16; }
};
// What the original's two calls answer for a controller: its box with the terrain's heights, then the view test of its position and
// of the box's four corners.
bool InViewAsOriginal(cSC4AutomataController& c, WalkHost& host) {
    if (c.CheckFlag(kCtrlFlagAlwaysVisible)) return true;
    float lo[3], hi[3], p[3] = {0, 0, 0};
    c.GetBoundingBox(lo, hi);
    c.GetPosition(p);
    lo[1] = host.PointInCity(lo[0], lo[2]) ? host.TerrainHeight(lo[0], lo[2]) : p[1];
    hi[1] = host.PointInCity(hi[0], hi[2]) ? host.TerrainHeight(hi[0], hi[2]) : p[1];
    const float points[5][3] = {{p[0], p[1], p[2]}, {lo[0], lo[1], lo[2]}, {hi[0], lo[1], lo[2]}, {hi[0], hi[1], hi[2]}, {lo[0], hi[1], hi[2]}};
    bool in = false;
    for (const auto& point : points) in = in || host.IsPointInViewFrustum(point);
    return in;
}
void TestWalk(MgrHost& managerHost, int count, float side, int rounds, bool timing) {
    WalkHost host;
    host.side = side;
    SetAutomataControllerHost(&host);
    auto* mgr = new cSC4AutomataControllerManager();
    mgr->AddRef();
    mgr->Init();
    tAttractorTemplate tmpl;
    tmpl.name.AssignFromCString("Walk");
    tmpl.classKey = tmpl.controllerType = kControllerTypeAttractor;
    std::uint32_t seed = 4711;
    const auto below = [&seed](float n) { seed = seed * 1103515245u + 12345u; return static_cast<float>((seed >> 8) & 0xffff) * n / 65536.0f; };
    std::vector<Occ*> occupants;
    std::vector<cSC4AutomataController*> controllers;
    const std::uint32_t kinds[6] = {0, 0, 0, kCtrlFlagAlwaysVisible, kCtrlFlagFixedPosition, kCtrlFlagBoxFromPosition};
    for (int i = 0; i < count; ++i) {
        const float x = below(side), z = below(side);
        occupants.push_back(NewOcc(x, z));
        occupants.back()->pos[1] = host.hills.At(x, z);
        tmpl.flags = kCtrlFlagReady | kinds[timing ? 0 : i % 6];
        tmpl.radius = below(90.0f);
        auto* c = mgr->AddControllerFromTemplate(occupants.back(), &tmpl, nullptr);
        c->SetFlag(kCtrlFlagActive, i % 7 != 0);
        controllers.push_back(c);
    }
    auto* tick = Msg(kCtrlMsgTick);
    std::uint32_t milliseconds = 0;
    const float dt = 40.0f;
    std::memcpy(&milliseconds, &dt, 4);
    tick->SetData3(milliseconds);
    if (timing) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < rounds; ++i) mgr->DoMessage(static_cast<cIGZMessage2*>(tick));
        const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
        std::printf("timing: %d controllers, %.3f ms a tick\n", count, took.count() / rounds);
    }
    int wrong = 0, seen = 0, hidden = 0, removed = 0;
    for (int round = 0; !timing && round < rounds; ++round) {
        for (Occ* o : occupants) {   // some move a little, some far
            if (below(3.0f) >= 1.0f) continue;
            const float reach = below(8.0f) < 1.0f ? side : 60.0f;
            for (int axis : {0, 2}) {
                o->pos[axis] = std::clamp(o->pos[axis] + below(reach) - reach / 2, 0.0f, side - 1.0f);
                o->lo[axis] = o->pos[axis] - 8;
                o->hi[axis] = o->pos[axis] + 8;
            }
        }
        host.view[0] = below(side); host.view[1] = host.view[0] + 400.0f;
        struct Expected { bool active, inView; TractRect rect; };
        std::vector<Expected> expected;
        const std::size_t goes = static_cast<std::size_t>(round) * 6 + 1;   // an active one whose life ends in this very tick
        controllers[goes]->SetFlag(kCtrlFlagActive, true);
        controllers[goes]->SetLifetime(0.01f);
        for (cSC4AutomataController* c : controllers) {
            Expected e{};
            if (c) {
                e.active = c->CheckFlag(kCtrlFlagActive);
                e.inView = e.active ? InViewAsOriginal(*c, host) : c->CheckFlag(kCtrlFlagInView);
                std::memcpy(&e.rect, c->TractRect(), 4);
                float lo[3], hi[3];
                c->GetBoundingBox(lo, hi);
                if (e.active) mgr->Grid().GetGridBounds(lo, hi, e.rect);
            }
            expected.push_back(e);
        }
        cSC4AutomataController* const gone = controllers[goes];
        controllers[goes] = nullptr;
        host.walks = 0;
        managerHost.server.sentVoid.clear();
        mgr->DoMessage(static_cast<cIGZMessage2*>(tick));
        CHECK(host.walks == 1 && !host.ground && managerHost.server.sentVoid == std::vector<void*>{gone});
        ++removed;
        std::size_t listed = 0;
        for (int z = 0; z < mgr->Grid().Height(); ++z)
            for (int x = 0; x < mgr->Grid().Width(); ++x) {
                for (cSC4AutomataController* c : mgr->Grid().Tract(x, z)) wrong += c == gone;
                listed += mgr->Grid().Tract(x, z).size();
            }
        for (std::size_t i = 0; i < controllers.size(); ++i) {
            cSC4AutomataController* c = controllers[i];
            if (!c) continue;
            wrong += c->CheckFlag(kCtrlFlagInView) != expected[i].inView || std::memcmp(c->TractRect(), &expected[i].rect, 4) != 0;
            (expected[i].inView ? seen : hidden) += 1;
            const TractRect& r = expected[i].rect;
            for (unsigned z = r.z0; z <= r.z1; ++z)
                for (unsigned x = r.x0; x <= r.x1; ++x, --listed) {
                    const auto& tract = mgr->Grid().Tract(static_cast<int>(x), static_cast<int>(z));
                    wrong += std::find(tract.begin(), tract.end(), c) == tract.end();
                }
        }
        CHECK(listed == 0);   // every controller in its own tracts and in no other
    }
    CHECK(timing || (wrong == 0 && removed == rounds && seen > 100 && hidden > 100));
    tick->Release();
    mgr->Shutdown();
    mgr->Release();
    for (Occ* o : occupants) o->Release();
}

// ---- the walk that skips what did not change, against the old one: a city with heights and lots in tables, as in the game
struct StoredCity final : WalkHost {
    int cells;
    std::vector<float> ground;
    std::vector<SC4CellRect> map;   // per cell the lot there; x1 < 0: none
    float camera[6] = {0, 900, 0, 0, 0.6f, 300}, seen[6] = {};   // the eye, the turn, the tilt, and half of the picture's side in metres
    std::uint64_t revision = NextRevision();
    int asked = 0;
    bool tells = true;   // false: a new view each time, so every controller is visited
    explicit StoredCity(int n) : cells(n), map(static_cast<std::size_t>(n * n), SC4CellRect{0, 0, -1, -1}) {
        side = static_cast<float>(n) * 16.0f;
        for (int i = 0; i < (n + 1) * (n + 1); ++i) ground.push_back(hills.At(static_cast<float>(i % (n + 1)) * 16, static_cast<float>(i / (n + 1)) * 16));
    }
    float& Height(int x, int z) { return ground[static_cast<std::size_t>(std::min(z, cells) * (cells + 1) + std::min(x, cells))]; }
    SC4CellRect& Lot(int x, int z) { return map[static_cast<std::size_t>(z * cells + x)]; }
    void Put(int x, int z, int w, int d, bool lot) {   // built (over whatever is there) or bulldozed
        const SC4CellRect r{x, z, std::min(x + w, cells) - 1, std::min(z + d, cells) - 1};
        for (int i = r.x0; i <= r.x1; ++i) for (int k = r.z0; k <= r.z1; ++k) Lot(i, k) = lot ? r : SC4CellRect{0, 0, -1, -1};
        PlaceRevisions().Cells(r.x0, r.z0, r.x1, r.z1);
    }
    void RegisterActiveController(void* c) override { auto* a = static_cast<Att*>(static_cast<cSC4AutomataController*>(c)); if (a->manager) a->manager->MoveController(a); }
    bool GetOccupantLot(cISC4Occupant* o, SC4CellRect& r, std::uint32_t&) override {
        float p[3];
        o->GetPosition(p);
        r = Lot(static_cast<int>(p[0] / 16), static_cast<int>(p[2] / 16));
        return r.x1 >= 0;
    }
    float TerrainHeight(float x, float z) override {
        const int cx = std::min(static_cast<int>(x / 16), cells - 1), cz = std::min(static_cast<int>(z / 16), cells - 1);
        const float fx = x / 16 - static_cast<float>(cx), fz = z / 16 - static_cast<float>(cz), a = Height(cx, cz), d = Height(cx + 1, cz + 1);
        const float b = fx <= fz ? Height(cx, cz + 1) : Height(cx + 1, cz);
        return a + (b - a) * std::max(fx, fz) + (d - b) * std::min(fx, fz);
    }
    bool IsPointInViewFrustum(const float* p) override {
        ++asked;
        const float x = p[0] - camera[0], y = p[1] - camera[1], z = p[2] - camera[2], c = std::cos(camera[3]), s = std::sin(camera[3]);
        return std::fabs(c * x - s * z) <= camera[5] && std::fabs(std::cos(camera[4]) * y - std::sin(camera[4]) * (z * c + x * s)) <= camera[5];
    }
    std::uint64_t ViewRevision() override {
        if (!tells) return NextRevision();
        if (std::memcmp(camera, seen, sizeof seen) != 0) { std::memcpy(seen, camera, sizeof seen); revision = NextRevision(); }
        return revision;
    }
};
void OldWalk(cSC4AutomataControllerManager* mgr) {   // UpdateControllers as it was: every active controller, in the manager's order
    auto* hour = Msg(kCtrlMsgHourPassed);
    Att::order.clear();
    mgr->DoMessage(static_cast<cIGZMessage2*>(hour));
    hour->Release();
    for (Att* c : Att::order) {
        if (!c->CheckFlag(kCtrlFlagActive)) continue;
        float lo[3], hi[3];
        c->GetGroundBox(lo, hi);
        mgr->Grid().MoveController(c, lo, hi);
        c->UpdateInView(lo, hi);
    }
}
struct Walks {   // two managers over one city: [0] skips, [1] is walked the old way
    StoredCity city;
    cSC4AutomataControllerManager* mgr[2];
    tAttractorTemplate kinds[4];
    std::vector<Occ*> occupants;   // null: a source at a place, or bulldozed
    std::vector<Att*> made[2];
    std::uint32_t seed;
    Walks(int cells, std::uint32_t s) : city(cells), seed(s) {
        SetAutomataControllerHost(&city);
        for (auto& m : mgr) { m = new cSC4AutomataControllerManager(); m->AddRef(); m->Init(); }
        for (auto& k : kinds) {
            k.classKey = k.controllerType = kControllerTypeAttractor;
            k.radius = 25.0f * static_cast<float>(&k - kinds);
            k.flags = kCtrlFlagReady | (&k == kinds + 3 ? kCtrlFlagFixedPosition : 0);
        }
    }
    ~Walks() {
        for (auto* m : mgr) { m->Shutdown(); m->Release(); }
        for (Occ* o : occupants) if (o) o->Release();
    }
    int Below(int n) { seed = seed * 1103515245u + 12345u; return static_cast<int>((seed >> 8) & 0xffffff) % n; }
    float Metres(float n) { return static_cast<float>(Below(1 << 20)) * n / static_cast<float>(1 << 20); }
    void Add() {
        const float at[3] = {Metres(city.side), 0, Metres(city.side)};
        const int kind = Below(4);
        if (Below(3)) city.Put(static_cast<int>(at[0] / 16), static_cast<int>(at[2] / 16), 1 + Below(4), 1 + Below(4), true);
        Occ* occupant = Below(10) ? NewOcc(at[0], at[2]) : nullptr;
        for (int i = 0; i < 2; ++i) {
            made[i].push_back(static_cast<Att*>(mgr[i]->AddControllerFromTemplate(occupant, &kinds[kind], at)));
            made[i].back()->id = static_cast<int>(occupants.size());
            made[i].back()->manager = mgr[i];
        }
        occupants.push_back(occupant);
    }
    void Change(int what) {
        const auto one = static_cast<std::size_t>(Below(static_cast<int>(occupants.size())));
        Occ* o = occupants[one];
        const int x = Below(city.cells), z = Below(city.cells);
        const float at[3] = {static_cast<float>(x) * 16, 5, static_cast<float>(z) * 16};
        if (!made[0][one] || (!o && (what == 5 || what == 6 || what == 7))) return;
        if (what == 0) city.camera[Below(2) * 2] += Metres(200) - 100;                         // scroll
        if (what == 1) city.camera[3] += 1.5707963f;                                           // turn
        if (what == 2) city.camera[5] = 100.0f * static_cast<float>(1 << Below(4));            // zoom
        if (what == 3) Add();                                                                  // build
        if (what == 4) city.Put(x, z, 1 + Below(4), 1 + Below(4), Below(2) != 0);              // only a lot comes or goes
        if (what == 5) o->hi[Below(2) * 2] += Metres(200);                                     // a larger box
        if (what == 6) for (int axis : {0, 2}) {                                               // moved
            const float by = std::clamp(o->pos[axis] + Metres(300) - 150, 0.0f, city.side - 1) - o->pos[axis];
            for (float* p : {o->pos, o->lo, o->hi}) p[axis] += by;
        }
        if (what == 8) kinds[Below(4)].radius = Metres(150);
        if (what > 15) {                                                                       // the ground at a corner of a source's box
            float box[2][3];
            made[0][one]->GetGroundBox(box[0], box[1]);
            const float* corner = box[Below(2)];
            const int vx = std::min(static_cast<int>(corner[0] / 16) + Below(2), city.cells), vz = std::min(static_cast<int>(corner[2] / 16) + Below(2), city.cells);
            city.Height(vx, vz) += Metres(3000) - 1500;
            PlaceRevisions().Vertex(vx, vz);
        }
        for (int i = 0; i < 2; ++i) {
            Att*& c = made[i][one];
            if (what == 7) { mgr[i]->RemoveControllers(o); c = nullptr; }                       // bulldozed
            if (what == 9) c->Activate(!c->CheckFlag(kCtrlFlagActive));                        // a source switched on or off
            if (what == 10) c->SetFlag(kCtrlFlagBoxFromPosition, !c->CheckFlag(kCtrlFlagBoxFromPosition));
            if (what == 11) c->SetFlag(kCtrlFlagAlwaysVisible, !c->CheckFlag(kCtrlFlagAlwaysVisible));
            if (what == 12) c->SetPosition(at);
            if (what == 13) mgr[i]->Grid().RemoveController(c);                                // its tracts cleared from elsewhere
            if (what == 14) mgr[i]->MoveControllers(o);
            if (what == 15) mgr[i]->HandleViewChanged();
        }
        if (what == 7) { o->Release(); occupants[one] = nullptr; }
    }
    bool Same() {   // the flags, the tracts and the order within each tract
        for (std::size_t i = 0; i < made[0].size(); ++i) {
            Att *a = made[0][i], *b = made[1][i];
            if (a && (a->Flags() != b->Flags() || a->tractListings != b->tractListings || std::memcmp(a->TractRect(), b->TractRect(), 4) != 0)) return false;
        }
        for (int t = 0, w = mgr[0]->Grid().Width(); t < w * w; ++t) {
            const auto &a = mgr[0]->Grid().Tract(t % w, t / w), &b = mgr[1]->Grid().Tract(t % w, t / w);
            if (!std::equal(a.begin(), a.end(), b.begin(), b.end(), [](auto* p, auto* q) { return static_cast<Att*>(p)->id == static_cast<Att*>(q)->id; })) return false;
        }
        return true;
    }
};
void TestWalkSkips() {
    long asked[2] = {0, 0}, quiets = 0;
    for (std::uint32_t seed = 1; seed <= 60; ++seed) {
        Walks w(64, seed * 7919);
        for (int i = 0; i < 80; ++i) w.Add();
        for (int round = 0, quiet = -1, last = -1; round < 60; ++round) {
            const int changes = w.Below(4);
            quiet = changes ? 0 : quiet + 1;
            for (int i = 0; i < changes; ++i) w.Change(last = w.Below(24));
            w.city.asked = 0;
            w.mgr[0]->UpdateControllers();
            asked[0] += w.city.asked;
            if (quiet > 1) { ++quiets; CHECK(w.city.asked == 0); }   // nothing changed twice (a new view is noted by the second walk): nobody is visited
            w.city.asked = 0;
            OldWalk(w.mgr[1]);
            asked[1] += w.city.asked;
            if (w.Same()) continue;
            std::printf("walks differ: seed %u, round %d, last change %d\n", seed, round, last);
            CHECK(false);
            break;
        }
    }
    CHECK(quiets > 50 && asked[0] > 10000 && asked[0] < asked[1]);
}
void TimeWalks() {   // one pass over 20,000 in a 512 city, with the machine's caches full of other things before each
    Walks w(512, 99);
    for (int i = 0; i < 20000; ++i) w.Add();
    std::vector<int> other(32 << 20);
    const struct { const char* name; int what, times; } cases[4] = {{"nothing changed", 0, 0}, {"10 lots", 4, 10}, {"100 moved", 6, 100}, {"scrolling", 0, 1}};
    for (const auto& c : cases) {
        double took[2] = {0, 0};
        for (int pass = 0; pass < 42; ++pass) {
            for (int i = 0; i < c.times; ++i) w.Change(c.what);
            for (int i : {0, 1}) {
                w.city.tells = i == 0;   // [1]: visits all
                for (std::size_t k = 0; k < other.size(); k += 16) other[k] += 1;
                const auto start = std::chrono::steady_clock::now();
                w.mgr[i]->UpdateControllers();
                if (pass > 1) took[i] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 40;
            }
        }
        std::printf("timing: 20000 controllers, %s: old walk %.3f ms, now %.3f ms\n", c.name, took[1], took[0]);
    }
}
}  // namespace

// The lot question against the walk it was (every controller of every occupant), with controllers added, removed in every way,
// expired and re-templated, lots moving, and the city closing, at random.
void TestLotLook() {
    CtrlHost ctrl;
    SetAutomataControllerHost(&ctrl);
    MgrHost host;
    SetControllerManagerHost(&host);
    auto* mgr = new cSC4AutomataControllerManager();
    mgr->AddRef();
    // an empty save read before Init: every "post city init" from then on matches the controllers to the scripts again
    PortMemoryOStream empty;
    CHECK(mgr->Write(empty));
    PortMemoryIStream is(empty.bytes().data(), empty.bytes().size());
    CHECK(mgr->Read(is) && mgr->Init());
    const char* names[4] = {"a", "b", "c", "own"};
    tControllerTemplate* templates[4];
    for (int i = 0; i < 4; ++i) templates[i] = NewTemplate(names[i]);
    templates[3]->flags = 0x40;   // may stand twice on a lot
    GroupTemplate group;
    group.templates = {templates[0], templates[2]};
    host.script.byId[7] = &group;
    std::vector<Occ*> occupants;
    for (int i = 0; i < 10; ++i) occupants.push_back(NewOcc(16.0f + 40.0f * i, 100.0f));
    static const char lots[3] = {};
    std::mt19937 random(20270102);
    int refused = 0, made = 0;
    bool same = true;
    for (int step = 0; step < 20000; ++step) {
        Occ* o = occupants[random() % occupants.size()];
        const int which = static_cast<int>(random() % 4);
        const std::uint32_t what = random() % 32;
        const auto* list = mgr->ControllersOf(o);
        if (what < 4) {
            const std::uint32_t lot = random() % 4;
            host.lots[o] = lot < 3 ? &lots[lot] : nullptr;
        } else if (what == 4) {
            mgr->RemoveControllers(o);
        } else if (what == 5) {
            mgr->RemoveController(o, cRZString(names[which]));
        } else if (what == 6 && list && !list->empty()) {
            mgr->RemoveController(list->front());
        } else if (what == 7) {
            mgr->RemoveControllersFromOccupantGroup(7u, o);
        } else if (what == 8 && list && !list->empty()) {
            static_cast<Ctl*>(list->back())->expired = true;
            mgr->DoAnimationTick(0, 16.0f);
        } else if (what == 9) {   // the scripts changed: a name now means another template, or none
            host.script.templates.clear();
            for (int i = 0; i < 4; ++i)
                if (random() % 5) host.script.templates[names[i]] = templates[random() % 6 ? i : random() % 4];
            auto* post = Msg(kCtrlMsgPostCityInit);
            mgr->DoMessage(static_cast<cIGZMessage2*>(post));
            post->Release();
        } else if (what == 10 && random() % 8 == 0) {   // the city closes and another opens
            CHECK(mgr->Shutdown() && mgr->Init());
        } else {
            cISC4Occupant* occupant = random() % 16 ? o : nullptr;
            tControllerTemplate* tmpl = templates[which];
            const void* lot = occupant && (tmpl->flags & 0x40) == 0 ? host.lots[occupant] : nullptr;
            bool taken = false;
            if (lot) {
                for (Occ* other : occupants) {
                    const auto* theirs = mgr->ControllersOf(other);
                    if (!theirs) continue;
                    for (cSC4AutomataController* controller : *theirs) {
                        if (controller->GetTemplate() == tmpl && host.lots[other] == lot) taken = true;
                    }
                }
            }
            const bool added = mgr->AddControllerFromTemplate(occupant, tmpl, nullptr) != nullptr;
            same = same && added == !taken;
            refused += taken;
            made += added;
        }
    }
    CHECK(same && refused > 500 && made > 500);
    CHECK(mgr->Shutdown());
    mgr->Release();
    for (Occ* o : occupants) o->Release();
    for (tControllerTemplate* t : templates) delete t;
}

int main() {
    if (std::getenv("SC4_TIMING")) {   // no checks: the walk's cost in a big city
        MgrHost host;
        SetControllerManagerHost(&host);
        TestWalk(host, 20000, 8192.0f, 200, true);
        TimeWalks();
        return 0;
    }
    CtrlHost ctrl;
    SetAutomataControllerHost(&ctrl);

    // ---- NormalizeControllerTime
    {
        ControllerTime t; t.time = -1.0f; t.days = 0;
        NormalizeControllerTime(t);
        CHECK(t.time == 23.0f && t.days == 6);
        t.time = 49.0f; t.days = 5; NormalizeControllerTime(t);
        CHECK(t.time == 1.0f && t.days == 0);    // 5 + 2 = 7 -> 0
        t.time = 3.0f; t.days = -8; NormalizeControllerTime(t);
        CHECK(t.days == 6);                      // -8 mod 7
        t.time = std::nanf(""); NormalizeControllerTime(t);
        CHECK(t.time == 0.0f);
    }

    // ---- grid
    cSC4ControllerGrid grid;
    CHECK(grid.Init() && grid.Width() == 8 && grid.Height() == 8 && grid.Shift() == 3 && grid.CellCount() == 64);
    auto* c1 = new Ctl(); c1->AddRef();
    auto* occ1 = NewOcc(100, 100);
    c1->SetOccupant(occ1);
    tControllerTemplate* templateA = NewTemplate("a");
    c1->SetTemplate(templateA);
    float lo[3], hi[3];
    c1->GetBoundingBox(lo, hi);     // occupant box +-8 + radius 20: 72..128
    grid.AddController(c1);
    std::uint8_t* rect = c1->TractRect();
    CHECK(rect[0] == 0 && rect[1] == 0 && rect[2] == 1 && rect[3] == 1);   // 72/128 = 0, 128/128 = 1
    CHECK(grid.Tract(0, 0).size() == 1 && grid.Tract(1, 1).size() == 1 && grid.Tract(2, 2).empty());
    grid.AddController(c1);
    CHECK(grid.Tract(0, 0).size() == 1);   // already listed
    occ1->pos[0] = 400; occ1->pos[2] = 400; for (int i = 0; i < 3; i += 2) { occ1->lo[i] = 392; occ1->hi[i] = 408; }
    grid.MoveController(c1);
    CHECK(grid.Tract(0, 0).empty() && grid.Tract(1, 1).empty() && grid.Tract(3, 3).size() == 1 && grid.Tract(2, 2).size() == 1 && rect[0] == 2 && rect[2] == 3);
    CHECK(&grid.GetTractByWorldPos(400.0f, 400.0f) == &grid.Tract(3, 3));
    CHECK(&grid.GetTractByWorldPos(-5.0f, 5000.0f) == &grid.Tract(0, 7));   // clamped
    grid.RemoveController(c1);
    CHECK(grid.Tract(3, 3).empty() && rect[0] == 0 && rect[3] == 0);
    {   // GetGridBounds(position, radius): quirk, depth is clamped with the width
        const float p[3] = {1000.0f, 0, 10.0f};
        TractRect r;
        grid.GetGridBounds(p, 50.0f, r);
        CHECK(r.x0 == 7 && r.x1 == 7 && r.z0 == 0 && r.z1 == 0);
        const float neg[3] = {10.0f, 0, 10.0f};
        grid.GetGridBounds(neg, 50.0f, r);
        CHECK(r.x0 == 0 && r.z0 == 0 && r.x1 == 0);
    }
    c1->Release();   // refcount 1 -> final release
    for (const bool addTwice : {false, true}) {   // RemoveController against the plain search of every tract, after a random mix
        cSC4ControllerGrid mixed;
        mixed.Init();
        std::uint32_t seed = 12345;
        const auto below = [&seed](std::uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % n; };
        const auto place = [&](Occ* o) {
            const float x = static_cast<float>(below(1024)), z = static_cast<float>(below(1024)), half = static_cast<float>(4 + below(150));
            o->pos[0] = x; o->pos[2] = z;
            o->lo[0] = std::max(0.0f, x - half); o->lo[2] = std::max(0.0f, z - half);
            o->hi[0] = x + half; o->hi[2] = z + half;
        };
        std::vector<Occ*> occupants;
        std::vector<Ctl*> controllers;
        std::vector<bool> in(24, false);
        for (int i = 0; i < 24; ++i) {
            occupants.push_back(NewOcc(100, 100));
            controllers.push_back(new Ctl());
            controllers.back()->AddRef();
            controllers.back()->SetOccupant(occupants.back());
            controllers.back()->SetTemplate(templateA);
        }
        int wrong = 0, removals = 0;
        for (int step = 0; step < 4000; ++step) {
            const std::uint32_t i = below(24), what = below(4);
            if (what == 0 && in[i]) {
                std::vector<std::list<cSC4AutomataController*>> expected;
                for (int z = 0; z < 8; ++z)
                    for (int x = 0; x < 8; ++x) {
                        expected.push_back(mixed.Tract(x, z));
                        expected.back().remove(controllers[i]);
                    }
                mixed.RemoveController(controllers[i]);
                for (int z = 0; z < 8; ++z)
                    for (int x = 0; x < 8; ++x) wrong += mixed.Tract(x, z) != expected[static_cast<std::size_t>(z * 8 + x)];
                in[i] = false;
                ++removals;
                continue;
            }
            place(occupants[i]);
            if (!in[i] || (addTwice && what == 1)) mixed.AddController(controllers[i]);
            else mixed.MoveController(controllers[i]);
            in[i] = true;
            if (addTwice && what == 2) std::memset(controllers[i]->TractRect(), 0, 4);   // as cSC4AutomataController::Init leaves it
        }
        CHECK(wrong == 0 && removals > 400);
        for (Ctl* c : controllers) c->Release();
        for (Occ* o : occupants) o->Release();
    }

    // ---- queue info
    {
        tControllerQInfo q;
        auto* occ = NewOcc(64, 64);
        ctrl.hasLot = true; ctrl.lot = {1, 1, 2, 2};    // box 16..48
        ctrl.facing = 1;                                // facing 1 -> side 2 (east edge)
        q.InitQueuePoint(occ);
        CHECK(q.valid && q.point[0] == 49.0f && q.point[2] == 32.0f && q.direction[2] == 1.0f && q.direction[0] == 0.0f);
        q.valid = false;
        ctrl.facing = 3;                                // side 0 (west edge)
        q.InitQueuePoint(occ);
        CHECK(q.valid && q.point[0] == 15.0f && q.point[2] == 32.0f && q.direction[2] == -1.0f);
        q.valid = false; ctrl.facing = 2;               // side 3: south edge
        q.InitQueuePoint(occ);
        CHECK(q.point[0] == 32.0f && q.point[2] == 49.0f && q.direction[0] == -1.0f);
        q.valid = false; ctrl.facing = 0;               // facing 0 -> side 1: north edge
        q.InitQueuePoint(occ);
        CHECK(q.point[0] == 32.0f && q.point[2] == 15.0f && q.direction[0] == 1.0f);
        // no road next to the edge: tries the four sides then gives up
        q.valid = false; ctrl.network = false; ctrl.networkQueries.clear();
        q.InitQueuePoint(occ);
        CHECK(!q.valid && ctrl.networkQueries.size() == 4);
        ctrl.network = true;
        // valid queue points are kept
        q.valid = true; ctrl.networkQueries.clear();
        q.InitQueuePoint(occ);
        CHECK(ctrl.networkQueries.empty());
        // no lot: random side and the occupant box
        ctrl.hasLot = false; ctrl.rnd = 2; q.valid = false;
        q.InitQueuePoint(occ);   // box 56..72 -> east edge 73
        CHECK(q.valid && q.point[0] == 73.0f && q.point[2] == 64.0f);
        // queue: leaders
        Automaton a, b, c;
        q.AddToQueue(&a); q.AddToQueue(&b); q.AddToQueue(&c); q.AddToQueue(&b);
        CHECK(q.queue.size() == 3 && a.leader == nullptr && b.leader == &a && c.leader == &b && b.refs == 2 && b.Holdings() == 1);
        q.RemoveFromQueue(&b);
        CHECK(q.queue.size() == 2 && c.leader == &a && b.refs == 1 && b.Holdings() == 0);
        q.RemoveFromQueue(&a);
        CHECK(c.leader == nullptr);
        q.RemoveFromQueue(&a);   // not queued: nothing
        q.Clear();
        CHECK(q.queue.empty() && c.refs == 1 && b.refs == 1);
        occ->Release();
    }

    // ---- manager
    MgrHost host;
    SetControllerManagerHost(&host);
    auto* mgr = new cSC4AutomataControllerManager();
    mgr->AddRef();
    CHECK(mgr->GetGZCLSID() == 0xca14ca03 && !mgr->Initialized() && mgr->Enabled());
    CHECK(mgr->Init() && mgr->Initialized() && mgr->Init());
    CHECK(host.server.added.size() == 12 && host.tickAdds == 1 && host.cheats.size() == 1 && host.cheats[0] == "Controllers" && host.cheatListenerAdds == 1);
    CHECK(host.clock.refs == 2 && host.script.refs == 2 && mgr->Grid().CellCount() == 64);

    tControllerTemplate* shop = NewTemplate("Shop");
    tControllerTemplate* park = NewTemplate("Park");
    tControllerTemplate* lure = NewTemplate("Lure", kControllerTypeAttractor);
    host.script.templates = {{"Shop", shop}, {"Park", park}, {"Lure", lure}};
    auto* b1 = NewOcc(200, 200);
    auto* b2 = NewOcc(210, 210);
    int lotA = 0, lotB = 0, lotC = 0;
    host.lots[b1] = &lotA;
    host.lots[b2] = &lotA;   // same lot as b1

    cSC4AutomataController* s1 = mgr->AddControllerFromTemplate(b1, shop, nullptr);
    CHECK(s1 && s1->GetTemplate() == shop && s1->GetOccupant() == b1 && mgr->OccupantEntryCount() == 1 && b1->AddRef() == 4);   // test + controller + map key
    b1->Release();
    CHECK(mgr->GetController(b1, shop) == s1 && mgr->GetController(b1, park) == nullptr && mgr->GetController(b1, cRZString("Shop")) == s1);
    CHECK(mgr->AddControllerFromTemplate(b2, shop, nullptr) == nullptr);   // same lot already has this template
    host.lotAsks = 0;
    cSC4AutomataController* p2 = mgr->AddControllerFromTemplate(b2, park, nullptr);
    CHECK(p2 && mgr->OccupantEntryCount() == 2 && host.lotAsks == 1);   // b1 has no Park: its lot is not asked for
    host.lots[b2] = &lotB;
    cSC4AutomataController* s2 = mgr->AddControllerFromTemplate(b2, shop, nullptr);
    CHECK(s2 && s2 != s1);
    // controllers without occupant live under key 0 at an explicit position
    const float spot[3] = {500, 0, 500};
    cSC4AutomataController* free1 = mgr->AddControllerFromTemplateName(nullptr, cRZString("Park"), spot);
    CHECK(free1 && free1->GetOccupant() == nullptr);
    float got[3];
    free1->GetPosition(got);
    CHECK(got[0] == 500 && got[2] == 500 && mgr->OccupantEntryCount() == 3);
    CHECK(mgr->AddControllerFromTemplateName(nullptr, cRZString("Missing"), spot) == nullptr);
    // uniqueness radius
    park->uniqueRadius = 300.0f;
    const float nearSpot[3] = {520, 0, 520};
    CHECK(mgr->AddControllerFromTemplate(nullptr, park, nearSpot) == nullptr);
    park->uniqueRadius = 0.0f;
    CHECK(mgr->GetController(cS3DVector3{500, 0, 500}, cRZString("Park"), 5.0f) == free1);
    CHECK(mgr->GetController(cS3DVector3{500, 0, 500}, cRZString("Shop"), 5.0f) == nullptr);

    // ---- relevant controllers / attraction
    auto* shopper = NewOcc(300, 300);
    auto* shopOcc = NewOcc(310, 310);
    auto* att = new tAttractorTemplate();
    att->name.AssignFromCString("Mall"); att->classKey = kControllerTypeAttractor; att->controllerType = kControllerTypeAttractor;
    att->radius = 100.0f; att->groups = {5}; att->flags = kCtrlFlagReady | kCtrlFlagInView;
    att->strengthCurve.SetResponseCurveData(std::vector<SC4Point>{{0.0f, 1.0f}, {100.0f, 1.0f}});
    att->curve.SetResponseCurveData(std::vector<SC4Point>{{0.0f, 1.0f}, {24.0f, 1.0f}});
    host.script.templates["Mall"] = att;
    shopper->AddOccupantGroup(5);
    cSC4AutomataController* mall = mgr->AddControllerFromTemplate(shopOcc, att, nullptr);
    CHECK(mall != nullptr && mall->IsActive());
    std::list<cSC4AutomataController*> found;
    CHECK(mgr->GetRelevantControllersByWorldPos(305.0f, 305.0f, kControllerTypeAttractor, found) && found.size() == 1 && found.front() == mall);
    mgr->ReleaseControllerList(found);
    CHECK(found.empty());
    cS3DVector3 pull;
    float dist = -1, strength = -1;
    ControllerTime t0; t0.time = 12.0f; t0.days = 0;
    cSC4AutomataController* best = mgr->GetCompositeAttractionEffect(shopper, pull, dist, strength);
    CHECK(best == mall && strength > 0 && dist >= 0 && pull.x > 0 && pull.z > 0 && std::fabs(pull.x - pull.z) < 1e-4f);
    shopper->AddOccupantGroup(77);   // (groups only matter for the filter)
    mgr->SetEnabled(false);
    CHECK(mgr->GetCompositeAttractionEffect(shopper, pull, dist, strength) == nullptr);
    found.clear();
    CHECK(!mgr->GetRelevantControllersByWorldPos(305.0f, 305.0f, kControllerTypeAttractor, found));
    mgr->SetEnabled(true);
    struct NetView final : INetworkOccupantView { void GetWorldPosition(float* p) override { p[0] = 305; p[1] = 0; p[2] = 305; } } net;
    CHECK(mgr->GetCompositeAttractionCommotion(&net) > 0.0f && mgr->GetCompositeAttractionCommotion(nullptr) == 0.0f);

    // ---- queue infos
    tControllerQInfo* qi = mgr->GetControllerQInfo(b1, true);
    CHECK(qi && mgr->GetControllerQInfo(b1, false) == qi && mgr->QueueEntryCount() == 1 && qi->valid);
    CHECK(mgr->GetControllerQInfo(b2, false) == nullptr);
    {   // queue reset message needs an IGZUnknown and data1
        Unk u;
        auto* m = Msg(kCtrlMsgQueueReset);
        m->SetIGZUnknown(&u);
        CHECK(mgr->DoMessage(static_cast<cIGZMessage2*>(m)) && qi->valid);   // no data1: ignored
        m->SetData1(1);
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(!qi->valid);
        m->Release();
    }

    // ---- move, view changes, source data
    CHECK(mgr->MoveControllers(b1) && mgr->MoveController(s1) && mgr->MoveController(nullptr));
    static_cast<Ctl*>(s1)->viewChanges = 0;
    for (std::uint32_t id : {kCtrlMsgCameraMoved, kCtrlMsgScrollEnd}) {
        auto* m = Msg(id);
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        m->Release();
    }
    CHECK(static_cast<Ctl*>(s1)->viewChanges == 2);
    {
        auto* m = Msg(kCtrlMsgCameraChanged);
        host.view[0] = 10.0f;   // 100 m^2 < granularity of zoom 0
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(static_cast<Ctl*>(s1)->viewChanges == 2);
        host.view[0] = 1000.0f;
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(static_cast<Ctl*>(s1)->viewChanges == 3);
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));   // same place now: below the granularity
        CHECK(static_cast<Ctl*>(s1)->viewChanges == 3);
        auto* start = Msg(kCtrlMsgScrollStart);
        mgr->DoMessage(static_cast<cIGZMessage2*>(start));
        host.view[0] = 9000.0f;
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));   // scrolling: ignored
        CHECK(static_cast<Ctl*>(s1)->viewChanges == 3);
        start->Release(); m->Release();
        auto* end = Msg(kCtrlMsgScrollEnd);
        mgr->DoMessage(static_cast<cIGZMessage2*>(end));
        end->Release();
    }
    for (std::uint32_t id : {kCtrlMsgSourceDataChanged, kCtrlMsgEffectTriggers}) {
        auto* m = Msg(id);
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        m->Release();
    }
    CHECK(static_cast<Ctl*>(s1)->sourceChanges == 1 && static_cast<Ctl*>(s1)->effectChecks == 2);   // Init checked once

    // ---- ticks
    {
        host.clock.hour = 8; host.clock.minute = 30;
        auto* m = Msg(kCtrlMsgTick);
        m->SetData2(7); m->SetData3(40);
        static_cast<Ctl*>(s1)->ticks = 0;
        CHECK(mgr->DoMessage(static_cast<cIGZMessage2*>(m)));
        CHECK(mgr->GetControllerTime().time == 8.5f && static_cast<Ctl*>(s1)->ticks == 1);
        // expired and ready: removed with a message
        static_cast<Ctl*>(s2)->expired = true;
        host.server.sent.clear();
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(mgr->GetController(b2, shop) == nullptr && host.server.sent.size() == 1 && host.server.sent[0] == kMessageControllerRemoved);
        // layers off: no ticking, but the clock still moves
        host.layers = false;
        const int ticksBefore = static_cast<Ctl*>(s1)->ticks;
        host.clock.hour = 9;
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(static_cast<Ctl*>(s1)->ticks == ticksBefore && mgr->GetControllerTime().time == 9.5f);
        host.layers = true;
        // hour passed
        auto* h = Msg(kCtrlMsgHourPassed);
        static_cast<Ctl*>(s1)->timeChecks = 0;
        mgr->DoMessage(static_cast<cIGZMessage2*>(h));
        CHECK(mgr->GetControllerTime().time == 10.5f && static_cast<Ctl*>(s1)->timeChecks == 1);
        h->Release(); m->Release();
    }

    // ---- a removed automaton: only what has it is asked; without a link, or in no list and no queue, nothing is walked
    {
        Automaton queued, spawned, both, stranger, unheld, left, dropped, listed, waiting;
        Ctl* shopCtl = static_cast<Ctl*>(s1);
        Ctl* parkCtl = static_cast<Ctl*>(free1);
        tControllerQInfo* line = mgr->GetControllerQInfo(b1, true);
        ctrl.queue = line;
        ctrl.linked = {&queued, &spawned, &both, &unheld, &left, &dropped, &listed, &waiting};
        auto* gone = Msg(kCtrlMsgAutomatonRemoved);
        gone->SetData2(3);
        const auto remove = [&](Automaton& a) {   // how often the two controllers were asked
            const int shopBefore = shopCtl->removals, parkBefore = parkCtl->removals;
            gone->SetVoid1(&a);
            mgr->DoMessage(static_cast<cIGZMessage2*>(gone));
            return std::make_pair(shopCtl->removals - shopBefore, parkCtl->removals - parkBefore);
        };
        const std::pair<int, int> none{0, 0}, all{1, 1};
        CHECK(remove(stranger) == none && ctrl.linksAsked == 0);
        CHECK(remove(unheld) == none);
        // a generator's: that one controller alone is asked
        shopCtl->Spawned(&spawned);
        const std::uint32_t count = shopCtl->AutomataCount();
        CHECK(spawned.Holder() == shopCtl && remove(spawned) == std::make_pair(1, 0));
        CHECK(shopCtl->AutomataCount() == count - 1 && spawned.refs == 1 && spawned.Holdings() == 0);
        // in a queue, and in a queue and a list: the walk
        line->AddToQueue(&queued);
        CHECK(queued.Holdings() == 1 && queued.Holder() == nullptr && remove(queued) == all && line->queue.empty() && queued.refs == 1);
        shopCtl->Spawned(&both);
        line->AddToQueue(&both);
        CHECK(both.Holdings() == 2 && both.Holder() == nullptr && remove(both) == all);
        CHECK(line->queue.empty() && both.refs == 1 && both.Holdings() == 0 && shopCtl->AutomataCount() == count - 1);
        // its controller went first: nothing has it
        cSC4AutomataController* brief = mgr->AddControllerFromTemplateName(nullptr, cRZString("Park"), spot);
        static_cast<Ctl*>(brief)->Spawned(&left);
        CHECK(mgr->RemoveController(brief) && left.Holdings() == 0 && left.refs == 1 && remove(left) == none);
        // a list of a controller the manager does not have (a read drops some): the walk, which does not reach it
        auto* lost = new Ctl();
        lost->AddRef();
        lost->Spawned(&dropped);
        CHECK(dropped.Holder() == lost && remove(dropped) == all && lost->removals == 0 && dropped.Holdings() == 1);
        lost->Release();   // destroyed without a Shutdown: it forgets them
        CHECK(dropped.Holdings() == 0 && dropped.Holder() == nullptr && remove(dropped) == none);
        // read from a save: a controller's list, and a queue
        Saved list(&listed), wait(&waiting);
        ctrl.saved = {{&listed, &list}, {&waiting, &wait}};
        auto* writer = new Ctl();
        writer->AddRef();
        writer->Spawned(&listed);
        cSC4AutomataController* loaded = mgr->AddControllerFromTemplateName(nullptr, cRZString("Park"), spot);
        SaveAndRead(list, [&](cISC4DBSegmentOStream& os) {
            CHECK(writer->Write(os));
            writer->Release();   // gone before the reading: only the one that reads it holds it
        }, [&](cISC4DBSegmentIStream& is) { CHECK(loaded->Read(is)); });
        CHECK(listed.Holdings() == 1 && listed.Holder() == loaded && remove(listed) == none && loaded->Automata().empty());
        CHECK(static_cast<Ctl*>(loaded)->removals == 1 && listed.Holdings() == 0);
        CHECK(mgr->RemoveController(loaded));
        auto* other = new cSC4AutomataControllerManager();
        other->AddRef();
        SaveAndRead(wait, [&](cISC4DBSegmentOStream& os) {
            os.SetUint16(1);   // the manager's stream version
            SC4WriteGZSerializable(os, static_cast<const cIGZSerializable*>(nullptr));   // no clock
            os.SetFloat32(0); os.SetSint16(0); os.SetFloat32(0); os.SetSint16(0);
            os.SetUint32(0);                       // no controllers
            os.SetUint32(1);                       // one queue, of no occupant, with one automaton
            SC4WriteGZSerializable(os, static_cast<const cIGZSerializable*>(nullptr));
            os.SetUint32(1);
            SC4WriteGZSerializable(os, static_cast<const cIGZSerializable*>(&wait));
            os << cS3DVector3{0, 0, 0} << cS3DVector3{1, 0, 0} << false;
        }, [&](cISC4DBSegmentIStream& is) { CHECK(other->Read(is)); });
        CHECK(waiting.Holdings() == 1 && waiting.Holder() == nullptr && other->GetControllerQInfo(nullptr, false)->queue.size() == 1);
        other->ClearControllerQInfo();
        CHECK(waiting.Holdings() == 0);
        delete other;
        gone->Release();
        ctrl.queue = nullptr;
        ctrl.saved.clear();
    }

    // ---- occupant messages and groups
    GroupTemplate fruit, everyone;
    fruit.templates = {shop};
    everyone.templates = {park};
    everyone.matching = b1;
    host.script.byId[9] = &fruit;
    host.script.byName["Everyone"] = &everyone;
    host.script.groups = {&everyone};
    auto* b3 = NewOcc(600, 600);
    host.lots[b3] = &lotC;
    {
        auto* m = Msg(kCtrlMsgOccupantGroupAdded);
        m->SetVoid1(b3);
        m->SetData4(9);
        host.random = 0.5; fruit.chance = 0.1f;
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(mgr->GetController(b3, shop) == nullptr);   // chance too low
        fruit.chance = 0.9f;
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));
        CHECK(mgr->GetController(b3, shop) != nullptr);
        m->SetData4(404);
        mgr->DoMessage(static_cast<cIGZMessage2*>(m));    // unknown group: nothing
        m->Release();
    }
    CHECK(mgr->AddControllersFromOccupantGroup(9, b3, nullptr) && !mgr->AddControllersFromOccupantGroup(10, b3, nullptr));
    CHECK(mgr->AddControllersFromOccupantGroup(cRZString("Everyone"), b3, nullptr) && mgr->GetController(b3, park) != nullptr);
    CHECK(mgr->RemoveControllersFromOccupantGroup(cRZString("Everyone"), b3) && mgr->GetController(b3, park) == nullptr && mgr->GetController(b3, shop) != nullptr);
    CHECK(!mgr->RemoveControllersFromOccupantGroup(cRZString("Nope"), b3));
    CHECK(mgr->RemoveControllersFromOccupantGroup(9u, b3) && mgr->ControllersOf(b3) == nullptr);   // last one: the entry goes
    CHECK(mgr->AddControllers(b1));   // b1 matches "everyone"
    CHECK(mgr->GetController(b1, park) != nullptr);
    {
        auto* removedMsg = Msg(kCtrlMsgOccupantRemoved);
        removedMsg->SetVoid1(b1);
        mgr->DoMessage(static_cast<cIGZMessage2*>(removedMsg));
        CHECK(mgr->ControllersOf(b1) == nullptr);
        auto* inserted = Msg(kCtrlMsgOccupantInserted);
        inserted->SetVoid1(b1);
        mgr->DoMessage(static_cast<cIGZMessage2*>(inserted));
        CHECK(mgr->GetController(b1, park) != nullptr);
        removedMsg->Release(); inserted->Release();
    }
    CHECK(!mgr->RemoveController(b1, cRZString("Park")) && mgr->ControllersOf(b1) == nullptr);   // always false (kept)
    CHECK(!mgr->RemoveController(static_cast<cSC4AutomataController*>(nullptr)));
    {
        cSC4AutomataController* extra = mgr->AddControllerFromTemplate(b3, shop, nullptr);
        CHECK(extra && mgr->RemoveController(extra) && mgr->ControllersOf(b3)->empty());
    }
    // queue info disappears together with the last controller
    CHECK(mgr->GetControllerQInfo(b2, true) != nullptr && mgr->RemoveControllers(b2) && mgr->GetControllerQInfo(b2, false) == nullptr);

    // ---- cheat code
    {
        cRZString on("controllers on"), off("controllers off"), junk("other off");
        cGZMessage msg;
        msg.type = kMessageCheatCode; msg.param1 = kAutomataCheatControllers;
        msg.param2 = reinterpret_cast<std::uint64_t>(static_cast<cIGZString*>(&off));
        CHECK(mgr->DoMessage(msg) && !mgr->Enabled());
        msg.param2 = reinterpret_cast<std::uint64_t>(static_cast<cIGZString*>(&on));
        CHECK(mgr->DoMessage(msg) && mgr->Enabled());
        msg.param1 = 5;
        CHECK(!mgr->DoMessage(msg));
        (void)junk;
    }

    // ---- post city init: controllers are matched to the script templates again
    {
        auto* post = Msg(kCtrlMsgPostCityInit);
        mgr->DoMessage(static_cast<cIGZMessage2*>(post));   // not pending: nothing happens
        PortMemoryOStream os;
        CHECK(mgr->Write(os));
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        auto* other = new cSC4AutomataControllerManager();
        other->AddRef();
        CHECK(other->Read(is));   // plain streams carry no objects: the entries read back are keyed by null
        mgr->DoMessage(static_cast<cIGZMessage2*>(post));
        post->Release();
        other->SetEnabled(true);
        delete other;
    }

    // ---- shutdown / release
    CHECK(mgr->Shutdown() && !mgr->Initialized() && mgr->OccupantEntryCount() == 0 && mgr->QueueEntryCount() == 0 && mgr->Grid().CellCount() == 0);
    CHECK(host.clock.refs == 1 && host.script.refs == 1 && host.server.removed.size() == 12 && host.tickRemoves == 1);
    CHECK(host.cheats.back() == "-" && host.cheatListenerRemoves == 1);
    void* iface = nullptr;
    CHECK(mgr->QueryInterface(kGZIID_cISC4AutomataControllerManager, &iface) && iface == static_cast<cISC4AutomataControllerManager*>(mgr));
    CHECK(mgr->QueryInterface(kGZIID_cIGZMessageTarget2, &iface) && iface == static_cast<cIGZMessageTarget2*>(mgr));
    CHECK(mgr->QueryInterface(1, &iface) && iface == static_cast<cIGZSerializable*>(mgr));
    CHECK(!mgr->QueryInterface(0x1234, &iface));
    CHECK(mgr->Release() == 3 && mgr->Release() == 2 && mgr->Release() == 1);
    mgr->Release();   // final release
    TestWalk(host, 300, 1024.0f, 30, false);
    TestWalkSkips();
    TestLotLook();
    for (Occ* o : {b1, b2, b3, shopper, shopOcc, occ1}) o->Release();
    for (tControllerTemplate* t : {templateA, shop, park, lure, static_cast<tControllerTemplate*>(att)}) delete t;   // the controllers only point at them
    std::printf(failures ? "FAILED\n" : "sc4_automatacontrollermanager OK\n");
    return failures ? 1 : 0;
}
