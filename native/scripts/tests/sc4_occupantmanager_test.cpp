#include <cstdint>
#include <cstdio>
#include <cstring>

#include <vector>

#include "rz/PortMemoryStreams.h"
#include "sc4/CellKey.h"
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

    cISC4Occupant* hit = nullptr;
    CHECK(m->GetFirstOccupantByPosition(hit, 12.0f, 12.0f, static_cast<cISC4OccupantFilter*>(nullptr)) && (hit == a || hit == b));
    hit->Release();
    CHECK(!m->GetFirstOccupantByPosition(hit, 500.0f, 500.0f, static_cast<cISC4OccupantFilter*>(nullptr)));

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

    {   // a 512 city reaches world cell 192, one past the 192-cell grid: such a box is filed in cell 191 once, erased
        // from the cell it was filed under, and released once by RemoveOccupants (it used to be stored twice in cell
        // 191, left a stale entry behind on removal and over-released the occupant at shutdown)
        auto refs = [](cISC4Occupant* o) { o->AddRef(); return o->Release(); };
        auto entries = [&](cISC4Occupant* o) {
            int n = 0;
            if (auto* list = m->GetOccupantListNoClip(191, 79, false))
                for (std::uintptr_t node : *list) n += (node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(o);
            return n;
        };
        auto* c = new Box(8185, 1000, 8200, 1010, 9);        // cells 191..192
        auto* d = new Box(8193, 1000, 8200, 1010, 10);       // cell 192 only
        c->AddRef(); d->AddRef();
        const auto cBase = refs(c), dBase = refs(d);
        CHECK(m->InsertOccupant(c, 0) && m->InsertOccupant(d, 0));
        CHECK(entries(c) == 1 && entries(d) == 1);
        CHECK(refs(c) == cBase + 1 && refs(d) == dBase + 1);
        CHECK(m->RemoveOccupant(c, false, 0) && entries(c) == 0 && entries(d) == 1);
        CHECK(refs(c) == cBase);
        CHECK(m->InsertOccupant(c, 0));
        auto* list = m->GetOccupantListNoClip(191, 79, false);
        for (std::uintptr_t node : std::list<std::uintptr_t>(*list))
            if ((node & ~std::uintptr_t{1}) == reinterpret_cast<std::uintptr_t>(c)) list->push_back(node);     // the duplicate an old 512 save carries
        const std::uint16_t savedBox[4] = {191, 79, 192, 79};   // and the box it was saved with
        c->SetOccupantManagerBBox(savedBox);
        CHECK(entries(c) == 2);
        CHECK(m->RemoveOccupants(static_cast<cISC4OccupantFilter*>(nullptr), true, 0));
        CHECK(!c->IsFlagSet(1) && !d->IsFlagSet(1) && m->IsCellEmpty(191, 79));
        CHECK(refs(c) == cBase && refs(d) == dBase);          // the grid's reference was released once each
        c->Release(); d->Release();
    }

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
    a->Release(); b->Release();
    m->Release();
    {   // port: the grid is the original's 192 cells up to a 512-cell city and ends with the city beyond that; the far corner
        // of a 1024-cell city is world cell 319, past what the original's byte boxes hold
        int wx = 0, wz = 0;
        auto* huge = new cSC4OccupantManager();
        huge->AddRef();
        CHECK(huge->SetCitySize(8192, 8192) && huge->Init());
        huge->GetWorldCellCount(wx, wz);
        CHECK(wx == 192 && wz == 192);
        huge->Release();
        auto* giant = new cSC4OccupantManager();
        giant->AddRef();
        CHECK(giant->SetCitySize(16384, 16384) && giant->Init());
        giant->GetWorldCellCount(wx, wz);
        CHECK(wx == 320 && wz == 320);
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
    // port (load validation): crafted records. The grid must be the one SetCitySize makes for the record's city (192 cells a
    // side up to 512 city cells, 320 for 1024): a shorter grid would be indexed past its end by the cell lists.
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
        CHECK(load(record(256, 320, 320, 320), side) && side == 320);     // a 1024-cell city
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
    std::puts(failures ? "sc4_occupantmanager: FAILED" : "sc4_occupantmanager: ok");
    return failures != 0;
}
