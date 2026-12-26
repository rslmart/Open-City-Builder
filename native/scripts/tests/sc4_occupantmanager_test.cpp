#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>

#include <random>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rz/PortMemoryStreams.h"
#include "sc4/CellKey.h"
#include "sc4/DBSegment.h"
#include "sc4/OccupantManager.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {
class Box : public cSC4Occupant {
public:
    Box(float x0, float z0, float x1, float z1, std::uint32_t type) : x0_(x0), z0_(z0), x1_(x1), z1_(z1) { type_ = type; }
    void GetBoundingBox(float* lo, float* hi) override {
        lo[0] = x0_; lo[1] = 0; lo[2] = z0_;
        hi[0] = x1_; hi[1] = 10; hi[2] = z1_;
    }
    void Move(float dx) { x0_ += dx; x1_ += dx; }
    void SetKind(std::uint32_t type) { type_ = type; }
    float x0_, z0_, x1_, z1_;
};
// A filter by type that counts its questions, with or without leave to be asked after the box.
class CountingFilter : public cSC4OccupantFilter {
public:
    explicit CountingFilter(bool afterBox) : afterBox_(afterBox) {}
    bool IsOccupantIncluded(cISC4Occupant* occupant) override { ++asked; return (occupant->GetType() & 1) == 0; }
    bool AskAfterBox() const override { return afterBox_; }
    int asked = 0;

private:
    bool afterBox_;
};
bool CountCb(cISC4Occupant*, void* ctx) { ++*static_cast<int*>(ctx); return true; }
int gViews = 0;   // the views alive
struct View final : cOccupantCompanion {   // as the port's views of an occupant
    explicit View(cISC4Occupant* occupant) : of(occupant) { ++gViews; }
    ~View() override { --gViews; }
    cISC4Occupant* of;
};
struct OtherView final : cOccupantCompanion {};
}  // namespace

