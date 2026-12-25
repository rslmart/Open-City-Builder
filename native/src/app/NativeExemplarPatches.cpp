#include "app/NativeExemplarPatches.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>

#include "gz/cGZPersistResourceKeyList.h"
#include "gz/cGZPersistResourceManager.h"
#include "gz/cIGZPersistResourceKeyList.h"
#include "gz/cIGZVariant.h"
#include "sc4/AppResources.h"
#include "sc4/Exemplar.h"
#include "sc4/SCProperty.h"
#include "sc4/ServiceLocator.h"

namespace native {

namespace {

constexpr std::uint32_t kCohortType = 0x05342861;
constexpr std::uint32_t kPatchGroup = 0xb03697d1;
constexpr std::uint32_t kPatchTargets = 0x0062e78a;
constexpr std::uint32_t kExemplarName = 0x20;

PatchTargets g_targets;
bool g_ready = false;     // every segment is registered (the end of the resource set-up)
bool g_scanned = false;   // the scan has begun: at the first exemplar load after that (the cohort factory is not up any sooner)
std::atomic<bool> g_scanDone{false};   // ... and is done: the targets do not change any more
// Held over the scan: a second thread waits until the targets are whole. Recursive: an exemplar that the scan itself loads sees the targets
// so far. The outermost lock of all: a load holds none of the manager's when it gets here.
std::recursive_mutex g_scanMutex;

void Report(const char* what, const cGZPersistResourceKey& key) {
    std::fprintf(stderr, "exemplar patches: %s: %08x %08x %08x\n", what, key.type, key.group, key.instance);
}

// Every patch cohort in the resource list's order; its targets join the table.
void Scan() {
    g_scanned = true;
    g_targets.clear();
    cIGZPersistResourceManager* manager = SL::RM();
    if (!manager) return;
    cGZPersistResourceKeyFilterByTypeAndGroup filter(kCohortType, kPatchGroup);
    filter.AddRef();
    cIGZPersistResourceKeyList* keys = nullptr;
    if (!manager->GetAvailableResourceList(&keys, &filter) || !keys) {
        if (keys) keys->Release();
        return;
    }
    std::set<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t>> seen;
    std::uint32_t patches = 0;
    for (std::uint32_t i = 0; i < keys->Size(); ++i) {
        const cGZPersistResourceKey* key = keys->GetKey(i);
        if (!key || !seen.insert({key->type, key->group, key->instance}).second) continue;   // one key, one patch
        sc4::cISCResExemplarCohort* cohort = nullptr;
        if (!manager->GetResource(*key, sc4::kGZIID_cISCResExemplarCohort, reinterpret_cast<void**>(&cohort), 0, nullptr) || !cohort) {
            Report("not a valid cohort", *key);
            continue;
        }
        const sc4::cISCProperty* property = cohort->AsISCPropertyHolder()->GetProperty(kPatchTargets);
        const cIGZVariant* value = property ? property->GetPropertyValue() : nullptr;
        if (!value) {
            // a cohort in the group without targets patches nothing (the reference skips it silently)
        } else if (value->GetType() != (cIGZVariant::kTypeUint32 | cIGZVariant::kTypeArrayFlag)) {
            Report("the targets property must be a uint32 list", *key);
        } else if (value->GetCount() % 2 != 0) {
            Report("the targets property must hold group, instance pairs", *key);
        } else if (value->GetCount() > 0) {
            const std::uint32_t* ids = value->RefUint32();
            for (std::uint32_t k = 0; k + 1 < value->GetCount(); k += 2)
                g_targets[{ids[k], ids[k + 1]}].push_back({key->type, key->group, key->instance});
            ++patches;
        }
        cohort->Release();
    }
    keys->Release();
    if (patches || std::getenv("SC4_DEBUG"))
        std::fprintf(stderr, "exemplar patches: %u patches target %zu exemplars\n", patches, g_targets.size());
}

struct AddContext {
    void (*add)(sc4::cISCProperty*, void*);
    void* context;
};

void AddOne(sc4::cISCProperty* property, void* context) {
    const std::uint32_t id = property->GetPropertyID();
    if (id == kPatchTargets || id == kExemplarName) return;
    auto* c = static_cast<AddContext*>(context);
    c->add(property, c->context);
}

void Apply(const cGZPersistResourceKey& key, void (*add)(sc4::cISCProperty*, void*), void* context) {
    if (key.type != sc4::kResourceTypeExemplar || !g_ready) return;
    if (!g_scanDone.load(std::memory_order_acquire)) {
        const std::lock_guard<std::recursive_mutex> guard(g_scanMutex);
        if (!g_scanned) {
            Scan();
            g_scanDone.store(true, std::memory_order_release);
        }
    }
    if (g_targets.empty()) return;
    const auto it = g_targets.find({key.group, key.instance});
    if (it == g_targets.end()) return;
    cIGZPersistResourceManager* manager = SL::RM();
    if (!manager) return;
    AddContext c{add, context};
    for (const auto& [type, group, instance] : it->second) {
        const cGZPersistResourceKey patchKey{type, group, instance};
        sc4::cISCResExemplarCohort* cohort = nullptr;
        if (!manager->GetResource(patchKey, sc4::kGZIID_cISCResExemplarCohort, reinterpret_cast<void**>(&cohort), 0, nullptr) || !cohort)
            continue;
        cohort->AsISCPropertyHolder()->EnumProperties(&AddOne, &c);
        cohort->Release();
        if (std::getenv("SC4_DEBUG"))
            std::fprintf(stderr, "exemplar patches: %08x %08x patched by %08x\n", key.group, key.instance, instance);
    }
}

}  // namespace

void InstallExemplarPatches() {
    g_resourcesReadyHook = [] { g_ready = true; g_scanned = false; g_scanDone = false; };
    sc4::g_exemplarPatchHook = &Apply;
}

const PatchTargets& ExemplarPatchTargets() { return g_targets; }

}  // namespace native
