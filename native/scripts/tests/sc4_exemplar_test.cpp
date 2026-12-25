#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#include <unistd.h>

#include "gz/cGZDBSegmentPackedFile.h"
#include "gz/cGZPersistResourceManager.h"
#include "rz/cRZString.h"
#include "sc4/DBSegment.h"
#include "sc4/Exemplar.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

static void RoundTrip(bool text) {
    const std::string path = "/tmp/sc4_exemplar_test_" + std::to_string(getpid()) + (text ? "_t.sc4" : "_b.sc4");
    const cGZPersistResourceKey key{kResourceTypeExemplar, 0xdead0001, 0x1};
    cSCResExemplarFactory factory;
    factory.SetWriteMode(text);
    {
        auto* seg = new cGZDBSegmentPackedFile();
        seg->AddRef();
        seg->Init();
        cRZString p(path.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(false, true));
        seg->EnableCompressionForAllRecords(false);   // the header is patched in the file below
        cIGZPersistDBRecord* raw = nullptr;
        CHECK(seg->CreateNewRecord(key, &raw));
        void* serial = nullptr;
        CHECK(raw->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &serial));
        auto* record = static_cast<cIGZPersistDBSerialRecord*>(serial);
        void* made = nullptr;
        CHECK(factory.CreateInstance(kResourceTypeExemplar, kGZIID_cIGZPersistResource, &made));
        auto* resource = static_cast<cIGZPersistResource*>(made);
        resource->SetKey(key);
        void* raw2 = nullptr;
        CHECK(resource->QueryInterface(kGZIID_cISCResExemplar, &raw2));
        auto* ex = static_cast<cSCResExemplar*>(static_cast<cISCResExemplar*>(raw2));
        auto* a = new cSCProperty(0x10); a->AddRef(); a->GetPropertyValue()->SetValUint32(0x21);
        auto* b = new cSCProperty(0x20); b->AddRef(); { cRZString s("Hello"); a->GetPropertyValue(); b->GetPropertyValue()->SetValString(s); }
        auto* c = new cSCProperty(0x30); c->AddRef(); { float f[2] = {1.5f, 2.0f}; c->GetPropertyValue()->RefFloat32(f, 2); }
        ex->AddProperty(a, false); ex->AddProperty(b, false); ex->AddProperty(c, false);
        a->Release(); b->Release(); c->Release();
        CHECK(factory.SerialWrite(*resource, *record));
        ex->Release();
        resource->Release();
        record->Release();
        CHECK(seg->CloseRecord(raw));
        raw->Release();
        CHECK(seg->Close());
        seg->Release();
    }
    {
        // the header's version tail is not checked, only the family (Windows 0x0067f1e0 compares four bytes): a record
        // written as "EQZB1###" ("EQZT1###") still reads with "EQZB2###" ("EQZT2###")
        std::FILE* f = std::fopen(path.c_str(), "r+b");
        CHECK(f != nullptr);
        if (f) {
            std::vector<char> bytes;
            for (int ch; (ch = std::fgetc(f)) != EOF;) bytes.push_back(static_cast<char>(ch));
            const std::string all(bytes.begin(), bytes.end());
            const std::size_t at = all.find(text ? "EQZT1###" : "EQZB1###");
            CHECK(at != std::string::npos);
            if (at != std::string::npos) {
                std::fseek(f, static_cast<long>(at + 4), SEEK_SET);
                std::fputc('2', f);
            }
            std::fclose(f);
        }
    }
    {
        auto* seg = new cGZDBSegmentPackedFile();
        seg->AddRef();
        seg->Init();
        cRZString p(path.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(true, false));
        cIGZPersistDBRecord* raw = nullptr;
        CHECK(seg->OpenRecord(key, &raw, 1));
        void* serial = nullptr;
        CHECK(raw->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &serial));
        auto* record = static_cast<cIGZPersistDBSerialRecord*>(serial);
        void* made = nullptr;
        CHECK(factory.CreateInstance(kResourceTypeExemplar, kGZIID_cIGZPersistResource, &made));
        auto* resource = static_cast<cIGZPersistResource*>(made);
        resource->SetKey(key);
        CHECK(factory.SerialRead(*resource, *record));
        void* raw2 = nullptr;
        CHECK(resource->QueryInterface(kGZIID_cISCResExemplar, &raw2));
        auto* ex = static_cast<cSCResExemplar*>(static_cast<cISCResExemplar*>(raw2));
        CHECK(ex->HasProperty(0x10) && ex->HasProperty(0x20) && ex->HasProperty(0x30));
        std::uint32_t u = 0;
        if (cISCProperty* pr = ex->GetProperty(0x10)) pr->GetPropertyValue()->GetValUint32(u);
        CHECK(u == 0x21);
        if (cISCProperty* pr = ex->GetProperty(0x20)) {
            cRZString s;
            pr->GetPropertyValue()->GetValString(s);
            CHECK(std::string(s.ToChar()) == "Hello");
        }
        if (cISCProperty* pr = ex->GetProperty(0x30)) {
            CHECK(pr->GetPropertyValue()->GetCount() == 2);
            CHECK(pr->GetPropertyValue()->RefFloat32()[0] == 1.5f);
        }
        ex->Release();
        resource->Release();
        record->Release();
        seg->CloseRecord(raw);
        raw->Release();
        seg->Close();
        seg->Release();
    }
    unlink(path.c_str());
}