int main() {
    auto* m = new cSC4OccupantManager();
    m->AddRef();
    CHECK(m->SetCitySize(1024, 1024));
    CHECK(m->Init());
    CHECK(!m->SetCitySize(2048, 2048));
    int cx, cz;
    {   // every conversion against the Windows build's answers (sc4_occupantmanager_windows.inc)
        struct Case { int fn; std::uint32_t a, b, outA, outB; };
        static const Case kCases[] = {
#include "sc4_occupantmanager_windows.inc"
        };
        int mismatches = 0;
        for (const Case& c : kCases) {
            std::int32_t ia, ib, oa = 0, ob = 0;
            float fa, fb, ga = 0.0f, gb = 0.0f;
            std::memcpy(&ia, &c.a, 4); std::memcpy(&ib, &c.b, 4);
            std::memcpy(&fa, &c.a, 4); std::memcpy(&fb, &c.b, 4);
            switch (c.fn) {
                case 0: m->WorldCellToOccupantManagerCell(ia, ib, oa, ob); break;
                case 1: m->OccupantManagerCellToWorldCell(ia, ib, oa, ob); break;
                case 2: m->WorldCellToStandardCityCell(ia, ib, oa, ob); break;
                case 3: m->StandardCityCellToWorldCell(ia, ib, oa, ob); break;
                case 4: m->WorldCellToPosition(ia, ib, ga, gb); break;
                case 5: m->OccupantManagerCellToPosition(ia, ib, ga, gb); break;
                case 6: m->StandardCityCellToPosition(ia, ib, ga, gb); break;
                case 7: m->PositionToWorldCell(fa, fb, oa, ob); break;
                case 8: m->PositionToOccupantManagerCell(fa, fb, oa, ob); break;
                case 9: m->PositionToStandardCityCell(fa, fb, oa, ob); break;
            }
            std::uint32_t ra, rb;
            if (c.fn >= 4 && c.fn <= 6) { std::memcpy(&ra, &ga, 4); std::memcpy(&rb, &gb, 4); }
            else { std::memcpy(&ra, &oa, 4); std::memcpy(&rb, &ob, 4); }
            if (ra != c.outA || rb != c.outB) {
                if (++mismatches <= 8)
                    std::printf("fn %d in %08x %08x: port %08x %08x, Windows %08x %08x\n", c.fn, c.a, c.b, ra, rb, c.outA, c.outB);
            }
        }
        CHECK(mismatches == 0);
    }
    m->PositionToWorldCell(0, 0, cx, cz);
    CHECK(cx == 64 && cz == 64);
    m->PositionToStandardCityCell(33.0f, 16.0f, cx, cz);
    CHECK(cx == 2 && cz == 1);
    m->PositionToStandardCityCell(-1.0f, 15.9f, cx, cz);
    CHECK(cx == -1 && cz == 0);

    auto* a = new Box(10, 10, 14, 14, 7);      // one cell
    auto* b = new Box(10, 10, 140, 20, 8);     // spans several cells
    a->AddRef(); b->AddRef();
    CHECK(m->InsertOccupant(a, 0) && m->InsertOccupant(b, 0));
    CHECK(!m->InsertOccupant(a, 0));
    CHECK(a->IsFlagSet(1) && a->IsInitialized());
    CHECK(!m->IsCellEmpty(64, 64) && m->IsCellEmpty(0, 0));
    {   // per-cell lists
        auto* list = m->GetOccupantList(64, 64, false);
        CHECK(list && !list->empty());
        CHECK(m->GetOccupantListNoClip(64, 64, false) == list);
        CHECK(m->GetOccupantList(-5, -5, false) == m->GetOccupantListNoClip(0, 0, false));        // clamped into the grid
        CHECK(m->GetOccupantList(500, 500, false) == m->GetOccupantListNoClip(191, 191, false));
        CHECK(m->GetOccupantListNoClip(150, 150, false) == nullptr);
        auto* created = m->GetOccupantListNoClip(150, 150, true);
        CHECK(created && created->empty() && m->GetOccupantListNoClip(150, 150, false) == created);
        int lx = -1, lz = -1;
        CHECK(m->GetOccupantList(a, lx, lz) == list && lx == 64 && lz == 64);                   // the cell the occupant was filed under
    }

    float lo[3] = {0, -1e9f, 0}, hi[3] = {1000, 1e9f, 1000};
    OccupantList all;
    CHECK(m->GetOccupantsByBBox(all, lo, hi, std::uint32_t{0}, 100) && all.size() == 2);   // b counted once
    m->ReleaseOccupantList(all);
    OccupantList typed;
    CHECK(m->GetOccupantsByBBox(typed, lo, hi, std::uint32_t{8}, 100) && typed.size() == 1 && typed.front() == b);
    m->ReleaseOccupantList(typed);

    {   // a filter is asked once per occupant however many cells the occupant covers; one that names its type is asked only about
        // the occupants of that type, and gives the same answer
        struct Counting final : cSC4OccupantFilter {
            std::uint32_t only = 0, required = 0;
            int asked = 0;
            bool IsOccupantIncluded(cISC4Occupant* o) override { ++asked; return only == 0 || o->GetType() == only; }
            std::uint32_t RequiredOccupantType() const override { return required; }
        } any, eight, seven;
        any.AddRef(); eight.AddRef(); seven.AddRef();
        OccupantList found;
        CHECK(m->GetOccupantsByBBox(found, lo, hi, &any, 100) && found.size() == 2 && any.asked == 2);
        CHECK(found.front() == a && found.back() == b);                                    // in the order of insertion
        m->ReleaseOccupantList(found);
        eight.only = 8;
        CHECK(m->GetOccupantsByBBox(found, lo, hi, &eight, 100) && found.size() == 1 && found.front() == b && eight.asked == 2);
        m->ReleaseOccupantList(found);
        seven.only = seven.required = 7;
        CHECK(m->GetOccupantsByBBox(found, lo, hi, &seven, 100) && found.size() == 1 && found.front() == a && seven.asked == 1);
        m->ReleaseOccupantList(found);
        const int cellA[2] = {0, 0}, cellB[2] = {100, 100};
        CHECK(m->GetOccupantsByOccupantManagerCells(found, cellA, cellB, std::uint32_t{8}, 100) && found.size() == 1 && found.front() == b);
        m->ReleaseOccupantList(found);
        int count = 0;
        CHECK(m->IterateOccupants(&CountCb, &count, nullptr, nullptr, std::uint32_t{8}) && count == 1);
    }

    cISC4Occupant* hit = nullptr;
    CHECK(m->GetFirstOccupantByPosition(hit, 12.0f, 12.0f, static_cast<cISC4OccupantFilter*>(nullptr)) && (hit == a || hit == b));
    hit->Release();
    CHECK(!m->GetFirstOccupantByPosition(hit, 500.0f, 500.0f, static_cast<cISC4OccupantFilter*>(nullptr)));

    {   // the box before a filter that allows it: the same list in the same order, fewer questions; flora keeps the filter first
        auto* manager = new cSC4OccupantManager();
        manager->AddRef();
        CHECK(manager->SetCitySize(1024, 1024) && manager->Init());
        std::vector<Box*> boxes;
        for (int i = 0; i < 160; ++i) {   // small ones, and every fifth across several 64 m cells
            const float x = static_cast<float>(i * 37 % 250), z = static_cast<float>(i * 91 % 250), side = i % 5 == 0 ? 90.0f : 6.0f;
            boxes.push_back(new Box(x, z, x + side, z + side, i % 10 == 0 ? 0x74758926u : 10u + static_cast<std::uint32_t>(i % 4)));
            boxes.back()->AddRef();
            CHECK(manager->InsertOccupant(boxes.back(), 0));
        }
        CountingFilter before(false), after(true);
        before.AddRef(); after.AddRef();
        int listed = 0, wrong = 0;
        for (int x = 0; x < 20; ++x) {
            for (int z = 0; z < 20; ++z) {
                for (int span = 0; span < 7; span += 3) {
                    for (std::uint32_t limit : {3u, 0xffffffffu}) {
                        const int corner[2] = {x, z}, far[2] = {x + span, z + span};
                        OccupantList expected, found;
                        manager->GetOccupantsByStandardCityCells(expected, corner, far, &before, limit);
                        manager->GetOccupantsByStandardCityCells(found, corner, far, &after, limit);
                        wrong += found != expected;
                        listed += static_cast<int>(found.size());
                        manager->ReleaseOccupantList(expected);
                        manager->ReleaseOccupantList(found);
                    }
                }
            }
        }
        CHECK(wrong == 0 && listed > 1000 && after.asked < before.asked);
        Box* tree = boxes[0];   // flora at 0,0 .. 90,90: asked although the query's cell lies elsewhere in its 64 m cell
        for (std::size_t i = 1; i < boxes.size(); ++i) manager->RemoveOccupant(boxes[i], false, 0);
        const int corner[2] = {7, 7};
        OccupantList none;
        after.asked = 0;
        manager->GetOccupantsByStandardCityCells(none, corner, corner, &after, 0xffffffffu);
        CHECK(none.empty() && after.asked == 1 && tree->IsFlagSet(1));
        manager->Release();
        for (Box* box : boxes) box->Release();
    }

    int n = 0;
    CHECK(m->IterateOccupantsByBBox(&CountCb, &n, lo, hi, static_cast<cISC4OccupantFilter*>(nullptr)) && n == 2);

    int found[2];
    CHECK(m->FindOccupant(b, false, &found[0], &found[1]));

    // move b away from the origin cells
    b->Move(600);
    CHECK(m->MoveOccupant(b, false));
    OccupantList near;
    float lo2[3] = {0, -1e9f, 0}, hi2[3] = {64, 1e9f, 64};
    CHECK(m->GetOccupantsByBBox(near, lo2, hi2, static_cast<cISC4OccupantFilter*>(nullptr), 100) && near.size() == 1 && near.front() == a);
    m->ReleaseOccupantList(near);

    CHECK(m->RemoveOccupant(a, false, 0) && !a->IsFlagSet(1));
    CHECK(m->IsCellEmpty(64, 64));
    CHECK(m->RemoveOccupants(8, true, 0));
    CHECK(!b->IsFlagSet(1) && !b->IsInitialized());
    {   // close crash (2026-12-21): a save flagged vehicles as in the manager (flag 1) that its grid did not list. The grid
        // holds no reference for such an occupant, so removing it must not give one back (the original's RemoveOccupant
        // releases unconditionally; here that freed the object the serializer still held, exit 139 at close).
        auto* unlisted = new Box(10, 10, 14, 14, 7);
        unlisted->AddRef();                                   // the test's
        unlisted->AddRef();                                   // the serializer's, in the game
        const std::uint16_t box[4] = {64, 64, 64, 64};
        unlisted->SetOccupantManagerBBox(box);                // as Read leaves a loaded occupant
        unlisted->SetFlag(1);
        CHECK(!m->RemoveOccupant(unlisted, false, 0) && !unlisted->IsFlagSet(1));
        CHECK(unlisted->AddRef() == 3);                       // both references still held
        unlisted->Release();
        unlisted->Release();
        unlisted->Release();
        // an occupant no cell takes (a box off the grid) is not inserted, so it is never flagged without a cell listing it
        auto* off = new Box(8710, 8710, 8720, 8720, 7);       // cell 200 of a 192-cell grid
        off->AddRef();
        const bool inserted = m->InsertOccupant(off, 0);
        CHECK(!inserted && !off->IsFlagSet(1));
        if (inserted) m->RemoveOccupant(off, false, 0);
        CHECK(off->AddRef() == 2);
        off->Release();
        off->Release();
        // a grid of the original's size moves an occupant over its edge as the original does: the entry made in the last cell stays
        // behind (its box says 193), and the way back takes no reference
        auto* edge = new Box(10, 10, 14, 14, 7);
        edge->AddRef();                                       // the one the entry left behind gives back at shutdown
        CHECK(m->InsertOccupant(edge, 0));
        edge->Move(8250);                                     // cell 193
        CHECK(m->MoveOccupant(edge, false) && !m->IsCellEmpty(191, 64));
        edge->Move(-8250);
        CHECK(m->MoveOccupant(edge, false) && !m->IsCellEmpty(64, 64) && !m->IsCellEmpty(191, 64));
        CHECK(edge->AddRef() == 3);
        edge->Release();
        CHECK(m->RemoveOccupant(edge, false, 0));
    }
    int cells[16][2], count = 0;
    CHECK(m->GetBoundingCells(100, 100, cells, count) == 8 && count == 8);
    CHECK(m->GetBoundingCells(0, 0, cells, count) == 3);

    {   // the duplicate-removing set
        cSC4OccupantManager::InternalOccupantHashSet set;
        set.bucketCount = 17;
        set.table = {reinterpret_cast<void*>(std::uintptr_t{5}), reinterpret_cast<void*>(std::uintptr_t{22}),
                     reinterpret_cast<void*>(std::uintptr_t{39})};                              // 5, 22, 39 all hash to bucket 5
        CHECK(set.RehashVectorToHashTable() && set.table.size() == 0x11 && set.nodes.size() == 3);
        auto* head = static_cast<cSC4OccupantManager::InternalOccupantHashSet::HashNode*>(set.table[5]);
        CHECK(head && head->key == 39 && head->next->key == 22 && head->next->next->key == 5 && !head->next->next->next);
        set.entryCount = 7;
        CHECK(set.RehashHashTable() && set.bucketCount == 35 && set.table.size() == 35 && set.entryCount == 0);
        int total = 0;
        for (void* bucket : set.table)
            for (auto* node = static_cast<cSC4OccupantManager::InternalOccupantHashSet::HashNode*>(bucket); node; node = node->next) {
                ++total;
                CHECK(set.table[node->key % 35] != nullptr);
            }
        CHECK(total == 3 && set.table[5] != nullptr && set.table[22] != nullptr && set.table[4] != nullptr);   // 5%35, 22%35, 39%35
    }
    {   // its insert answers as std::unordered_set does: a null, scattered and evenly spaced pointers, each met several times,
        // through every growth
        std::mt19937_64 random(7);
        for (const bool clustered : {false, true}) {
            cSC4OccupantManager::InternalOccupantHashSet set;
            CHECK(set.table.capacity() == 0 && set.previous.capacity() == 0);   // nothing allocated before the first entry
            std::unordered_set<cISC4Occupant*> expected;
            std::vector<std::uintptr_t> keys = {0};
            int wrong = 0;
            for (int i = 0; i < 100000; ++i) {
                if (i % 3 == 0) keys.push_back(clustered ? 0x600000000000u + keys.size() * 0x230 : random() & 0x7ffffffffff0u);
                auto* key = reinterpret_cast<cISC4Occupant*>(i % 3 == 0 ? keys.back() : keys[random() % keys.size()]);
                if (set.insert(key) != expected.insert(key).second) ++wrong;
            }
            CHECK(wrong == 0 && set.nodes.size() == expected.size() && set.bucketCount > 10000);
        }
    }
    {   // a callback that queries again: the outer walk still meets each wide occupant once, in the same order
        auto* city = new cSC4OccupantManager();
        city->AddRef();
        CHECK(city->SetCitySize(1024, 1024) && city->Init());
        std::vector<cISC4Occupant*> inserted;
        for (int i = 0; i < 40; ++i) {   // more than the 17 keys at which the set becomes a hash table
            auto* wide = new Box(float(10 + i), 10, float(300 + i), 200, 9);
            CHECK(city->InsertOccupant(wide, 0));
            inserted.push_back(wide);
        }
        struct Walk { cSC4OccupantManager* city; std::vector<cISC4Occupant*> met; std::size_t inner = 0; } walk{city, {}, 0};
        const auto again = [](cISC4Occupant* o, void* ctx) {
            auto* w = static_cast<Walk*>(ctx);
            w->met.push_back(o);
            OccupantList list;
            w->city->GetOccupantsByOccupantManagerCells(list, nullptr, nullptr, std::uint32_t{0}, 0xffffffffu);
            w->inner += list.size();
            w->city->ReleaseOccupantList(list);
            return true;
        };
        CHECK(city->IterateOccupants(again, &walk, nullptr, nullptr, std::uint32_t{0}));
        OccupantList listed;
        CHECK(city->GetOccupantsByOccupantManagerCells(listed, nullptr, nullptr, std::uint32_t{0}, 0xffffffffu));
        CHECK(walk.inner == 1600 && walk.met.size() == 40 && std::equal(walk.met.begin(), walk.met.end(), listed.begin(), listed.end()));
        CHECK(std::is_permutation(walk.met.begin(), walk.met.end(), inserted.begin(), inserted.end()));
        city->ReleaseOccupantList(listed);
        CHECK(city->RemoveOccupants(9, true, 0));
        city->Release();
    }
    {   // issue #24: the original's grid is its largest city (64 cells) between 64-cell margins (0xc0, Windows 0x004a18e0); a 512
        // city (128 cells) keeps the layout: 256. A box reaching 8192 m on the south edge is filed once in cells 191 and 192.
        auto* big = new cSC4OccupantManager();
        big->AddRef();
        CHECK(big->SetCitySize(8192, 8192) && big->Init());
        int side = 0, sideZ = 0;
        big->GetWorldCellCount(side, sideZ);
        CHECK(side == 256 && sideZ == 256);
        const auto entries = [&](int x, int z, cISC4Occupant* o) {
            int k = 0;
            if (auto* list = big->GetOccupantListNoClip(x, z, false))
                for (const auto& entry : *list) k += entry.Occupant() == o;
            return k;
        };
        auto* edge = new Box(100, 8150, 110, 8200, 7);
        edge->AddRef();
        CHECK(big->InsertOccupant(edge, 0));
        std::uint16_t box[4] = {};
        CHECK(edge->GetOccupantManagerBBox(box) && box[1] == 191 && box[3] == 192);
        CHECK(entries(65, 191, edge) == 1 && entries(65, 192, edge) == 1);
        CHECK(big->RemoveOccupant(edge, false, 0) && entries(65, 191, edge) == 0 && entries(65, 192, edge) == 0);
        edge->Release();
        big->Release();
        int retail = 0;
        m->GetWorldCellCount(retail, sideZ);
        CHECK(retail == 192);                                  // every retail size keeps the original's grid
    }
    {   // a 512 city saved by 0.1.0 - 0.1.4: a 192-cell grid that lists the edge occupant twice in cell 191 (its box says 191..192);
        // loading files it again by its box, so it is released once
        struct SaveStream final : cISC4DBSegmentIStream {
            explicit SaveStream(const std::vector<unsigned char>& bytes) : in(bytes.data(), bytes.size()) {}
            PortMemoryIStream in;
            std::vector<cIGZSerializable*> objects;
            std::size_t next = 0;
            bool QueryInterface(std::uint32_t iid, void** out) override {
                if (iid != kGZIID_cISC4DBSegmentIStream) return false;
                *out = this;
                return true;
            }
            std::uint32_t AddRef() override { return 1; }
            std::uint32_t Release() override { return 1; }
            bool Skip(std::uint32_t n) override { return in.Skip(n); }
            bool GetSint8(std::int8_t& v) override { return in.GetSint8(v); }
            bool GetUint8(std::uint8_t& v) override { return in.GetUint8(v); }
            bool GetSint16(std::int16_t& v) override { return in.GetSint16(v); }
            bool GetUint16(std::uint16_t& v) override { return in.GetUint16(v); }
            bool GetSint32(std::int32_t& v) override { return in.GetSint32(v); }
            bool GetUint32(std::uint32_t& v) override { return in.GetUint32(v); }
            bool GetSint64(std::int64_t& v) override { return in.GetSint64(v); }
            bool GetUint64(std::uint64_t& v) override { return in.GetUint64(v); }
            bool GetFloat32(float& v) override { return in.GetFloat32(v); }
            bool GetFloat64(double& v) override { return in.GetFloat64(v); }
            bool GetRZCharStr(char* b, std::uint32_t n) override { return in.GetRZCharStr(b, n); }
            bool GetGZStr(cIGZString& v) override { return in.GetGZStr(v); }
            bool GetGZSerializable(cIGZSerializable& o) override { return in.GetGZSerializable(o); }
            bool GetVoid(void* d, std::uint32_t n) override { return in.GetVoid(d, n); }
            bool GetError() const override { return in.GetError(); }
            void SetUserData(cIGZVariant*) override {}
            cIGZVariant* GetUserData() override { return nullptr; }
            bool Open(cISC4DBSegment*, const cGZPersistResourceKey&) override { return true; }
            bool Close() override { return true; }
            bool IsOpen() override { return true; }
            cIGZPersistDBSerialRecord* GetRecord() override { return nullptr; }
            cISC4DBSegment* GetSegment() override { return nullptr; }
            bool ReadGZSerializable(cIGZSerializable** out, bool) override {   // the next reference, with the reader's reference
                *out = next < objects.size() ? objects[next++] : nullptr;
                if (*out) (*out)->AddRef();
                return *out != nullptr;
            }
            bool ReadResKey(cGZPersistResourceKey&) override { return false; }
            bool ReadVariant(cIGZVariant&) override { return false; }
        };
        auto* saved = new Box(100, 8150, 110, 8200, 7);
        saved->AddRef();                                           // ours
        const std::uint16_t old[4] = {65, 191, 65, 192};
        saved->SetOccupantManagerBBox(old);
        PortMemoryOStream out;
        out.SetUint16(1);
        out.SetFloat32(8192); out.SetFloat32(8192);
        out.SetSint32(128); out.SetSint32(128); out.SetSint32(512); out.SetSint32(512);
        out.SetUint32(192);
        for (int x = 0; x < 192; ++x) {
            out.SetUint32(192);
            for (int z = 0; z < 192; ++z) out.SetUint32(x == 65 && z == 191 ? 2u : 0u);
        }
        SaveStream stream(out.bytes());
        stream.objects = {saved, saved};
        auto* loaded = new cSC4OccupantManager();
        loaded->AddRef();
        CHECK(loaded->Read(stream) && stream.next == 2);
        CHECK(loaded->Init());
        int side = 0, sideZ = 0;
        loaded->GetWorldCellCount(side, sideZ);
        const auto entries = [&](int x, int z) {
            int k = 0;
            if (auto* list = loaded->GetOccupantListNoClip(x, z, false))
                for (const auto& entry : *list) k += entry.Occupant() == saved;
            return k;
        };
        CHECK(side == 256 && entries(65, 191) == 1 && entries(65, 192) == 1);
        CHECK(loaded->GetOccupantListNoClip(65, 191, false)->front().type == 7);   // known once the city is set up
        saved->SetFlag(1);                                         // in the manager (what the occupant's own record restores)
        CHECK(loaded->RemoveOccupants(static_cast<cISC4OccupantFilter*>(nullptr), true, 0));
        CHECK(entries(65, 191) == 0 && entries(65, 192) == 0);
        CHECK(saved->AddRef() == 2);                               // the manager's one reference went once: ours is left
        saved->Release();
        saved->Release();
        loaded->Release();

        // as in a real load: the occupant manager is one of the file's objects, and an occupant of a class read after it has no
        // box yet when the grid is read (its own record sets the box and the flag later, before Init). A 2 x 2 cell occupant
        // listed in its four cells of the old grid is filed in all four of the new one, held once; a move into one of its cells
        // and the shutdown leave it nowhere and release that one reference.
        auto* wide = new Box(5000, 5000, 5100, 5100, 7);           // cells 142..143 (x and z) of the grid
        wide->AddRef();                                            // ours
        PortMemoryOStream out2;
        out2.SetUint16(1);
        out2.SetFloat32(8192); out2.SetFloat32(8192);
        out2.SetSint32(128); out2.SetSint32(128); out2.SetSint32(512); out2.SetSint32(512);
        out2.SetUint32(192);
        for (int x = 0; x < 192; ++x) {
            out2.SetUint32(192);
            for (int z = 0; z < 192; ++z) out2.SetUint32((x == 142 || x == 143) && (z == 142 || z == 143) ? 1u : 0u);
        }
        SaveStream stream2(out2.bytes());
        stream2.objects = {wide, wide, wide, wide};
        auto* later = new cSC4OccupantManager();
        later->AddRef();
        CHECK(later->Read(stream2) && stream2.next == 4);
        const std::uint16_t box2[4] = {142, 142, 143, 143};
        wide->SetOccupantManagerBBox(box2);                        // the occupant's own record, read after the manager's
        wide->SetFlag(1);
        CHECK(later->Init());
        const auto at = [&](int x, int z) {
            int k = 0;
            if (auto* list = later->GetOccupantListNoClip(x, z, false))
                for (const auto& entry : *list) k += entry.Occupant() == wide;
            return k;
        };
        CHECK(at(142, 142) == 1 && at(142, 143) == 1 && at(143, 142) == 1 && at(143, 143) == 1);
        CHECK(wide->AddRef() == 3);                                // ours, the manager's one, this check's
        wide->Release();
        wide->x0_ = 5070; wide->z0_ = 5070;                        // shrinks to cell 143,143
        wide->x1_ = 5080; wide->z1_ = 5080;
        CHECK(later->MoveOccupant(wide, false));
        CHECK(at(142, 142) == 0 && at(143, 143) == 1);
        CHECK(later->RemoveOccupants(static_cast<cISC4OccupantFilter*>(nullptr), true, 0));
        CHECK(at(143, 143) == 0 && wide->AddRef() == 2);           // the manager's reference went: ours and this check's
        wide->Release();
        wide->Release();
        later->Release();

        // a large city that 0.1.5 - 0.1.8 saved again: a grid of the right side, but the lists may not agree with the boxes. `lists`
        // is in the order of the file; every occupant's own record (box, flag) comes after the manager's.
        struct Listed { int x, z; std::vector<Box*> occupants; };
        using Records = std::vector<std::pair<Box*, std::vector<std::uint16_t>>>;
        const auto load = [](int cells, const std::vector<Listed>& lists, const Records& records) {
            PortMemoryOStream file;
            file.SetUint16(1);
            file.SetFloat32(float(cells) * 64.0f); file.SetFloat32(float(cells) * 64.0f);
            file.SetSint32(cells); file.SetSint32(cells); file.SetSint32(cells * 4); file.SetSint32(cells * 4);
            file.SetUint32(static_cast<std::uint32_t>(cells + 128));
            for (int x = 0; x < cells + 128; ++x) {
                file.SetUint32(static_cast<std::uint32_t>(cells + 128));
                for (int z = 0; z < cells + 128; ++z) {
                    std::uint32_t count = 0;
                    for (const Listed& l : lists) if (l.x == x && l.z == z) count = static_cast<std::uint32_t>(l.occupants.size());
                    file.SetUint32(count);
                }
            }
            SaveStream in(file.bytes());
            for (const Listed& l : lists) in.objects.insert(in.objects.end(), l.occupants.begin(), l.occupants.end());
            auto* manager = new cSC4OccupantManager();
            manager->AddRef();
            CHECK(manager->Read(in) && in.next == in.objects.size());
            for (const auto& [o, box] : records) { o->SetOccupantManagerBBox(box.data()); o->SetFlag(1); }
            CHECK(manager->Init());
            return manager;
        };
        const auto refs = [](Box* o) { const std::uint32_t n = o->AddRef() - 1; o->Release(); return n; };
        const auto to143 = [](Box* o) { o->x0_ = o->z0_ = 5070; o->x1_ = o->z1_ = 5080; };   // cell 143,143
        for (const int cells : {128, 256}) {   // 512 and 1024: a helicopter waiting off the map (cell 207 or 335), listed in the
            // city's last cell and the one before it, flies in and is removed. Its own record was read before the manager's. A
            // building listed there with it is found where its box is, and follows a move.
            const int last = cells + 63;
            const std::uint16_t off = static_cast<std::uint16_t>(cells + 79);
            constexpr std::uint32_t kBuilding = 0x278128a0;
            auto* heli = new Box(9200, 9200, 9210, 9210, 7);
            auto* house = new Box(5000, 5000, 5080, 5010, kBuilding);
            heli->AddRef(); heli->AddRef();                        // ours, the serializer's
            house->AddRef(); house->AddRef();
            const std::uint16_t waiting[4] = {off, off, off, off};
            heli->SetOccupantManagerBBox(waiting);
            auto* city = load(cells, {{last - 1, last, {heli}}, {last, last, {heli, house}}},
                              {{heli, {off, off, off, off}}, {house, {142, 142, 143, 142}}});
            CHECK(city->IsCellEmpty(last - 1, last) && city->IsCellEmpty(last, last) && !city->IsCellEmpty(off, off));
            CHECK(refs(heli) == 3 && refs(house) == 3);
            const auto houseAt = [&](int x, int z) {
                cISC4Occupant* found = nullptr;
                city->GetFirstOccupantByStandardCityCell(found, x, z, kBuilding);
                if (found) found->Release();
                return found == house;
            };
            CHECK(houseAt(312, 312) && houseAt(316, 312));         // the building lists of cells 142 and 143
            to143(house);
            CHECK(city->MoveOccupant(house, false) && !houseAt(312, 312) && !houseAt(316, 312) && houseAt(317, 317));
            to143(heli);
            CHECK(city->MoveOccupant(heli, false) && city->RemoveOccupant(heli, false, 0));
            CHECK(refs(heli) == 2 && refs(house) == 3);
            CHECK(city->RemoveOccupants(static_cast<cISC4OccupantFilter*>(nullptr), true, 0));
            CHECK(refs(heli) == 2 && refs(house) == 2);            // not released again through the cells of the save
            city->Release();
            for (Box* o : {heli, house}) {
                while (refs(o) > 1) o->Release();
                o->Release();
            }
        }
        {   // a vehicle flagged as in the manager that no cell lists: a move that keeps its cell files it in both cells of the new box
            // and takes the grid's reference once
            auto* car = new Box(5000, 5000, 5010, 5010, 7);
            car->AddRef(); car->AddRef();                          // ours, the serializer's
            auto* city = load(128, {}, {{car, {142, 142, 142, 142}}});
            CHECK(refs(car) == 2);
            car->x1_ = 5080;                                       // cells 142..143
            CHECK(city->MoveOccupant(car, false) && !city->IsCellEmpty(142, 142) && !city->IsCellEmpty(143, 142) && refs(car) == 3);
            car->x1_ = 5010;
            CHECK(city->MoveOccupant(car, false) && !city->IsCellEmpty(142, 142) && city->IsCellEmpty(143, 142) && refs(car) == 3);
            CHECK(city->RemoveOccupant(car, false, 0) && refs(car) == 2);
            city->Release();
            while (refs(car) > 1) car->Release();
            car->Release();
        }
        {   // lists that agree with the boxes stay as saved: filing them again would put `two` before `one` in cell 143,142
            auto* one = new Box(5070, 5000, 5080, 5010, 7);
            auto* two = new Box(5000, 5000, 5080, 5010, 7);
            one->AddRef(); two->AddRef();
            auto* city = load(128, {{142, 142, {two}}, {143, 142, {one, two}}}, {{one, {143, 142, 143, 142}}, {two, {142, 142, 143, 142}}});
            const auto* list = city->GetOccupantListNoClip(143, 142, false);
            CHECK(list && list->size() == 2 && list->front().Occupant() == one);
            CHECK(refs(one) == 2 && refs(two) == 2);
            city->Release();
            CHECK(refs(one) == 1 && refs(two) == 1);
            one->Release(); two->Release();
        }

        // "Which building is here?" against the plain search (a filter that is not the manager's own walks the whole cell), after a
        // random mix of inserts, moves and removals in a grid that came from a save: this size's, then one filed again (192).
        for (const int columns : {256, 192}) {
            std::uint32_t seed = 4711;
            const auto below = [&seed](std::uint32_t n) { seed = seed * 1103515245u + 12345u; return (seed >> 16) % n; };
            constexpr std::uint32_t kBuilding = 0x278128a0;
            std::vector<Box*> boxes;
            const auto place = [&](Box* o) {                       // cells 142..146
                o->x0_ = 5000.0f + static_cast<float>(below(200)); o->x1_ = o->x0_ + static_cast<float>(1 + below(90));
                o->z0_ = 5000.0f + static_cast<float>(below(200)); o->z1_ = o->z0_ + static_cast<float>(1 + below(90));
            };
            PortMemoryOStream grid;
            grid.SetUint16(1);
            grid.SetFloat32(8192); grid.SetFloat32(8192);
            grid.SetSint32(128); grid.SetSint32(128); grid.SetSint32(512); grid.SetSint32(512);
            grid.SetUint32(static_cast<std::uint32_t>(columns));
            for (int x = 0; x < columns; ++x) {
                grid.SetUint32(static_cast<std::uint32_t>(columns));
                for (int z = 0; z < columns; ++z) grid.SetUint32(x == 143 && z == 143 ? 20u : 0u);
            }
            SaveStream gridStream(grid.bytes());
            for (int i = 0; i < 80; ++i) {
                boxes.push_back(new Box(5060, 5060, 5070, 5070, 7));
                boxes.back()->AddRef();
                if (i < 20) gridStream.objects.push_back(boxes.back());
            }
            auto* mixed = new cSC4OccupantManager();
            mixed->AddRef();
            CHECK(mixed->Read(gridStream));
            const std::uint16_t saved143[4] = {143, 143, 143, 143};
            for (std::size_t i = 0; i < boxes.size(); ++i) {       // the occupants' own records come after the manager's
                if (i % 2 == 0) boxes[i]->SetKind(kBuilding);
                if (i < 20) { boxes[i]->SetOccupantManagerBBox(saved143); boxes[i]->SetFlag(1); }
            }
            CHECK(mixed->Init());
            cSC4OccupantTypeFilter plain;
            plain.AddRef();
            plain.SetType(kBuilding);
            int wrong = 0, hits = 0, longest = 0;
            for (int step = 0; step < 6000; ++step) {
                Box* o = boxes[below(80)];
                const std::uint32_t what = below(400);
                if (what == 0) mixed->RemoveOccupants(static_cast<int>(below(2) ? kBuilding : 7u), false, 0);
                else if (!o->IsFlagSet(1)) { place(o); mixed->InsertOccupant(o, 0); }
                else if (what < 120) mixed->RemoveOccupant(o, false, 0);
                else { place(o); mixed->MoveOccupant(o, false); }
                const int x = 312 + static_cast<int>(below(18)), z = 312 + static_cast<int>(below(18));
                cISC4Occupant *one = nullptr, *other = nullptr;
                wrong += mixed->GetFirstOccupantByStandardCityCell(one, x, z, kBuilding) != mixed->GetFirstOccupantByStandardCityCell(other, x, z, &plain) || one != other;
                if (one) { ++hits; one->Release(); }
                if (other) other->Release();
                const int corner[2] = {x, z}, far[2] = {x + static_cast<int>(below(8)), z + static_cast<int>(below(8))};
                OccupantList found, expected;
                mixed->GetOccupantsByStandardCityCells(found, corner, far, kBuilding, 0xffffffffu);
                mixed->GetOccupantsByStandardCityCells(expected, corner, far, &plain, 0xffffffffu);
                wrong += found != expected;
                longest = std::max(longest, static_cast<int>(found.size()));
                mixed->ReleaseOccupantList(found);
                mixed->ReleaseOccupantList(expected);
            }
            CHECK(wrong == 0 && hits > 1000 && longest > 8);
            mixed->Release();
            for (Box* o : boxes) o->Release();
        }
        {   // a 512 city's record with many occupants, each listed in two cells: the cells list them in the order of the record,
            // and each is held once, with the box read before the grid (every second one) or after it
            constexpr int kMany = 3000, kPerCell = 50;
            std::vector<Box*> many;
            PortMemoryOStream record;
            record.SetUint16(1);
            record.SetFloat32(8192); record.SetFloat32(8192);
            record.SetSint32(128); record.SetSint32(128); record.SetSint32(512); record.SetSint32(512);
            record.SetUint32(256);
            for (int x = 0; x < 256; ++x) {
                record.SetUint32(256);
                for (int z = 0; z < 256; ++z) record.SetUint32((x == 70 || x == 71) && z >= 70 && z < 70 + kMany / kPerCell ? kPerCell : 0u);
            }
            for (int i = 0; i < kMany; ++i) {
                many.push_back(new Box(400, 400, 500, 410, 7));
                many.back()->AddRef();
                const std::uint16_t z = std::uint16_t(70 + i / kPerCell), cells[4] = {70, z, 71, z};
                if (i % 2 == 0) many.back()->SetOccupantManagerBBox(cells);
            }
            SaveStream manyStream(record.bytes());
            for (int column = 0; column < 2; ++column) manyStream.objects.insert(manyStream.objects.end(), many.begin(), many.end());
            auto* city = new cSC4OccupantManager();
            city->AddRef();
            CHECK(city->Read(manyStream) && manyStream.next == std::size_t(2 * kMany));
            int misplaced = 0, wrongRefs = 0;
            for (int i = 0; i < kMany; ++i) {
                for (int x = 70; x < 72; ++x) {
                    const auto* list = city->GetOccupantListNoClip(x, 70 + i / kPerCell, false);
                    misplaced += !list || list->size() != std::size_t(kPerCell) || (*list)[std::size_t(i % kPerCell)].Occupant() != many[std::size_t(i)];
                }
                wrongRefs += refs(many[std::size_t(i)]) != 2;   // ours and the manager's
            }
            CHECK(misplaced == 0 && wrongRefs == 0);
            city->Release();   // (never initialised: it lets go of nothing)
            for (Box* o : many) while (o->Release() != 0) {}
        }
    }
    a->Release(); b->Release();
    m->Release();
    {   // port: a 1024-cell city (256 cells) keeps the layout too, 384; its far corner is world cell 319, past what the
        // original's byte boxes hold
        int wx = 0, wz = 0;
        auto* giant = new cSC4OccupantManager();
        giant->AddRef();
        CHECK(giant->SetCitySize(16384, 16384) && giant->Init());
        giant->GetWorldCellCount(wx, wz);
        CHECK(wx == 384 && wz == 384);
        auto* corner = new Box(16370, 16370, 16380, 16380, 5);
        corner->AddRef();
        CHECK(giant->InsertOccupant(corner, 0));
        std::uint16_t box[4] = {};
        CHECK(corner->GetOccupantManagerBBox(box) && box[0] == 319 && box[1] == 319 && box[2] == 319 && box[3] == 319);
        cISC4Occupant* found = nullptr;
        CHECK(giant->GetFirstOccupantByPosition(found, 16375.0f, 16375.0f, static_cast<cISC4OccupantFilter*>(nullptr)) && found == corner);
        if (found) found->Release();
        CHECK(giant->GetOccupantListNoClip(191, 191, false) == nullptr && giant->GetOccupantListNoClip(319, 319, false) != nullptr);
        CHECK(giant->RemoveOccupant(corner, true, 0) && giant->IsCellEmpty(319, 319));
        corner->Release();
        giant->Release();
    }
    // port (load validation): crafted records. The grid must be the one Init makes for the record's city (192 cells a side for
    // the retail sizes, 256 for 512, 384 for 1024) or the one 0.1.0 - 0.1.4 made (192 up to 512, 320 for 1024), filed again
    // in the city's grid; any other would be indexed past its end by the cell lists.
    {
        const auto record = [](std::int32_t cells, std::uint32_t columns, std::uint32_t rows, std::uint32_t fullColumns) {
            PortMemoryOStream out;
            out.SetUint16(1);
            out.SetFloat32(float(cells) * 64.0f); out.SetFloat32(float(cells) * 64.0f);
            out.SetSint32(cells); out.SetSint32(cells);
            out.SetSint32(cells * 4); out.SetSint32(cells * 4);
            out.SetUint32(columns);
            for (std::uint32_t x = 0; x < fullColumns; ++x) {
                out.SetUint32(rows);
                for (std::uint32_t z = 0; z < rows; ++z) out.SetUint32(0);
            }
            return out.bytes();
        };
        const auto load = [](const std::vector<std::uint8_t>& bytes, int& side) {
            PortMemoryIStream in(bytes.data(), bytes.size());
            auto* manager = new cSC4OccupantManager();
            manager->AddRef();
            SetCityLoadRefused(false);
            const bool read = manager->Read(in);
            int z = 0;
            manager->GetWorldCellCount(side, z);
            const bool empty = manager->GetOccupantListNoClip(0, 0, true) == nullptr;   // a refused grid stays empty
            manager->Release();
            return read && !empty && !CityLoadRefused();
        };
        int side = 0;
        CHECK(load(record(64, 192, 192, 192), side) && side == 192);      // a 256-cell city
        CHECK(load(record(256, 384, 384, 384), side) && side == 384);     // a 1024-cell city
        CHECK(load(record(256, 320, 320, 320), side) && side == 320);     // a 1024-cell city saved by 0.1.0 - 0.1.4 (Init files it again)
        CHECK(!load(record(64, 192, 16, 192), side) && CityLoadRefused());    // a short column
        CHECK(!load(record(256, 192, 192, 192), side) && CityLoadRefused());  // a 1024-cell city with the 192 grid
        CHECK(!load(record(300, 364, 364, 364), side) && CityLoadRefused());  // a city larger than any
        CHECK(!load(record(64, 192, 192, 100), side) && CityLoadRefused());   // the record ends early
        SetCityLoadRefused(false);
    }
    // a 16-bit cell read from a wide save names a cell of the city's tables: one at or past the table side reads as 0 and
    // refuses the load (a byte cell of a city up to 256 cells cannot be out of range)
    {
        PortMemoryOStream out;
        for (std::uint16_t v : {std::uint16_t(511), std::uint16_t(512)}) out.SetUint16(v);
        out.SetUint32(CellKey(511, 7)); out.SetUint32(CellKey(3, 512));
        SetCellsForSaveVersion(0x43);
        std::uint16_t cell = 9;
        std::uint32_t key = 9;
        SetCityLoadRefused(false);
        PortMemoryIStream again(out.bytes().data(), out.bytes().size());
        GetCellByte(again, cell);
        CHECK(cell == 511 && !CityLoadRefused());
        GetCellByte(again, cell);
        CHECK(cell == 0 && CityLoadRefused());
        SetCityLoadRefused(false);
        GetCellKey16(again, key);
        CHECK(key == CellKey(511, 7) && !CityLoadRefused());
        GetCellKey16(again, key);
        CHECK(key == CellKey(3, 0) && CityLoadRefused());
        SetCityLoadRefused(false);
        SetCellsForSaveVersion(0x44);   // the same cell fits a 1024-cell city's tables
        PortMemoryIStream giant(out.bytes().data(), out.bytes().size());
        GetCellByte(giant, cell);
        GetCellByte(giant, cell);
        CHECK(cell == 512 && !CityLoadRefused());
        SetCellsForSaveVersion(0x41);
        CHECK(LoadedCellCoord(300) == 44 && !CityLoadRefused());   // a byte, as the original truncates
    }
    {   // what the port makes for an occupant goes with it: at its removal and at city close, never found again by address
        auto* city = new cSC4OccupantManager();
        city->AddRef();
        CHECK(city->SetCitySize(1024, 1024) && city->Init());
        Box* box = new Box(17, 17, 20, 20, 1);
        box->AddRef();
        CHECK(city->InsertOccupant(box, 0) && !box->FindCompanion<View>());
        View* view = box->Companion<View>(box);
        box->Companion<OtherView>();
        CHECK(box->Companion<View>(box) == view && box->FindCompanion<View>() == view && gViews == 1);
        CHECK(city->RemoveOccupant(box, false, 0));
        CHECK(box->FindCompanion<View>() == view);   // a queued removal message still holds the occupant, and asks for its view
        box->Release();
        CHECK(gViews == 0);
        Box* next = new Box(17, 17, 20, 20, 1);   // may sit where the first one did
        next->AddRef();
        CHECK(city->InsertOccupant(next, 0) && !next->FindCompanion<View>());
        CHECK(next->Companion<View>(next)->of == next && gViews == 1);
        next->Release();
        CHECK(gViews == 1);      // the grid holds it
        CHECK(city->Shutdown());
        CHECK(gViews == 0);
        city->Release();
    }
    std::puts(failures ? "sc4_occupantmanager: FAILED" : "sc4_occupantmanager: ok");
    return failures != 0;
}
