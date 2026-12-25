// Exemplar patches (app/NativeExemplarPatches.cpp): the scan at the first exemplar load runs once, and an exemplar that another thread
// loads meanwhile is patched like any other (OCB-P5 N11).
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <unistd.h>

#include "app/NativeExemplarPatches.h"
#include "gz/cGZDBSegmentPackedFile.h"
#include "rz/cRZString.h"
#include "sc4/AppResources.h"
#include "sc4/DBSegment.h"
#include "sc4/Exemplar.h"
#include "sc4/SCProperty.h"
#include "sc4/ServiceLocator.h"
#include "waiting_factory.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace SL { cIGZPersistResourceManager* RM() { return sc4::PersistResourceManagerService(); } }

using namespace sc4;

int main() {
    const std::string path = "/tmp/app_nativeexemplarpatches_" + std::to_string(getpid()) + ".sc4";
    // the patch holds a resource whose factory waits: the scan stands still in the middle, with no lock of the manager held
    const cGZPersistResourceKey slow{kWaitingType, 1, 1}, patchKey{kResourceTypeCohort, 0xb03697d1, 1}, one{kResourceTypeExemplar, 2, 1},
        two{kResourceTypeExemplar, 2, 2}, three{kResourceTypeExemplar, 2, 3};
    auto* manager = new cGZPersistResourceManager();
    manager->AddRef();
    SetPersistResourceManagerService(manager);
    auto* exemplars = new cSCResExemplarFactory();
    auto* cohorts = new cSCResExemplarCohortFactory();
    auto* waiting = new WaitingFactory();
    exemplars->SetWriteMode(false);
    cohorts->SetWriteMode(false);
    manager->RegisterObjectFactory(1, kResourceTypeExemplar, exemplars);
    manager->RegisterObjectFactory(2, kResourceTypeCohort, cohorts);
    manager->RegisterObjectFactory(3, kWaitingType, waiting);
    const auto open = [&](bool write) {
        auto* seg = new cGZDBSegmentPackedFile();
        seg->AddRef();
        seg->Init();
        cRZString p(path.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(!write, write));
        manager->RegisterDBSegment(*seg);
        return seg;
    };
    const auto close = [&](cGZDBSegmentPackedFile* seg) {
        manager->ForceGarbageCollection();
        manager->UnregisterDBSegment(*seg);
        CHECK(seg->Close());
        seg->Release();
    };
    {
        auto* seg = open(true);
        void* raw = nullptr;
        CHECK(manager->GetNewResource(slow, kGZIID_cIGZPersistResource, &raw, 0, nullptr));
        auto* blob = static_cast<cIGZPersistResource*>(raw);
        CHECK(manager->GetNewResource(patchKey, kGZIID_cISCResExemplarCohort, &raw, 0, nullptr));
        auto* patch = static_cast<cISCResExemplarCohort*>(raw);
        auto* targets = new cSCProperty(0x0062e78a);
        targets->AddRef();
        std::uint32_t ids[] = {one.group, one.instance, two.group, two.instance};
        targets->GetPropertyValue()->RefUint32(ids, 4);
        auto* number = new cSCProperty(0x10);
        number->AddRef();
        number->GetPropertyValue()->SetValUint32(7);
        auto* object = new cSCResProperty();
        object->AddRef();
        object->SetPropertyID(0x30);
        object->SetPropertyKey(slow);
        CHECK(object->SetPropertyValue(blob));
        for (cISCProperty* property : {static_cast<cISCProperty*>(targets), static_cast<cISCProperty*>(number), static_cast<cISCProperty*>(object)})
            patch->AsISCPropertyHolder()->AddProperty(property, false);
        CHECK(manager->Save(slow, *seg) && manager->Save(patchKey, *seg));
        for (const auto& key : {one, two, three}) {
            CHECK(manager->GetNewResource(key, kGZIID_cIGZPersistResource, &raw, 0, nullptr) && manager->Save(key, *seg));
            static_cast<cIGZUnknown*>(raw)->Release();
        }
        targets->Release();
        number->Release();
        object->Release();
        patch->Release();
        blob->Release();
        close(seg);
    }

    auto* seg = open(false);
    std::atomic<int> reads{0};
    std::atomic<bool> go{false};
    waiting->onRead = [&](const cGZPersistResourceKey&) { if (reads++ == 0) CHECK(WaitUntil([&] { return go.load(); })); };
    native::InstallExemplarPatches();
    g_resourcesReadyHook();
    const auto patched = [&](const cGZPersistResourceKey& key) {
        void* raw = nullptr;
        if (!manager->GetResource(key, kGZIID_cISCResExemplar, &raw, 0, nullptr)) return false;
        auto* exemplar = static_cast<cISCResExemplar*>(raw);
        cISCProperty* property = exemplar->AsISCPropertyHolder()->GetProperty(0x10);
        std::uint32_t value = 0;
        const bool is = property && property->GetPropertyValue()->GetValUint32(value) && value == 7;
        exemplar->Release();
        return is;
    };
    bool first = false, second = false;
    std::atomic<bool> secondDone{false};
    std::thread a([&] { first = patched(one); });
    CHECK(WaitUntil([&] { return reads == 1; }));   // the scan stands in the middle of the patch
    std::thread b([&] { second = patched(two); secondDone = true; });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    CHECK(!secondDone);   // the second exemplar waits for the whole table
    go = true;
    a.join();
    b.join();
    CHECK(first && second && !patched(three));
    CHECK(reads == 1 && native::ExemplarPatchTargets().size() == 2);   // one scan

    close(seg);
    waiting->onRead = nullptr;
    manager->Shutdown();
    SetPersistResourceManagerService(nullptr);
    manager->Release();
    unlink(path.c_str());
    CHECK(WaitingBlob::alive == 0);
    std::puts(failures ? "app_nativeexemplarpatches: FAILED" : "app_nativeexemplarpatches: ok");
    return failures != 0;
}
