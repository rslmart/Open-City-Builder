// The kit runner's `cars`: the vehicle manager's traffic automata (read-only). How many follow a network path, the states,
// behaviors and populate layers they are in, why a path-less one has none, and a few samples (the same automata on every
// call) with their network piece, path key, path index and position, so successive calls show them advancing.
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <vector>

#include "app/NativeAutomataViews.h"
#include "sc4/AutomataManager.h"
#include "sc4/Automaton.h"
#include "sc4/PathInfo.h"
#include "sc4/TrafficAutomataManager.h"
#include "sc4/TrafficAutomaton.h"
#include "sc4/Vehicle.h"

namespace native {
sc4::cSC4AutomataManager* NativeAutomataManagerForGroup(std::uint32_t group);   // app/NativeAutomataManagerHost.cpp

namespace {
using namespace sc4;

std::vector<cSC4TrafficAutomaton*> g_samples;   // followed across calls; only dereferenced while still held

bool OnPath(cSC4TrafficAutomaton* a) { return a->CurrentPath() && !a->CurrentPath()->empty() && a->GetNetworkOccupant(); }
}  // namespace

void NativeFollowCar(const float* at) {
    cSC4AutomataManager* const manager = NativeAutomataManagerForGroup(0x4000);
    IAutomataAutomaton* nearest = nullptr;
    float least = 1e9f;
    if (at && manager)
        for (IAutomataAutomaton* view : manager->Automata()) {
            const auto* a = view ? dynamic_cast<cSC4TrafficAutomaton*>(AutomatonOf(view)) : nullptr;
            if (!a || !(a->GetCurrentSpeed() > 0.0f) || a->CheckAutomataFlag(kAutomataFlagMarkedForRemove)) continue;
            const float away = std::hypot(a->Position().x - at[0], a->Position().z - at[2]);
            if (away < least) least = away, nearest = view;
        }
    if (manager) manager->SetCameraFollow(nearest);
    if (nearest) std::printf("follow: a car %.0f m away\n", static_cast<double>(least));
    else std::printf("follow: none\n");
}

void NativeCarReport(int samples) {
    cSC4AutomataManager* manager = NativeAutomataManagerForGroup(0x4000);   // the vehicles' base group
    if (!manager) {
        std::printf("cars: no manager\n");
        return;
    }
    std::vector<cSC4TrafficAutomaton*> held;
    for (IAutomataAutomaton* view : manager->Automata())
        if (auto* a = view ? dynamic_cast<cSC4TrafficAutomaton*>(AutomatonOf(view)) : nullptr) held.push_back(a);
    int saved = 0;
    int total = 0, onPath = 0, moving = 0, movingOnPath = 0, ignorePaths = 0, noOccupant = 0, occupantNoPath = 0, removing = 0;
    std::map<int, std::pair<int, int>> byState, byLayer;               // id -> (all, on a path)
    std::map<std::uint32_t, std::pair<int, int>> byGroup;
    for (cSC4TrafficAutomaton* a : held) {
        ++total;
        saved += a->IsSavedFlagSet();
        const bool path = OnPath(a);
        const bool isMoving = a->GetCurrentSpeed() > 0.0f;
        onPath += path;
        moving += isMoving;
        movingOnPath += isMoving && path;
        if (a->CheckAutomataFlag(kAutomataFlagMarkedForRemove)) ++removing;
        if (!path) {
            if (a->CheckAutomataFlag(kAutomataFlagIgnorePaths)) ++ignorePaths;
            else if (!a->GetNetworkOccupant()) ++noOccupant;
            else ++occupantNoPath;
        }
        const tAutomataState* state = a->GetState();
        auto& s = byState[state ? static_cast<int>(state->stateType) : -1];
        ++s.first;
        s.second += path;
        auto& l = byLayer[static_cast<int>(a->PopulateLayer())];
        ++l.first;
        l.second += path;
        auto& g = byGroup[a->AutomataGroupId()];
        ++g.first;
        g.second += path;
    }
    std::printf("cars: %d traffic automata, %d on a path; %d moving, %d of them on a path; without a path: %d ignore-paths, %d no network piece, "
                "%d piece but no path; %d marked for removal; %d loaded from the save\n",
                total, onPath, moving, movingOnPath, ignorePaths, noOccupant, occupantNoPath, removing, saved);
    std::printf("cars: states");
    for (auto& [id, n] : byState) std::printf(" %d:%d/%d", id, n.second, n.first);
    std::printf("\ncars: layers");
    for (auto& [id, n] : byLayer) std::printf(" %d:%d/%d", id, n.second, n.first);
    std::printf("\ncars: groups");
    for (auto& [id, n] : byGroup) std::printf(" 0x%x:%d/%d", id, n.second, n.first);
    std::printf("\n");
    // the response list (DispatchResponseAutomata entries waiting for UpdateResponseList) and the new-residence probability
    if (auto* traffic = dynamic_cast<cSC4TrafficAutomataManager*>(manager)) {
        std::printf("cars: responses %u pending (new-residence probability %.3f)", traffic->DispatchResponseCount(), AutomataTuning().f21a00);
        for (const auto& r : traffic->Responses())
            std::printf("; group 0x%x count %u forced %d path type %u retries %u time left %.0f", r.group, r.count, r.forced ? 1 : 0, r.pathType,
                        r.retries, r.timeLeft);
        std::printf("\n");
    }
    // The samples: keep the ones still held, refill with on-path automata (then any) up to `samples`.
    g_samples.erase(std::remove_if(g_samples.begin(), g_samples.end(),
                                   [&](cSC4TrafficAutomaton* a) { return std::find(held.begin(), held.end(), a) == held.end(); }),
                    g_samples.end());
    for (int pass = 0; pass < 2; ++pass)
        for (cSC4TrafficAutomaton* a : held) {
            if (static_cast<int>(g_samples.size()) >= samples) break;
            if (pass == 0 && !OnPath(a)) continue;
            if (std::find(g_samples.begin(), g_samples.end(), a) == g_samples.end()) g_samples.push_back(a);
        }
    for (cSC4TrafficAutomaton* a : g_samples) {
        float p[3] = {0, 0, 0};
        a->GetPosition(p);
        const tAutomataState* state = a->GetState();
        const std::vector<cS3DVector3>* path = a->CurrentPath();
        std::printf("cars: sample %p group 0x%x layer %u state %d behavior 0x%x at (%.1f, %.1f, %.1f) speed %.4f piece %p key 0x%08x index %u/%zu",
                    static_cast<const void*>(a), a->AutomataGroupId(), a->PopulateLayer(), state ? static_cast<int>(state->stateType) : -1,
                    a->GetBehavior(), p[0], p[1], p[2], a->GetCurrentSpeed(), static_cast<void*>(a->GetNetworkOccupant()), a->GetPathKey(),
                    a->PathIndex(), path ? path->size() : 0u);
        if (path && !path->empty())
            std::printf(" path (%.1f, %.1f)->(%.1f, %.1f)", path->front().x, path->front().z, path->back().x, path->back().z);
        {   // the leader chain: each car this one waits behind, until none, a repeat (a loop) or 12 steps
            std::vector<const cSC4TrafficAutomaton*> chain{a};
            const cSC4TrafficAutomaton* at = a;
            bool loop = false;
            while (chain.size() < 13) {
                const cSC4TrafficAutomaton* next = dynamic_cast<const cSC4TrafficAutomaton*>(at->GetLeader());
                if (!next) break;
                if (std::find(chain.begin(), chain.end(), next) != chain.end()) { loop = true; break; }
                chain.push_back(next);
                at = next;
            }
            float gap = -1.0f;
            if (chain.size() > 1) {
                float q[3] = {0, 0, 0};
                const_cast<cSC4TrafficAutomaton*>(chain[1])->GetPosition(q);
                gap = std::sqrt((q[0] - p[0]) * (q[0] - p[0]) + (q[2] - p[2]) * (q[2] - p[2]));
            }
            std::printf(" leader %p gap %.1f safe %.1f radius %.1f chain %zu%s",
                        chain.size() > 1 ? static_cast<const void*>(chain[1]) : nullptr, gap, a->GetSafeDistance(), a->GetRadius(),
                        chain.size() - 1, loop ? " LOOP" : "");
            if (chain.size() > 1) {
                float q[3] = {0, 0, 0};
                auto* leader = const_cast<cSC4TrafficAutomaton*>(chain[1]);
                leader->GetPosition(q);
                const cS3DVector3& o1 = a->Orientation();
                const cS3DVector3& o2 = leader->Orientation();
                std::printf(" leaderAt (%.1f, %.1f) dir (%.2f, %.2f) leaderDir (%.2f, %.2f) leaderPiece %p", q[0], q[2], o1.x, o1.z, o2.x, o2.z,
                            static_cast<void*>(leader->GetNetworkOccupant()));
            }
        }
        const cS3DVector3& d = a->GetDispatchDestination();
        std::printf(" dest (%.1f, %.1f) occupant flags 0x%x saved %d init %d self %d reached %d flags 0x%x\n", d.x, d.z, a->GetFlags(), a->IsSavedFlagSet() ? 1 : 0, a->IsInitialized() ? 1 : 0,
                    a->GetSelfControlling() ? 1 : 0, a->GetReachedDestination() ? 1 : 0, static_cast<unsigned>(a->AutomataFlags()));
    }
}

}  // namespace native