// Two threads load exemplars that inherit one cached cohort's properties, one of them a resource (OCB-P5 N11): each thread counts the
// cohort's properties, which the thread check watches.
static void TwoThreads() {
    const std::string path = "/tmp/sc4_exemplar_test_" + std::to_string(getpid()) + "_2.sc4";
    const cGZPersistResourceKey cohortKey{kResourceTypeCohort, 1, 1}, blobKey{kGZResourceTypeBinary, 1, 2}, first{kResourceTypeExemplar, 1, 16};
    constexpr std::uint32_t kExemplars = 40;
    auto* manager = new cGZPersistResourceManager();
    manager->AddRef();
    SetPersistResourceManagerService(manager);
    auto* exemplars = new cSCResExemplarFactory();
    auto* cohorts = new cSCResExemplarCohortFactory();
    exemplars->SetWriteMode(false);
    cohorts->SetWriteMode(false);
    manager->RegisterObjectFactory(1, kResourceTypeExemplar, exemplars);
    manager->RegisterObjectFactory(2, kResourceTypeCohort, cohorts);
    manager->RegisterObjectFactory(3, kGZResourceTypeBinary, new cGZPersistBinaryResourceFactory());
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
        CHECK(manager->GetNewResource(blobKey, kGZIID_cIGZPersistResource, &raw, 0, nullptr));
        auto* blob = static_cast<cIGZPersistResource*>(raw);
        CHECK(blob->QueryInterface(kGZIID_cIGZPersistBinaryResource, &raw));
        CHECK(static_cast<cIGZPersistBinaryResource*>(raw)->SetData("blob", 4));   // an empty record would not read
        static_cast<cIGZPersistBinaryResource*>(raw)->Release();
        CHECK(manager->GetNewResource(cohortKey, kGZIID_cISCResExemplarCohort, &raw, 0, nullptr));
        auto* cohort = static_cast<cISCResExemplarCohort*>(raw);
        auto* number = new cSCProperty(0x10);
        number->AddRef();
        number->GetPropertyValue()->SetValUint32(0x21);
        auto* object = new cSCResProperty();
        object->AddRef();
        object->SetPropertyID(0x20);
        object->SetPropertyKey(blobKey);
        CHECK(object->SetPropertyValue(blob));
        cohort->AsISCPropertyHolder()->AddProperty(number, false);
        cohort->AsISCPropertyHolder()->AddProperty(object, false);
        CHECK(manager->Save(blobKey, *seg) && manager->Save(cohortKey, *seg));
        for (std::uint32_t i = 0; i < kExemplars; ++i) {
            const cGZPersistResourceKey key{first.type, first.group, first.instance + i};
            CHECK(manager->GetNewResource(key, kGZIID_cISCResExemplar, &raw, 0, nullptr));
            auto* exemplar = static_cast<cISCResExemplar*>(raw);
            exemplar->SetCohort(cohort, false);
            CHECK(manager->Save(key, *seg));
            exemplar->Release();
        }
        number->Release();
        object->Release();
        cohort->Release();
        blob->Release();
        close(seg);
    }
    auto* seg = open(false);
    std::atomic<int> bad{0};
    const auto load = [&](std::uint32_t from) {
        for (std::uint32_t n = 0; n < 4 * kExemplars; ++n) {
            void* raw = nullptr;
            if (!manager->GetResource({first.type, first.group, first.instance + (from + n) % kExemplars}, kGZIID_cISCResExemplar, &raw, 0, nullptr)) { ++bad; continue; }
            auto* exemplar = static_cast<cISCResExemplar*>(raw);
            std::uint32_t number = 0;
            cISCProperty* a = exemplar->AsISCPropertyHolder()->GetProperty(0x10);
            cISCProperty* b = exemplar->AsISCPropertyHolder()->GetProperty(0x20);
            if (!a || !a->GetPropertyValue()->GetValUint32(number) || number != 0x21 || !b || !b->GetPropertyValue()->RefIGZUnknown()) ++bad;
            exemplar->Release();
            if (from == 0 && n % 16 == 15) manager->ForceGarbageCollection();   // the city's owner collects
        }
    };
    std::thread other(load, kExemplars / 2);
    load(0);
    other.join();
    CHECK(bad == 0);
    close(seg);
    manager->Shutdown();
    SetPersistResourceManagerService(nullptr);
    manager->Release();
    unlink(path.c_str());
}

// A cohort that counts how often it is compacted.
struct CountedCohort final : cISCResExemplarCohort {
    cSCPropertyHolder properties;
    int compacted = 0;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool Write(cIGZOStream&) const override { return false; }
    bool Read(cIGZIStream&) override { return false; }
    std::uint32_t GetGZCLSID() const override { return 0; }
    cISCResExemplarCohort* GetParent() override { return nullptr; }
    void SetParent(cISCResExemplarCohort*, bool) override {}
    cISCPropertyHolder* AsISCPropertyHolder() override { return &properties; }
    bool IsPropertyLocal(std::uint32_t) override { return false; }
    bool GetKey(cGZPersistResourceKey&) override { return false; }
    bool SetKey(const cGZPersistResourceKey&) override { return false; }
    void CompactProperties() override { ++compacted; }
    void GenerateCachedMap() override {}
};

// A load finishes its own object and leaves the shared parent alone: another thread may be reading it.
static void ParentsStay() {
    CountedCohort cohort;
    auto* exemplar = new cSCResExemplar();
    exemplar->AddRef();
    exemplar->SetCohort(&cohort, false);
    exemplar->CompactProperties();
    auto* child = new cSCResExemplarCohort();
    child->AddRef();
    child->SetParent(&cohort, false);
    child->CompactProperties();
    CHECK(cohort.compacted == 0);
    exemplar->Release();
    child->Release();
}

int main() {
    ParentsStay();
    TwoThreads();
    RoundTrip(false);
    RoundTrip(true);
    std::puts(failures ? "sc4_exemplar: FAILED" : "sc4_exemplar: ok");
    return failures != 0;
}
