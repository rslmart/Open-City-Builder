// cSC4PathFinder: trip node hash map / priority queue, distance tables, node relaxation, successful-trip bookkeeping, setters.
#include <cmath>
#include <algorithm>
#include <cstdio>
#include <map>
#include <random>
#include <set>

#include "sc4/NamSettings.h"
#include "sc4/PathFinder.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {
struct Host : IPathFinderHost {
    int w = 20, d = 10;
    std::uint32_t limit = 10, used = 3;
    float toll = 5.0f;
    bool hasToll = true;
    int CityWidthInCells() override { return w; }
    int CityDepthInCells() override { return d; }
    float TripScaleForDisplay() override { return 2.0f; }
    std::uint32_t TripCapacityLimit() override { return limit; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return used; }
    bool NeighborConnectionCost(int, int, float& c) override { c = toll; return hasToll; }
    std::uint32_t MaxTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return limit; }
};

// realistic.parking: cars on the given road cells (0.5 a cell and the cell's extra), places of work beside them, and the job
// places around each cell set by hand.
struct ParkHost : IPathFinderHost {
    int w = 12, d = 12;
    float weight = 0.75f;                               // of the distance estimate
    std::map<std::pair<int, int>, float> road;          // the extra cost of a road cell
    std::map<std::pair<int, int>, std::uint32_t> jobs;  // free places, by cell; off the map: a neighbour city's pool
    ParkingTable table;
    ParkHost() {
        table.width = w;
        table.depth = d;
        table.places.assign(std::size_t(w) * d, 0.0f);
    }
    float& Places(int x, int z) { return table.places[std::size_t(x) * d + z]; }
    int CityWidthInCells() override { return w; }
    int CityDepthInCells() override { return d; }
    float TripScaleForDisplay() override { return 1.0f; }
    std::uint32_t TripCapacityLimit() override { return 0; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 0; }
    std::uint32_t MaxTripCapacity(cISCPropertyHolder* holder, std::uint32_t) override { return *reinterpret_cast<std::uint32_t*>(holder); }
    bool NeighborConnectionCost(int, int, float& c) override { c = 0; return true; }
    std::uint16_t Connections(int t, int x, int z) override { return t == 1 && road.count({x, z}) ? 0xffff : 0; }
    bool CellNetwork(int n, int x, int z, float& inverse, std::uint8_t& type, float& extra) override {
        if (n != 1 || !road.count({x, z})) return false;
        inverse = 0.001f; type = 0; extra = road[{x, z}];
        return true;
    }
    std::uint8_t DestinationByte(int x, int z) override { return jobs.count({x, z}) && jobs[{x, z}] ? 1 : 0; }
    std::uint32_t FreeDestinations(int k) override { return k == 0 ? std::uint32_t(jobs.size()) : 0; }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        rect = {x, z, x, z};
        holder = jobs.count({x, z}) ? reinterpret_cast<cISCPropertyHolder*>(&jobs[{x, z}]) : nullptr;
        return holder != nullptr;
    }
    cISCPropertyHolder* NeighborPool(int, int x, int z) override {
        return jobs.count({x, z}) ? reinterpret_cast<cISCPropertyHolder*>(&jobs[{x, z}]) : nullptr;
    }
    float InverseMaxSpeed(int t, int) override { return t == 1 ? 0.5f : 3.4028235e38f; }
    bool AffectedByTraffic(int) override { return false; }
    float NearestDestinationAttractiveness() override { return weight; }
};
// ParkHost with walkers on the same streets, and garages: cells where a car going south becomes a walker.
struct MixHost : ParkHost {
    std::set<std::pair<int, int>> garages;
    std::uint16_t Connections(int t, int x, int z) override { return t <= 1 && road.count({x, z}) ? 0xffff : 0; }
    std::uint16_t Switches(int t, int x, int z) override { return t == 1 && garages.count({x, z}) ? 0x0fff : 0xffff; }
    bool CellNetwork(int n, int x, int z, float& inverse, std::uint8_t& type, float& extra) override {
        if (n > 1 || !road.count({x, z})) return false;
        inverse = 0.001f; type = 0; extra = n == 1 ? road[{x, z}] : 0;
        return true;
    }
    float InverseMaxSpeed(int t, int) override { return t == 0 ? 0.6f : 0.2f; }
};
// One search for any job from `start`; `top` 0: parking takes no time.
struct ParkRun {
    int result = 0, x = 0, z = 0;
    float length = 0;
    std::uint32_t arrived = 0;
    bool turnedDown = false;
    std::deque<RouteData> route;
    ParkRun(ParkHost& host, SC4RectInt32 start, float top, float limit = 1000.0f) {
        cSC4PathFinder* pf = new cSC4PathFinder(&host);
        pf->AddRef();
        pf->Init();
        pf->SetTrafficDensity(25);
        pf->SetTripDestinationFilter(0);
        pf->SetDestinationFlag(1);
        pf->SetStartRect(start);
        pf->SetTravelTypeFlag(0x2, true);
        pf->SetMaxTripLength(limit);
        pf->SetRouteInfo(&route);
        if (top > 0) pf->SetParking(&host.table, top);
        result = pf->FindPath();
        turnedDown = pf->TurnedDownForParking();
        if (result == 1) {
            length = pf->GetTripLength();
            pf->GetEndCell(x, z);
            arrived = pf->GetTrafficArrived();
        }
        pf->Release();
    }
};
// A 12 x 9 city with one east-west road on row 5 from x = 1 to 8 (car travel type 1, network type 0 Road), a start lot at
// (0, 5) and a destination lot at (9, 5) with free capacity of type 0 (destination byte bit 0).
struct RoadHost : IPathFinderHost {
    std::uint16_t conn[12][9] = {};
    bool road[12][9] = {};
    int CityWidthInCells() override { return 12; }
    int CityDepthInCells() override { return 9; }
    float TripScaleForDisplay() override { return 1.0f; }
    std::uint32_t TripCapacityLimit() override { return 0; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 0; }
    bool NeighborConnectionCost(int, int, float& c) override { c = 0; return true; }
    bool In(int x, int z) const { return unsigned(x) < 12 && unsigned(z) < 9; }
    std::uint16_t Connections(int t, int x, int z) override { return t == 1 && In(x, z) ? conn[x][z] : 0; }
    bool CellNetwork(int n, int x, int z, float& inverse, std::uint8_t& type, float& extra) override {
        if (n != 1 || !In(x, z) || !road[x][z]) return false;
        inverse = 0.001f; type = 0; extra = 0.0f;
        return true;
    }
    std::uint8_t DestinationByte(int x, int z) override { return x == 9 && z == 5 ? 1 : 0; }
    std::uint32_t FreeDestinations(int k) override { return k == 0 ? 1 : 0; }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        if ((x == 9 || x == 0) && z == 5) { rect = {x, z, x, z}; holder = reinterpret_cast<cISCPropertyHolder*>(this); return true; }
        holder = nullptr;
        return false;
    }
    std::uint32_t MaxTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 40; }
    float InverseMaxSpeed(int t, int) override { return t == 1 ? 0.5f : 3.4028235e38f; }
    bool AffectedByTraffic(int) override { return false; }
};
// A 12 x 9 city entered from the west neighbor at (-1, 2). Destinations: the north neighbor's pool cell (0, -1), three cells
// away, and an in-city lot at (6, 6), eight away. NAM.dll's commute loop patch keeps a west (or north) trip off the other one.
struct NorthWestHost : IPathFinderHost {
    int CityWidthInCells() override { return 12; }
    int CityDepthInCells() override { return 9; }
    float TripScaleForDisplay() override { return 1.0f; }
    std::uint32_t TripCapacityLimit() override { return 0; }
    std::uint32_t UsedTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 0; }
    std::uint32_t MaxTripCapacity(cISCPropertyHolder*, std::uint32_t) override { return 40; }
    bool NeighborConnectionCost(int, int, float& c) override { c = 0; return true; }
    std::uint8_t DestinationByte(int x, int z) override { return (x == 0 && z == -1) || (x == 6 && z == 6) ? 1 : 0; }
    std::uint32_t FreeDestinations(int k) override { return k == 0 ? 2 : 0; }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        if (x == 6 && z == 6) { rect = {6, 6, 6, 6}; holder = reinterpret_cast<cISCPropertyHolder*>(this); return true; }
        holder = nullptr;
        return false;
    }
    cISCPropertyHolder* NeighborPool(int, int x, int z) override { return x == 0 && z == -1 ? reinterpret_cast<cISCPropertyHolder*>(this) : nullptr; }
};
// The heap as it was before the scores moved into its slots: every comparison reads the nodes.
struct OldHeap {
    std::vector<TripNode*> heap{nullptr};
    void SiftUp(std::uint32_t index, TripNode* node) {
        for (std::uint32_t parent; (parent = index >> 1) != 0; index = parent) {
            TripNode* above = heap[parent];
            if (above->score <= node->score) break;
            heap[index] = above;
            above->heapIndex = index;
        }
        heap[index] = node;
        node->heapIndex = index;
    }
    void Push(TripNode* node) { heap.push_back(nullptr); SiftUp(std::uint32_t(heap.size()) - 1, node); }
    void UpdateNode(TripNode* node) { SiftUp(node->heapIndex, node); }
    TripNode* Pop() {
        TripNode* top = heap[1];
        heap[1] = heap.back();
        heap.pop_back();
        const std::uint32_t n = std::uint32_t(heap.size()) - 1;
        if (n == 0) return top;
        heap[1]->heapIndex = 1;
        for (std::uint32_t i = 1; i < n;) {
            const std::uint32_t left = i * 2, right = left | 1;
            if (n < left) return top;
            TripNode* current = heap[i];
            std::uint32_t best = current->score <= heap[left]->score ? i : left;
            if (right <= n && heap[right]->score < heap[best]->score) best = right;
            if (best == i) return top;
            heap[i] = heap[best];
            heap[i]->heapIndex = i;
            heap[best] = current;
            current->heapIndex = best;
            i = best;
        }
        return top;
    }
};
// The ring scan's host: destination bytes in a DestinationMap, every destination its own one-cell lot. `flat` off: the scan asks
// DestinationByte for each cell, as before the map.
struct RingHost : Host {
    DestinationMap map;
    bool flat = true;
    RingHost(int width, int depth) { w = width; d = depth; map.Assign(std::size_t(w + 2), std::size_t(d + 2)); }
    const DestinationMap* Destinations() override { return flat ? &map : nullptr; }
    std::uint8_t DestinationByte(int x, int z) override {
        const std::size_t row = std::size_t(x + 1), column = std::size_t(z + 1);
        return map.Contains(row, column) ? map[row][column] : 0;
    }
    void SetDestinationByte(int x, int z, std::uint8_t value) override { map.Set(std::size_t(x + 1), std::size_t(z + 1), value); }
    std::uint32_t FreeDestinations(int) override { return 1; }
    bool LotAtCell(int x, int z, SC4RectInt32& rect, cISCPropertyHolder*& holder) override {
        rect = {x, z, x, z};
        holder = nullptr;
        return true;
    }
};
// The order of the node map before the open-addressed table: 0xc07 chained buckets, the newest node of a bucket first.
std::vector<TripNode*> OldBucketOrder(const TripNodeHashMap& map) {
    std::vector<std::vector<TripNode*>> buckets(0xc07);
    map.ForEachAllocated([&](TripNode* n) {
        const std::uint32_t folded = std::uint32_t(n->key) ^ std::uint32_t(n->key >> 32) * 0x85ebca6bu;
        const std::uint64_t key = n->key >> 32 ? folded : std::uint32_t(n->key);
        auto& bucket = buckets[std::uint32_t((key * 0x9e3779b1ull) % 0xc07)];
        bucket.insert(bucket.begin(), n);
    });
    std::vector<TripNode*> order;
    for (const auto& bucket : buckets) order.insert(order.end(), bucket.begin(), bucket.end());
    return order;
}
native::NamSettings g_nam;
const native::NamSettings* NamTest() { return &g_nam; }
}  // namespace

