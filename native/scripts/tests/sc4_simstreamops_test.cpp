#include <vector>
#include <utility>
#include <cstdio>
#include <set>

#include "rz/PortMemoryStreams.h"
#include "sc4/SimStreamOps.h"
#include "sc4/CellKey.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    {   // BoundaryIterator (i386 0x0060cfe4 / 0x006087f6): a fresh one walks the border of (0,0)-(3,2) inclusive, row by row
        BoundaryIterator bi;
        bi.SetClipRect(0, 0, 3, 2);
        std::vector<std::pair<int, int>> cells;
        std::int32_t x = 0, z = 0;
        while (bi.GetNext(x, z) && cells.size() < 50) cells.emplace_back(x, z);
        const std::vector<std::pair<int, int>> want = {{0, 0}, {1, 0}, {2, 0}, {3, 0}, {0, 1}, {3, 1}, {0, 2}, {1, 2}, {2, 2}, {3, 2}};
        CHECK(cells == want);
        CHECK(!bi.GetNext(x, z) && bi.state == 2);
        BoundaryIterator flat;                       // right / bottom below left / top are raised to them
        flat.SetClipRect(0, 0, -5, -5);
        CHECK(flat.rect.right == 0 && flat.rect.bottom == 0);
        CHECK(flat.GetNext(x, z) && x == 0 && z == 0 && !flat.GetNext(x, z));
    }
    {   // random generator state round trip
        cRZRandom a(1234);
        a.RandomUint32Uniform(10); a.RandomDoubleGaussian();
        PortMemoryOStream os; os << a;
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        cRZRandom b(99); is >> b;
        CHECK(a.RandomUint32Uniform() == b.RandomUint32Uniform() && a.RandomDoubleGaussian() == b.RandomDoubleGaussian());
        CHECK(os.bytes().size() == 4 + 4 + 4 + 8);
    }
    {   // iterators
        BoundaryIterator bi; bi.state = 2; bi.direction = -1; bi.side = 3; bi.step = 4; bi.length = 5; bi.rect = {1, 2, 3, 4};
        ScanningIterator si; si.state = 1; si.x = -7; si.z = 8; si.remaining = 99; si.rect = {5, 6, 7, 8};
        RandomIterator ri;
        ri.SetRect(0, 0, 3, 3);
        ri.SetModular(false);
        ri.Reset(true);
        int a, b; ri.Next(a, b);
        PortMemoryOStream os; os << bi << si << ri;
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        BoundaryIterator bi2; ScanningIterator si2; RandomIterator ri2;
        is >> bi2 >> si2 >> ri2;
        CHECK(bi2.state == 2 && bi2.direction == -1 && bi2.length == 5 && bi2.rect.bottom == 4);
        CHECK(si2.x == -7 && si2.remaining == 99 && si2.rect.left == 5 && !is.GetError());
        int a2, b2, c, d;
        bool more = true;
        std::vector<std::pair<int, int>> rest1, rest2;
        while (more) { more = ri.Next(c, d); if (more) rest1.push_back({c, d}); }
        more = true;
        while (more) { more = ri2.Next(c, d); if (more) rest2.push_back({c, d}); }
        CHECK(rest1 == rest2 && !rest1.empty());
        PortMemoryOStream one; one << ri;
        CHECK(one.bytes().size() == 3 + 16 + 4 + 4 + 16 * 2 + 12);   // T4: a narrow list keeps 2 bytes per entry under 0x41
        (void)a2; (void)b2;
    }
    // A position as one int, for coverage sets.
    auto key = [](int a, int b) { return a * 4096 + b; };
    auto drain = [&](RandomIterator& r, std::set<int>& out, bool& wide) {
        int a = 0, b = 0;
        while (r.Next(a, b)) { out.insert(key(a, b)); wide = wide || a > 255 || b > 255; }
    };
    {   // T1: a 1024-cell city's list walk (0x45) keeps every position: 4 bytes per entry, round trip, full coverage
        sc4::SetCellsForSaveVersion(0x45);
        RandomIterator ri; ri.SetRect(0, 0, 511, 511); ri.SetModular(false); ri.Reset(true);
        std::set<int> seen; int a = 0, b = 0;
        for (int i = 0; i < 5; ++i) { ri.Next(a, b); seen.insert(key(a, b)); }
        PortMemoryOStream os; os << ri;
        CHECK(os.bytes().size() == 3 + 16 + 4 + 4 + 262144u * 4 + 12);
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        RandomIterator back; is >> back;
        std::vector<std::pair<int, int>> rest1, rest2;
        while (ri.Next(a, b)) rest1.push_back({a, b});
        while (back.Next(a, b)) rest2.push_back({a, b});
        bool wide = false;
        for (auto& p : rest1) { seen.insert(key(p.first, p.second)); wide = wide || p.first > 255 || p.second > 255; }
        CHECK(!is.GetError() && rest1 == rest2 && wide && seen.size() == 262144u);
        sc4::SetCellsForSaveVersion(0x41);
    }
    {   // T2: a 0x44 save's 16-bit list over 512 x 512 reads, keeps its index and is rebuilt to cover the rest of the pass
        PortMemoryOStream os;
        os.SetSint8(1); os.SetSint8(0); os.SetUint8(0);
        for (std::int32_t v : {0, 0, 511, 511, 262144}) os.SetSint32(v);
        os.SetUint32(262144);
        for (int a = 0; a < 512; ++a) for (int b = 0; b < 512; ++b) os.SetUint16(std::uint16_t((b & 0xff) | (a << 8)));
        os.SetSint32(1000); os.SetSint32(0); os.SetSint32(1);
        os.SetUint32(0xc0ffee);   // the next field of the record
        sc4::SetCellsForSaveVersion(0x44);
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        RandomIterator ri; is >> ri;
        std::uint32_t next = 0; is.GetUint32(next);
        CHECK(!is.GetError() && next == 0xc0ffee);
        std::set<int> rest; bool wide = false;
        drain(ri, rest, wide);
        CHECK(wide && rest.size() == 262144u - 1000);
        sc4::SetCellsForSaveVersion(0x41);
    }
    {   // T3: a wide modular walk (a 512 city's weather) keeps the record's layout, and read under 0x44 is not rebuilt
        RandomIterator ri; ri.SetRect(0, 0, 511, 511); ri.Reset(true);
        int a0 = 0, b0 = 0, a = 0, b = 0;
        for (int i = 0; i < 3; ++i) { a0 = a; b0 = b; ri.Next(a, b); }
        const int count = 512 * 512, current = b * 512 + a, stride = ((current - (b0 * 512 + a0)) % count + count) % count;
        PortMemoryOStream want;
        want.SetSint8(1); want.SetSint8(1); want.SetUint8(1);
        for (std::int32_t v : {0, 0, 511, 511, count, 0, 3, current, stride}) want.SetSint32(v);
        sc4::SetCellsForSaveVersion(0x43);
        PortMemoryOStream os; os << ri;
        CHECK(want.bytes().size() == 39 && os.bytes() == want.bytes());
        sc4::SetCellsForSaveVersion(0x44);
        PortMemoryIStream is(want.bytes().data(), want.bytes().size());
        RandomIterator back; is >> back;
        PortMemoryOStream again; again << back;
        CHECK(!is.GetError() && back.IsModular() && again.bytes() == want.bytes());
        // a pass saved with the original's clamped count: it ends at that count, the next one covers the city
        PortMemoryOStream old;
        old.SetSint8(1); old.SetSint8(1); old.SetUint8(1);
        for (std::int32_t v : {0, 0, 511, 511, 0x1fd8c, 0, 0x1fd8c - 2, 100, 65024}) old.SetSint32(v);
        PortMemoryIStream oldIn(old.bytes().data(), old.bytes().size());
        RandomIterator clamped; oldIn >> clamped;
        std::set<int> rest, pass; bool wide = false;
        drain(clamped, rest, wide);
        clamped.Reset(true);
        drain(clamped, pass, wide);
        CHECK(!oldIn.GetError() && rest.size() == 2 && pass.size() == 262144u);
        sc4::SetCellsForSaveVersion(0x41);
    }
    {   // response curve
        cSC4ResponseCurve curve;
        curve.SetResponseCurveData(std::vector<SC4Point>{{0, 0}, {10, 100}});
        PortMemoryOStream os; os << curve;
        PortMemoryIStream is(os.bytes().data(), os.bytes().size());
        cSC4ResponseCurve c2; is >> c2;
        std::vector<SC4Point> pts; c2.GetResponseCurveData(pts);
        CHECK(pts.size() == 2 && pts[1].x == 10 && pts[1].y == 100 && os.bytes().size() == 4 + 16);
    }
    {   // rectangles and empty occupant list
        PortMemoryOStream os;
        os << SC4RectByte{{1, 2, 3, 4}} << SC4RectInt{-1, 2, 3, 4};
        CHECK(os.bytes().size() == 4 + 16 && os.bytes()[2] == 3);
        std::list<sc4::cISC4Occupant*> none;
        PortMemoryOStream o2; o2 << none;
        CHECK(o2.bytes().size() == 4);
        PortMemoryIStream i2(o2.bytes().data(), o2.bytes().size());
        std::list<sc4::cISC4Occupant*> loaded{nullptr, nullptr};
        i2 >> loaded;
        CHECK(loaded.empty());
        PortMemoryOStream big; big << std::uint32_t(10000000);
        PortMemoryIStream i3(big.bytes().data(), big.bytes().size());
        i3 >> loaded;
        CHECK(loaded.empty());   // counts of 10 million or more load nothing
    }
    std::printf(failures ? "FAILED\n" : "sc4_simstreamops ok\n");
    return failures != 0;
}
