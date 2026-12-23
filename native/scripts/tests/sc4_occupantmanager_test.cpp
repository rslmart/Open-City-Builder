#include <cstdint>
#include <cstdio>
#include <cstring>

#include "rz/PortMemoryStreams.h"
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
        std::uint8_t box[4] = {};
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
        const std::uint8_t old[4] = {65, 191, 65, 192};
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
    }
    a->Release(); b->Release();
    m->Release();
    std::puts(failures ? "sc4_occupantmanager: FAILED" : "sc4_occupantmanager: ok");
    return failures != 0;
}