int main() {
    // --- ParseTripLocation ---
    {
        std::uint8_t t; std::int16_t x, z;
        ParseTripLocation((3u << 16) | (7u << 8) | 9u, t, x, z);
        CHECK(t == 3 && x == 7 && z == 9);
        ParseTripLocation(0x80000000u | (1u << 24) | (3u << 16) | (7u << 8) | 9u, t, x, z);   // direction 1: dz = -1
        CHECK(t == 3 && x == 7 && z == 8);
        ParseTripLocation(0x80000000u | (2u << 24) | (7u << 8) | 0u, t, x, z);                  // direction 2: dx = +1
        CHECK(x == 8 && z == 0);
        ParseTripLocation(0x80000000u | (0u << 24) | (0u << 8) | 0u, t, x, z);                  // direction 0 at the corner: x = -1
        CHECK(x == -1 && z == 0);
    }
    // --- hash map ---
    {
        TripNodeHashMap map;
        TripNode* a = map.GetNode(0x10203);
        CHECK(a->key == 0x10203 && a->travelType == 1 && a->x == 2 && a->z == 3 && !a->inQueue && !a->closed);
        CHECK(map.GetNode(0x10203) == a);
        std::set<TripNode*> seen;
        for (std::uint32_t i = 0; i < 9000; ++i) seen.insert(map.GetNode(i * 7 + 1));   // crosses two block boundaries
        CHECK(seen.size() == 9000);
        int count = 0;
        map.ForEachAllocated([&](TripNode*) { ++count; });
        CHECK(count == 9001 || count == 9000);   // 0x10203 may coincide with none of them
        int chained = 0;
        map.ForEachBucketNode([&](TripNode*) { ++chained; });
        CHECK(chained == count);
        a->cost = 4.0f;
        map.Clear();
        int after = 0;
        map.ForEachAllocated([&](TripNode*) { ++after; });
        CHECK(after == 0);
        TripNode* b = map.GetNode(0x10203);
        CHECK(b->cost == 0.0f && b->x == 2);
        bool zero = true;   // the nodes of the full blocks and of the last, part-used one
        for (std::uint32_t i = 0; i < 9000; ++i) {
            TripNode* n = map.GetNode(i * 7 + 1);
            zero = zero && n->cost == 0.0f && !n->parent && !n->closed;
            n->cost = 1.0f;
            n->parent = b;
            n->closed = 1;
        }
        CHECK(zero);
        map.Clear();
        for (std::uint32_t i = 0; i < 9500; ++i) {
            TripNode* n = map.GetNode(i * 7 + 1);
            zero = zero && n->cost == 0.0f && !n->parent && !n->closed;
        }
        CHECK(zero);
    }
    // --- priority queue ---
    {
        TripNodePriorityQueue q;
        std::vector<TripNode> nodes(500);
        std::uint32_t seed = 7;
        for (auto& n : nodes) {
            seed = seed * 1664525u + 1013904223u;
            n.score = float(seed >> 20);
            q.Push(&n);
        }
        CHECK(q.Size() == 500);
        // lowering a score re-sifts
        nodes[250].score = -1.0f;
        q.UpdateNode(&nodes[250]);
        TripNode* first = q.Pop();
        CHECK(first == &nodes[250]);
        float last = -2.0f;
        bool sorted = true;
        while (!q.Empty()) {
            TripNode* n = q.Pop();
            if (n->score < last) sorted = false;
            last = n->score;
        }
        CHECK(sorted);
        TripNode single;
        single.score = 1.0f;
        q.Push(&single);
        CHECK(q.Pop() == &single && q.Empty());
    }
    // --- the heap against the old one: the same searches pop the same nodes in the same order. Few distinct scores (ties), start
    // nodes queued twice and rescored in between, scores lowered while queued, closed nodes queued again, and now and then every
    // node rescored up or down (a continued search).
    {
        std::uint32_t seed = 12345;
        auto rnd = [&](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
        int pops = 0, wrong = 0, wrongSlot = 0;
        for (int round = 0; round < 400; ++round) {
            const std::uint32_t starts = 1 + rnd(12), count = starts + 1 + rnd(400), scores = 1 + rnd(40);
            std::vector<TripNode> a(count), b(count);
            OldHeap old;
            TripNodePriorityQueue q;
            auto score = [&](std::uint32_t i, float v) { a[i].score = b[i].score = v; };
            for (std::uint32_t k = 0; k < starts * 2; ++k) {
                const std::uint32_t i = rnd(starts);
                score(i, float(rnd(scores)));
                a[i].inQueue = b[i].inQueue = 1;
                old.Push(&a[i]);
                q.PushLive(&b[i]);
            }
            q.SyncScores();
            for (int step = 0; step < 1500 && !q.Empty(); ++step) {
                const std::uint32_t what = rnd(300);
                if (what == 0) {
                    for (std::uint32_t i = 0; i < count; ++i) {
                        score(i, float(rnd(scores)));
                        if (!a[i].inQueue) continue;
                        old.UpdateNode(&a[i]);
                        q.UpdateNodeLive(&b[i]);
                    }
                    q.SyncScores();
                } else if (what < 180) {
                    const std::uint32_t i = starts + rnd(count - starts);
                    if (a[i].inQueue) {
                        score(i, a[i].score - float(rnd(3)));
                        old.UpdateNode(&a[i]);
                        q.UpdateNode(&b[i]);
                    } else {
                        score(i, float(rnd(scores)));
                        a[i].inQueue = b[i].inQueue = 1;
                        old.Push(&a[i]);
                        q.Push(&b[i]);
                    }
                } else {
                    TripNode *x = old.Pop(), *y = q.Pop();
                    x->inQueue = y->inQueue = 0;
                    ++pops;
                    if (x - a.data() != y - b.data()) ++wrong;
                }
                if (old.heap.size() - 1 != q.Size()) ++wrong;
            }
            for (std::uint32_t i = 0; i < count; ++i) wrongSlot += a[i].heapIndex != b[i].heapIndex;
            while (!q.Empty()) wrong += old.Pop() - a.data() != q.Pop() - b.data();
            CHECK(old.heap.size() == 1);
        }
        CHECK(pops > 50000 && wrong == 0 && wrongSlot == 0);
    }
    // --- finder basics ---
    Host host;
    cSC4PathFinder* finder = new cSC4PathFinder(&host);
    finder->AddRef();
    void* out = nullptr;
    CHECK(finder->QueryInterface(1, &out) && finder->QueryInterface(kGZIID_cISC4PathFinder, &out) && !finder->QueryInterface(5, &out));
    finder->Release();
    finder->Release();
    CHECK(finder->Init() && !finder->Init());
    CHECK(finder->XDistances().size() == 22 && finder->ZDistances().size() == 12);
    CHECK(finder->TravelTypes() == 2 && finder->StartTravelTypes() == 2);
    finder->SetTravelTypeFlag(0x10, false);
    CHECK(finder->TravelTypes() == 0x12 && finder->StartTravelTypes() == 2);
    finder->SetTravelTypeFlag(0x20, true);
    CHECK(finder->TravelTypes() == 0x32 && finder->StartTravelTypes() == 0x22);
    finder->ClearTravelTypeFlag(0x02);
    CHECK(finder->TravelTypes() == 0x30 && finder->StartTravelTypes() == 0x20);
    finder->ClearAllTravelTypeFlags();
    CHECK(finder->TravelTypes() == 0 && finder->StartTravelTypes() == 0);
    finder->SetFlag(5); finder->SetFlag(2); finder->ClearFlag(1);
    CHECK(finder->TripFlags() == 6);
    finder->ClearAllFlags();
    CHECK(finder->TripFlags() == 0);
    finder->SetDestinationFlag(0x3); finder->SetDestinationFlag(0x8); finder->ClearDestinationFlag(0x1);
    CHECK(finder->DestinationFlags() == 0xa);
    finder->ClearAllDestinationFlags();
    CHECK(finder->DestinationFlags() == 0 && finder->DestinationFilter() == 3);
    finder->SetTripDestinationFilter(0);
    CHECK(finder->DestinationFilter() == 0);
    finder->SetMaxTripLength(12.5f);
    CHECK(finder->GetTripLength() == 12.5f && finder->GetTripLengthScaledForDisplay() == 25.0f);
    int ex = 0, ez = 0;
    finder->SetPlainEndCell(4, 6);
    finder->GetEndCell(ex, ez);
    CHECK(ex == 4 && ez == 6);
    CHECK(finder->GetLastTravelType() == 0);
    // capacity
    finder->SetTrafficDensity(100);
    CHECK(finder->CheckDestinationCapacity(nullptr, 2) && finder->GetTrafficArrived() == 7 && finder->DestinationCapacityKind() == 2);
    finder->SetTrafficDensity(4);
    CHECK(finder->CheckDestinationCapacity(nullptr, 1) && finder->GetTrafficArrived() == 4);
    host.used = 10;
    CHECK(!finder->CheckDestinationCapacity(nullptr, 1));
    host.used = 11;
    CHECK(!finder->CheckDestinationCapacity(nullptr, 1));   // over the limit: no wrap-around
    host.limit = 0;
    CHECK(!finder->CheckDestinationCapacity(nullptr, 1));
    host.limit = 10; host.used = 3;

    // --- distance tables: end rectangle x 5..8, z 2..3 in a 20 x 10 city ---
    finder->SetEndRect({5, 2, 8, 3});
    finder->SetupDistanceTables();
    CHECK(finder->XDistanceAt(-1) == 6 && finder->XDistanceAt(0) == 5 && finder->XDistanceAt(4) == 1 && finder->XDistanceAt(5) == 0 &&
          finder->XDistanceAt(8) == 0 && finder->XDistanceAt(9) == 1 && finder->XDistanceAt(20) == 12);
    CHECK(finder->ZDistanceAt(-1) == 3 && finder->ZDistanceAt(1) == 1 && finder->ZDistanceAt(2) == 0 && finder->ZDistanceAt(3) == 0 &&
          finder->ZDistanceAt(4) == 1 && finder->ZDistanceAt(10) == 7);
    finder->SetEndRect({-1, -1, 3, 3});   // starts outside the city: everything up to hi is zero
    finder->SetupDistanceTables();
    CHECK(finder->XDistanceAt(-1) == 0 && finder->XDistanceAt(3) == 0 && finder->XDistanceAt(4) == 1);

    // --- AddTripNode / relaxation ---
    finder->SetEndRect({10, 5, 10, 5});
    finder->SetupDistanceTables();
    finder->SetHeuristicWeight(2.0f);
    finder->SetNearRect({0, 0, 1, 1});
    TripNode* start = finder->Nodes().GetNode(0x10000000u | (2u << 16) | (3u << 8) | 3u);   // car (type 2) at (3, 3)
    start->cost = 1.0f;
    start->direction = 2;
    finder->AddTripNode(4, 3, 2, 2, 1.5f, start, 100.0f, false);
    const std::uint32_t childKey = 3u | (4u << 8) | (2u << 24) | (2u << 16) | (2u << 26);
    TripNode* child = finder->Nodes().GetNode(childKey);
    CHECK(child->parent == start && child->cost == 2.5f && child->inQueue && child->direction == 2);
    // heuristic: (|10-4| + |5-3|) = 6 + 2 = 8, times 2.0
    CHECK(child->score == 2.5f + 8.0f * 2.0f);
    CHECK(finder->Queue().Size() == 1);
    // a cheaper route to the same state updates in place; a dearer one is ignored
    finder->AddTripNode(4, 3, 2, 2, 0.5f, start, 100.0f, false);
    CHECK(child->cost == 1.5f && finder->Queue().Size() == 1);
    finder->AddTripNode(4, 3, 2, 2, 9.0f, start, 100.0f, false);
    CHECK(child->cost == 1.5f);
    // inside the near rectangle there is no heuristic
    TripNode* near = finder->Nodes().GetNode(0x10000000u | (2u << 16) | (1u << 8) | 1u);
    near->cost = 0;
    finder->AddTripNode(0, 1, 0, 2, 2.0f, near, 100.0f, false);
    TripNode* nearChild = finder->Nodes().GetNode(1u | (0u << 8) | (0u << 24) | (2u << 16));
    CHECK(nearChild->score == 2.0f && nearChild->inQueue);
    // the outside flag sets bit 31 of the key
    finder->AddTripNode(5, 3, 3, 2, 1.0f, start, 100.0f, true);
    CHECK(finder->Nodes().GetNode(0x80000000u | 3u | (5u << 8) | (3u << 24) | (2u << 16) | (2u << 26))->parent == start);
    // not straight back to the grandparent's key
    TripNode* mid = child;
    mid->parent = start;
    start->key = 0;
    // over the limit: counted, and after 0x41 failures the travel type is blocked
    for (int i = 0; i < 0x41; ++i) finder->AddTripNode(9, 9, 0, 4, 500.0f, start, 10.0f, false);
    CHECK(finder->Counter(4) == 0x41 && (finder->BlockedTypeMask() & 0x10));
    std::uint32_t before = finder->Queue().Size();
    finder->AddTripNode(9, 9, 0, 4, 0.0f, start, 10.0f, false);
    CHECK(finder->Queue().Size() == before);   // blocked type: ignored
    // with flag 1 the limit is ignored
    finder->SetFlag(1);
    finder->AddTripNode(9, 8, 0, 3, 900.0f, start, 10.0f, false);
    CHECK(finder->Queue().Size() == before + 1);
    finder->ClearFlag(1);

    // --- RecalculateNodeScores ---
    finder->SetEndRect({0, 0, 0, 0});
    finder->SetupDistanceTables();
    finder->SetHeuristicWeight(1.0f);
    finder->RecalculateNodeScores();
    CHECK(child->score == child->cost + float(finder->XDistanceAt(4) + finder->ZDistanceAt(3)));   // 4 + 3 more than the cost
    CHECK(nearChild->score == nearChild->cost);
    // popping now gives the smallest score
    float lastScore = -1.0f;
    bool ordered = true;
    while (!finder->Queue().Empty()) {
        TripNode* n = finder->Queue().Pop();
        if (n->score < lastScore) ordered = false;
        lastScore = n->score;
    }
    CHECK(ordered);

    // --- EdgeTo / DistanceToRectangle ---
    CHECK(cSC4PathFinder::EdgeTo(5, 5, 4, 5) == 0 && cSC4PathFinder::EdgeTo(5, 5, 6, 0) == 2);
    CHECK(cSC4PathFinder::EdgeTo(5, 5, 5, 6) == 3 && cSC4PathFinder::EdgeTo(5, 5, 5, 5) == 3 && cSC4PathFinder::EdgeTo(5, 5, 5, 4) == 1);
    const SC4RectInt32 rect{10, 10, 14, 12};
    CHECK(cSC4PathFinder::DistanceToRectangle(12, 11, rect) == 0.0f);
    CHECK(cSC4PathFinder::DistanceToRectangle(12, 8, rect) == 2.0f);    // above
    CHECK(cSC4PathFinder::DistanceToRectangle(12, 15, rect) == 3.0f);   // below
    CHECK(cSC4PathFinder::DistanceToRectangle(7, 11, rect) == 3.0f);    // left
    CHECK(cSC4PathFinder::DistanceToRectangle(20, 11, rect) == 6.0f);   // right
    CHECK(std::fabs(cSC4PathFinder::DistanceToRectangle(7, 6, rect) - 5.0f) < 1e-4f);     // corner (10,10): 3,4,5
    CHECK(std::fabs(cSC4PathFinder::DistanceToRectangle(17, 16, rect) - 5.0f) < 1e-4f);   // corner (14,12): 3,4

    // --- DoSuccessfulTrip ---
    {
        TripNodeHashMap& map = finder->Nodes();
        map.Clear();
        auto make = [&](std::uint32_t key, float cost, TripNode* parent) {
            TripNode* n = map.GetNode(key);
            n->cost = cost;
            n->parent = parent;
            return n;
        };
        TripNode* n0 = make(0x20000000u | (2u << 16) | (1u << 8) | 1u, 1.0f, nullptr);      // car at (1,1) - the start
        TripNode* n1 = make((1u << 16) | (2u << 8) | 1u, 3.0f, n0);                          // walk at (2,1)
        TripNode* n2 = make((2u << 16) | (3u << 8) | 1u, 6.0f, n1);                          // car at (3,1)
        TripNode* n3 = make((2u << 16) | (4u << 8) | 1u, 9.0f, n2);                          // car at (4,1)
        std::deque<RouteData> route;
        finder->SetRouteInfo(&route);
        finder->SetGoal(n3);
        finder->SetTripDestinationFilter(3);
        finder->DoSuccessfulTrip();
        CHECK(finder->GetTripLength() == 8.0f);                       // 9 - the start node's 1
        CHECK(finder->GetLastTravelType() == 2);
        CHECK(route.size() == 4 && route[0].x == 1 && route[3].x == 4 && route[1].travelType == 1);
        // the walk -> car change happened at (2,1) ... (3,1): recorded at the node where the walk ends
        CHECK(finder->ReversalX() == 3 && finder->ReversalZ() == 1 && finder->ReversalDirection() == 0);
        // neighbour connection toll: filter 0 and a goal outside the city
        TripNode* edge = make((2u << 16) | (25u << 8) | 1u, 10.0f, n3);
        finder->SetGoal(edge);
        finder->SetTripDestinationFilter(0);
        finder->SetDestinationCapacityKind(1);
        finder->DoSuccessfulTrip();
        CHECK(finder->GetTripLength() == 9.0f + 5.0f);
        host.hasToll = false;
        finder->DoSuccessfulTrip();
        CHECK(finder->GetTripLength() == 9.0f);
        finder->SetDestinationCapacityKind(3);
        host.hasToll = true;
        finder->DoSuccessfulTrip();
        CHECK(finder->GetTripLength() == 9.0f);
        finder->SetRouteInfo(nullptr);
    }
    // --- FindPath over a road (pathfinder.md §4.4 - §4.15) ---
    {
        RoadHost roads;
        for (int x = 1; x <= 8; ++x) {
            roads.road[x][5] = true;
            roads.conn[x][5] = std::uint16_t((1u << (2 + 4 * 0)) | (1u << (0 + 4 * 2)));   // in from the west -> out east; in from the east -> out west
        }
        auto run = [&](RoadHost& host, int& result, std::vector<std::uint8_t>& route, float& length, int& ex, int& ez, bool& reversible) {
            cSC4PathFinder* pf = new cSC4PathFinder(&host);
            pf->AddRef();
            pf->Init();
            pf->SetTrafficDensity(25);
            pf->SetTripDestinationFilter(0);
            pf->ClearAllDestinationFlags();
            pf->SetDestinationFlag(1);
            pf->SetStartRect({0, 5, 0, 5});
            pf->ClearAllFlags();
            pf->ClearAllTravelTypeFlags();
            pf->SetTravelTypeFlag(0x2, true);
            pf->SetMaxTripLength(10.0f);
            result = pf->FindPath();
            std::uint32_t types = 0;
            pf->GetCompressedRoute(route, types);
            length = pf->GetTripLength();
            pf->GetEndCell(ex, ez);
            reversible = pf->WasTripReversible();
            CHECK(result != 1 || (types == 2 && pf->GetTrafficArrived() == 25 && pf->GetLastTravelType() == 1));
            pf->Release();
        };
        int result = 0, ex = 0, ez = 0;
        float length = 0;
        bool reversible = false;
        std::vector<std::uint8_t> route;
        run(roads, result, route, length, ex, ez, reversible);
        CHECK(result == 1 && ex == 9 && ez == 5);
        CHECK(length == 3.5f);   // seven steps (1 -> 8) at 0.5, the start node's cost (0) taken off
        // header: car at (1, 5); one run of seven east steps (code 2), four to a byte, low bits first
        const std::vector<std::uint8_t> expected{1, 1, 5, 0x41, 7, 0xaa, 0x2a};
        CHECK(route == expected);
        CHECK(reversible);
        // planted control: a gap in the road (no exit east at x = 5) leaves the destination unreachable
        RoadHost broken = roads;
        broken.conn[5][5] = std::uint16_t(1u << (0 + 4 * 2));
        run(broken, result, route, length, ex, ez, reversible);
        CHECK(result == 0 && route.empty());
        // a one-way road (east only) is not reversible
        RoadHost oneWay = roads;
        for (int x = 1; x <= 8; ++x) oneWay.conn[x][5] = std::uint16_t(1u << (2 + 4 * 0));
        run(oneWay, result, route, length, ex, ez, reversible);
        CHECK(result == 1 && !reversible);
    }

    // --- NAM.dll's commute loop patch (Windows 006d7ebe / 006d7ef0 / 006d79bf) ---
    {
        auto trial = [&](bool nam, SC4RectInt32& end, bool& poolGoal) {
            native::g_namSettingsHook = nam ? &NamTest : nullptr;
            NorthWestHost host;
            cSC4PathFinder* pf = new cSC4PathFinder(&host);
            pf->AddRef();
            pf->Init();
            pf->SetTripDestinationFilter(0);
            pf->ClearAllDestinationFlags();
            pf->SetDestinationFlag(1);
            pf->SetStartRect({-1, 2, -1, 2});
            end = {};
            const bool found = pf->FindNearestStandardDest();
            if (found) end = pf->EndRect();
            TripNode node;
            node.x = 0; node.z = -1; node.travelType = 1;
            poolGoal = pf->AtGoal(&node, false);
            pf->Release();
            native::g_namSettingsHook = nullptr;
        };
        SC4RectInt32 end{};
        bool poolGoal = false;
        trial(false, end, poolGoal);   // retail: the north neighbor's cell is the nearest standard destination and a goal
        CHECK(end.x0 == 0 && end.z0 == -1 && end.x1 == 0 && end.z1 == -1 && poolGoal);
        trial(true, end, poolGoal);    // NAM: the in-city lot, and the north neighbor's pool is no goal for a west trip
        CHECK(end.x0 == 6 && end.z0 == 6 && end.x1 == 6 && end.z1 == 6 && !poolGoal);
        g_nam.commuteLoop = false;     // NAM.ini EnableCommuteLoopPatch=false: retail again
        trial(true, end, poolGoal);
        CHECK(end.x0 == 0 && end.z0 == -1 && poolGoal);
        g_nam.commuteLoop = true;
    }

    // --- the ring scan over the map against the scan cell by cell: same nearest destination, with writes in between, starts inside
    // the city, on its edges and off the map on each side, destinations on the off-map border and in the corners. ---
    {
        std::uint32_t seed = 99;
        auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return int((seed >> 8) % std::uint32_t(n)); };
        int found = 0, border = 0, wrong = 0;
        for (const auto& [w, d] : {std::pair{40, 23}, std::pair{17, 64}}) {
            RingHost ring(w, d);
            cSC4PathFinder* pf = new cSC4PathFinder(&ring);
            pf->AddRef();
            pf->Init();
            pf->SetTripDestinationFilter(0);
            for (int step = 0; step < 6000; ++step) {
                // few destinations, so that the rings grow large; the border and its corners often
                for (int k = 0; k < 4; ++k) {
                    int x = rnd(w + 2) - 1, z = rnd(d + 2) - 1;
                    if (k == 3 && rnd(2)) (rnd(2) ? x : z) = -1;
                    else if (k == 3) { if (rnd(2)) x = w; else z = d; }
                    ring.SetDestinationByte(x, z, rnd(4) ? 0 : std::uint8_t(1 << rnd(4)));
                }
                if (step % 50 == 0)
                    for (int x = -1; x <= w; ++x)
                        for (int z = -1; z <= d; ++z) ring.SetDestinationByte(x, z, 0);
                SC4RectInt32 start;
                start.x0 = start.x1 = rnd(w);
                start.z0 = start.z1 = rnd(d);
                switch (rnd(8)) {
                    case 0: start.x0 = start.x1 = -1; break;
                    case 1: start.x0 = start.x1 = w; break;
                    case 2: start.z0 = start.z1 = -1; break;
                    case 3: start.z0 = start.z1 = d; break;
                    default: start.x1 = std::min(w - 1, start.x0 + rnd(4)); start.z1 = std::min(d - 1, start.z0 + rnd(4));
                }
                pf->ClearAllDestinationFlags();
                pf->SetDestinationFlag(std::uint8_t(1 + rnd(15)));
                pf->SetStartRect(start);
                auto scan = [&](bool flat, SC4RectInt32& end) {
                    ring.flat = flat;
                    pf->SetEndRect({-9, -9, -9, -9});
                    const bool result = pf->FindNearestStandardDest();
                    end = pf->EndRect();
                    return result;
                };
                SC4RectInt32 a{}, b{};
                const bool plain = scan(false, a), flat = scan(true, b);
                if (plain != flat || a.x0 != b.x0 || a.z0 != b.z0 || a.x1 != b.x1 || a.z1 != b.z1) ++wrong;
                found += plain;
                border += plain && (a.x0 < 0 || a.z0 < 0 || a.x0 == w || a.z0 == d);
            }
            pf->Release();
        }
        CHECK(found > 5000 && border > 200 && wrong == 0);
    }

    // --- the node map: the same node for the same key over growth and clears, narrow and 512-cell keys, in the old bucket order ---
    {
        TripNodeHashMap map;
        std::uint32_t seed = 5;
        auto rnd = [&](std::uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; };
        int wrong = 0;
        for (int round = 0; round < 6; ++round) {
            std::map<std::uint64_t, TripNode*> known;
            const int lookups = round % 2 ? 300 : 40000;
            for (int i = 0; i < lookups; ++i) {
                std::uint64_t key = (std::uint64_t(rnd(4)) << 24) | (std::uint64_t(rnd(9)) << 16);
                if (round < 3) key |= rnd(0x10000);
                else key |= (std::uint64_t(rnd(512)) << 32) | (std::uint64_t(rnd(512)) << 48);
                TripNode* n = map.GetNode(key);
                const auto [it, fresh] = known.emplace(key, n);
                if (it->second != n || n->key != key || (fresh && (n->cost != 0.0f || n->parent || n->heapIndex))) ++wrong;
                n->cost = 1.0f;
                n->parent = n;
                n->heapIndex = 7;
            }
            std::vector<TripNode*> order;
            map.ForEachBucketNode([&](TripNode* n) { order.push_back(n); });
            if (order.size() != known.size() || order != OldBucketOrder(map)) ++wrong;
            map.Clear();
        }
        CHECK(wrong == 0);
    }
    // --- the nearest-node fallback: among equally near nodes the one the old bucket walk met first ---
    {
        struct Streets : RoadHost {
            float extra[12][9] = {};
            bool CellNetwork(int n, int x, int z, float& inverse, std::uint8_t& type, float& cost) override {
                if (!RoadHost::CellNetwork(n, x, z, inverse, type, cost)) return false;
                cost = extra[x][z];
                return true;
            }
            bool LotAtCell(int, int, SC4RectInt32&, cISCPropertyHolder*& holder) override { holder = nullptr; return false; }
        };
        std::uint32_t seed = 77;
        auto rnd = [&](int n) { seed = seed * 1664525u + 1013904223u; return int((seed >> 8) % std::uint32_t(n)); };
        int fallbacks = 0, ties = 0, wrong = 0;
        for (int trial = 0; trial < 300; ++trial) {
            Streets city;
            for (int x = 0; x < 12; ++x)
                for (int z = 0; z < 9; ++z) {
                    city.road[x][z] = rnd(4) != 0;
                    city.conn[x][z] = 0xffff;
                    city.extra[x][z] = float(rnd(100)) * 0.01f;
                }
            cSC4PathFinder* pf = new cSC4PathFinder(&city);
            pf->AddRef();
            pf->Init();
            pf->SetTrafficDensity(25);
            pf->SetTripDestinationFilter(3);
            const int sx = rnd(12), sz = rnd(9), ex = rnd(12), ez = rnd(9);
            pf->SetStartRect({sx, sz, sx, sz});
            const SC4RectInt32 end{ex, ez, ex, ez};
            pf->SetEndRect(end);
            pf->SetFlag(2);
            pf->SetMaxTripLength(100.0f);
            std::deque<RouteData> route;
            pf->SetRouteInfo(&route);
            if (pf->FindPath() == 1 && pf->GetTrafficArrived() == 0) {
                ++fallbacks;
                auto nearest = [&](const std::vector<TripNode*>& nodes) {
                    TripNode* best = nullptr;
                    float bestDistance = 0;
                    for (TripNode* n : nodes) {
                        const float d = cSC4PathFinder::DistanceToRectangle(n->x, n->z, end);
                        if (!best || d < bestDistance) { best = n; bestDistance = d; }
                    }
                    return best;
                };
                std::vector<TripNode*> allocated;
                pf->Nodes().ForEachAllocated([&](TripNode* n) { allocated.push_back(n); });
                TripNode* expected = nearest(OldBucketOrder(pf->Nodes()));
                ties += nearest(allocated) != expected;   // another walk would have chosen another node
                TripNode* root = expected;
                bool same = true;
                std::size_t i = route.size();
                for (TripNode* n = expected; n; root = n, n = n->parent)
                    if (i-- == 0 || route[i].x != std::uint16_t(n->x) || route[i].z != std::uint16_t(n->z)) { same = false; break; }
                if (!same || i != 0 || pf->GetTripLength() != std::max(expected->cost - root->cost, 0.0f)) ++wrong;
            }
            pf->Release();
        }
        CHECK(fallbacks > 30 && ties > 20 && wrong == 0);
    }

    // --- realistic.parking ---
    {   // two places of work at one road cell, the cheaper one not the first side; a still cheaper one further on
        ParkHost city;
        for (int x = 1; x <= 8; ++x) city.road[{x, 4}] = 0;
        city.jobs = {{{2, 3}, 40}, {{2, 5}, 7}};
        city.Places(2, 3) = 36;
        city.Places(2, 5) = 24;
        const SC4RectInt32 start{0, 4, 0, 4};
        const ParkRun off(city, start, 0), two(city, start, 4);
        CHECK(off.result == 1 && off.x == 2 && off.z == 3 && off.length == 0.5f);
        CHECK(two.result == 1 && two.x == 2 && two.z == 5 && two.length == 2.5f && two.arrived == 7);
        city.jobs[{4, 3}] = 40;
        const ParkRun later(city, start, 4);
        CHECK(later.result == 1 && later.x == 4 && later.z == 3 && later.length == 1.5f && later.arrived == 25);
    }
    {   // the way found first is dear; a cheaper one, round by cells the estimate rates far off, reaches the same place later.
        // A second place, met after that, costs less than the first price of the first place but more than its new one.
        ParkHost city;
        city.weight = 10.0f;
        for (int x = 1; x <= 5; ++x) city.road[{x, 0}] = 0;
        for (int z = 1; z <= 6; ++z) city.road[{1, z}] = city.road[{3, z}] = 0;
        city.road[{2, 6}] = 0;
        city.road[{2, 0}] = 10.0f;
        city.road[{3, 7}] = 130.5f;
        city.jobs = {{{6, 0}, 40}, {{3, 8}, 40}};
        city.Places(6, 0) = 36;   // 1000 to park
        city.Places(3, 8) = 33;   // 875 to park
        const ParkRun off(city, {0, 0, 0, 0}, 0), on(city, {0, 0, 0, 0}, 1000, 2000);
        CHECK(off.result == 1 && off.length == 12.0f);
        CHECK(on.result == 1 && on.x == 6 && on.length == 1008.0f);   // not the second place at 1010
        CHECK(std::any_of(on.route.begin(), on.route.end(), [](const RouteData& c) { return c.x == 2 && c.z == 6; }));
        city.road[{3, 7}] = 126.5f;   // the second place at 1006
        const ParkRun cheaper(city, {0, 0, 0, 0}, 1000, 2000);
        CHECK(cheaper.result == 1 && cheaper.x == 3 && cheaper.length == 1006.0f);
    }
    {   // the trip limit holds for the way and the parking together
        ParkHost city;
        for (int x = 1; x <= 8; ++x) city.road[{x, 4}] = 0;
        city.jobs = {{{2, 3}, 40}};
        city.Places(2, 3) = 36;
        const SC4RectInt32 start{0, 4, 0, 4};
        const ParkRun under(city, start, 2, 2.5f), over(city, start, 2, 2.4f), off(city, start, 0, 2.4f);
        CHECK(under.result == 1 && under.length == 2.5f && !under.turnedDown);
        CHECK(over.result == 0 && over.turnedDown);
        CHECK(off.result == 1 && !off.turnedDown);
    }
    {   // a driver in from the neighbour parks; one out to a neighbour city does not
        ParkHost in;
        for (int x = 0; x <= 5; ++x) in.road[{x, 4}] = 0;
        in.table.places.assign(in.table.places.size(), 36.0f);
        in.jobs = {{{5, 3}, 40}};
        const ParkRun inOff(in, {-1, 4, -1, 4}, 0), inOn(in, {-1, 4, -1, 4}, 2);
        CHECK(inOff.result == 1 && inOn.result == 1 && inOn.length == inOff.length + 2.0f);
        ParkHost out = in;
        out.jobs = {{{-1, 4}, 40}};
        const ParkRun outOff(out, {6, 4, 6, 4}, 0), outOn(out, {6, 4, 6, 4}, 2);
        CHECK(outOff.result == 1 && outOn.result == 1 && outOn.x == -1 && outOn.length == outOff.length);
    }

    {   // the rest of a split group goes on with the search: the same end and way of travel as a fresh search, fewer nodes
        constexpr int kSize = 40;
        MixHost city;
        city.w = city.d = city.table.width = city.table.depth = kSize;
        city.table.places.assign(std::size_t(kSize) * kSize, 0.0f);
        std::mt19937 draw(3);
        for (int x = 0; x < kSize; ++x)
            for (int z = 0; z < kSize; ++z) {
                if (x % 4 == 0 || z % 4 == 0) city.road[{x, z}] = float(draw() % 4) * 0.05f;
                const bool centre = x >= 12 && x < 28 && z >= 12 && z < 28;
                city.Places(x, z) = centre ? 24.0f + float(draw() % 13) : float(draw() % 14);
            }
        for (int x = 1; x < kSize; x += 2)
            for (int z = 1; z < kSize; z += 4)
                if (draw() % 2 == 0) city.jobs[{x, z}] = 5 + draw() % 40;
        for (int x = 12; x <= 28; x += 4)
            for (int z = 14; z < 28; z += 4) city.garages.insert({x, z});
        cSC4PathFinder* finders[2] = {new cSC4PathFinder(&city), new cSC4PathFinder(&city)};
        for (cSC4PathFinder* pf : finders) { pf->AddRef(); pf->Init(); }
        int trips = 0, rests = 0, paying = 0, walked = 0, differ = 0, dearer = 0;
        std::uint64_t nodes[2] = {};   // of the rests: fresh, gone on with
        for (int home = 0; home < 300; ++home) {
            const int hx = 1 + int(draw() % (kSize - 2)), hz = 1 + int(draw() % (kSize - 2));
            std::uint32_t waiting = 5 + draw() % 50;
            for (bool rest = false; waiting > 0; rest = true) {
                int found[2] = {}, ex[2] = {}, ez[2] = {}, type[2] = {};
                float price[2] = {};
                for (int i = 0; i < 2; ++i) {   // 0: a fresh search; 1: the game's, which goes on for the rest
                    cSC4PathFinder& pf = *finders[i];
                    pf.ClearAllFlags();
                    if (i == 1 && rest) pf.SetFlag(4);
                    pf.ClearAllTravelTypeFlags();
                    pf.ClearAllDestinationFlags();
                    pf.SetDestinationFlag(1);
                    pf.SetTripDestinationFilter(0);
                    pf.SetTrafficDensity(waiting);
                    pf.SetStartRect({hx, hz, hx, hz});
                    pf.SetTravelTypeFlag(0x3, false);
                    pf.SetTravelTypeFlag(0x2, true);
                    pf.SetMaxTripLength(60.0f);
                    pf.SetParking(&city.table, 4.0f);
                    const std::uint64_t before = pf.NodesExpandedTotal();
                    found[i] = pf.FindPath();
                    if (rest) nodes[i] += pf.NodesExpandedTotal() - before;
                    if (found[i] != 1) continue;
                    pf.GetEndCell(ex[i], ez[i]);
                    type[i] = pf.GetLastTravelType();
                    price[i] = pf.GetTripLength();
                }
                ++trips;
                rests += rest;
                differ += found[0] != found[1] || ex[0] != ex[1] || ez[0] != ez[1] || type[0] != type[1];
                dearer += price[1] > price[0] + 0.001f;
                if (found[0] != 1) break;
                paying += city.table.Minutes(ex[0], ez[0], 4.0f) > 0;
                walked += type[0] == 0;
                const std::uint32_t taken = finders[0]->GetTrafficArrived();
                CHECK(taken > 0 && taken <= waiting);
                city.jobs[{ex[0], ez[0]}] -= taken;
                waiting -= taken;
            }
        }
        std::printf("split groups: %d trips, %d rests, %d paying, %d on foot, %d differ, %d dearer, nodes %llu fresh, %llu gone on\n", trips,
                    rests, paying, walked, differ, dearer, (unsigned long long)nodes[0], (unsigned long long)nodes[1]);
        CHECK(trips > 300 && rests > 50 && paying > 25 && walked > 10);
        CHECK(differ * 100 <= trips);   // no rule of its own: going on differs this rarely without parking too
        CHECK(nodes[1] * 2 < nodes[0]);
        for (cSC4PathFinder* pf : finders) pf->Release();
    }

    {   // a new target raises scores in the queue: a parking search still sees the lowest one; without parking, the original's order
        ParkHost city;
        for (const auto& cell : {std::pair{2, 2}, {7, 7}, {4, 2}, {2, 7}, {7, 2}}) city.road[cell] = 0;
        city.jobs = {{{2, 1}, 40}, {{7, 6}, 40}};
        city.Places(2, 1) = 36;   // 2.5 to park
        const auto build = [&](bool parks) {
            auto* pf = new cSC4PathFinder(&city);
            pf->AddRef();
            pf->Init();
            pf->SetNearRect({1, 1, 9, 9});   // no estimate: a node's score is its cost
            auto node = [&](int x, int z, float cost) {
                TripNode* n = pf->Nodes().GetNode(TripKey(1u << 16, x, z));
                n->cost = cost;
                n->score = 2.0f;
                n->inQueue = 1;
                return n;
            };
            TripNode *paying = node(2, 2, 1), *free = node(7, 7, 3), *parent = node(4, 2, 4), *b = node(2, 7, 5), *e = node(7, 2, 6);
            for (TripNode* n : {paying, parent, b, free, e}) pf->Queue().Push(n);   // `free` under `parent`
            if (parks) pf->SetParking(&city.table, 2.5f);
            return pf;
        };
        cSC4PathFinder* off = build(false);
        off->SetupDistanceTables();
        off->RecalculateNodeScores();
        for (const float score : {1.0f, 4.0f, 3.0f}) CHECK(off->Queue().Pop()->score == score);
        off->Release();
        cSC4PathFinder* on = build(true);   // the search goes on: the dear place first, then the free one, which is cheaper
        on->SetFlag(4);
        on->SetTrafficDensity(25);
        on->SetTripDestinationFilter(0);
        on->SetDestinationFlag(1);
        on->SetStartRect({5, 5, 5, 5});
        on->SetTravelTypeFlag(0x2, true);
        on->SetMaxTripLength(100.0f);
        int x = 0, z = 0;
        CHECK(on->FindPath() == 1);
        on->GetEndCell(x, z);
        CHECK(x == 7 && z == 6);
        on->Release();
    }

    // --- shutdown ---
    CHECK(finder->Shutdown() && !finder->Shutdown());
    CHECK(finder->GetLastTravelType() == 0);   // goal released
    finder->Release();   // refcount 1 -> deleted
    if (failures) { std::printf("sc4_pathfinder: %d failure(s)\n", failures); return 1; }
    std::printf("sc4_pathfinder OK\n");
    return 0;
}
