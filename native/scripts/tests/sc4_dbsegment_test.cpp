#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>
#include <unistd.h>

#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/cRZVariant.h"
#include "rz/nRZHash.h"
#include "sc4/DBSegment.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {
constexpr std::uint32_t kNodeClass = 0xaaaa0001;
constexpr std::uint32_t kLeafClass = 0xaaaa0002;
constexpr std::uint32_t kEarlyClass = 0xaaaa0000;   // sorts first: its record is written and closed before kNodeClass's

// A serializable with a value and an optional child reference written through the class-object layer.
class Node final : public cIGZSerializable {
public:
    explicit Node(std::uint32_t classId) : classId_(classId) {}
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == kGZIID_cIGZUnknown || iid == kGZIID_cIGZSerializable) {
            *out = static_cast<cIGZSerializable*>(this);
            AddRef();
            return true;
        }
        return false;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ > 1) return --refs_;
        delete this;
        return 0;
    }
    bool Write(cIGZOStream& s) const override {
        s.SetUint32(value);
        s.SetFloat32(weight);
        return SC4WriteGZSerializable(s, child) && !s.GetError();
    }
    bool Read(cIGZIStream& s) override {
        s.GetUint32(value);
        s.GetFloat32(weight);
        void* p = nullptr;
        if (!SC4ReadGZSerializable(s, kGZIID_cIGZSerializable, &p, false)) return false;
        child = static_cast<Node*>(static_cast<cIGZSerializable*>(p));
        return !s.GetError();
    }
    std::uint32_t GetGZCLSID() const override { return classId_; }

    std::uint32_t value = 0;
    float weight = 0;
    Node* child = nullptr;   // borrowed
private:
    std::uint32_t classId_;
    std::uint32_t refs_ = 0;
};

std::uint32_t g_created = 0;
std::uint32_t g_refused = 0;   // a class the factory cannot create
class Factory : public ISerializableFactory {
public:
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        if (classId == g_refused || (classId != kNodeClass && classId != kLeafClass && classId != kEarlyClass)) return nullptr;
        ++g_created;
        auto* n = new Node(classId);
        n->AddRef();
        return n;
    }
};
}  // namespace

int main() {
    {   // the save's checksum, eight bytes a step, against the plain bit-by-bit form for every length around a step
        std::vector<unsigned char> bytes(300);
        for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<unsigned char>(i * 37 + (i >> 3) * 11 + 5);
        bool same = true;
        for (std::uint32_t length = 0; length < bytes.size(); ++length) {
            std::uint32_t crc = 0xffffffffu;
            for (std::uint32_t i = 0; i < length; ++i) {
                crc ^= std::uint32_t(bytes[i]) << 24;
                for (int bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04c11db7u : 0u);
            }
            same = same && nRZHash::CRC32(bytes.data(), length) == crc;
        }
        CHECK(same);
    }
    Factory factory;
    SetSerializableFactory(&factory);
    std::string path = "/tmp/sc4_dbsegment_test_" + std::to_string(getpid()) + ".sc4";
    const cGZPersistResourceKey rootKey{0x10101010, 0x20202020, 7};

    std::uint32_t leafId = 0;
    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        CHECK(seg->Init());
        cRZString p(path.c_str());
        CHECK(seg->SetPath(p));
        CHECK(seg->Open(false, true));
        CHECK(seg->GetCOMSerializer()->GetMode() == 2);

        Node leaf(kLeafClass);
        leaf.AddRef();
        leaf.value = 0xbeef;
        leaf.weight = 0.5f;
        Node root(kNodeClass);
        root.AddRef();
        root.value = 1234;
        root.weight = 2.25f;
        root.child = &leaf;
        leafId = leaf.value;

        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(rootKey, &os, true));
        os->SetUint32(0x5ca1ab1e);
        CHECK(SC4WriteGZSerializable(*os, &root));
        CHECK(seg->CloseOStream(os));
        os->Release();
        CHECK(seg->Close());
        seg->Release();
    }
    CHECK(access(path.c_str(), F_OK) == 0);

    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        seg->Init();
        cRZString p(path.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(true, false));
        CHECK(seg->GetCOMSerializer()->GetMode() == 1);

        // The leaf's class record holds one object as the Windows build writes it (0x005d3de0): size, CRC, a 32-bit id, then
        // value, weight and the null child as a 32-bit id 0 = 24 bytes (64-bit ids, the Mac build's, would make 32).
        CHECK(seg->AsIGZPersistDBSegment()->GetRecordSize(cGZPersistResourceKey{kLeafClass, kClassObjectGroup, 0}) == 24);
        CHECK(seg->LoadClassObjects(0x41));   // class table + every class's objects, created via the factory
        CHECK(g_created == 2);
        cISC4DBSegmentIStream* is = nullptr;
        CHECK(seg->OpenIStream(rootKey, &is));
        cRZAutoRefCount<cRZVariant> version(new cRZVariant(0x41u));   // the game hands the loading stream the save version (AppCity.cpp)
        is->SetUserData(version.get());
        std::uint32_t magic = 0;
        is->GetUint32(magic);
        CHECK(magic == 0x5ca1ab1e);
        void* raw = nullptr;
        CHECK(SC4ReadGZSerializable(*is, kGZIID_cIGZSerializable, &raw, false));
        auto* root = static_cast<Node*>(static_cast<cIGZSerializable*>(raw));
        CHECK(root && root->GetGZCLSID() == kNodeClass);
        CHECK(seg->CloseIStream(is));
        is->Release();

        CHECK(root->value == 1234 && root->weight == 2.25f);
        CHECK(root->child && root->child->GetGZCLSID() == kLeafClass);
        CHECK(root->child->value == leafId && root->child->weight == 0.5f);
        CHECK(g_created == 2);   // references resolved to the already-created objects
        CHECK(!seg->LoadClassObjects(0x41));  // only once
        if (root && root->child) root->child->Release();   // Read() took a reference to the child
        if (root) root->Release();
        CHECK(seg->Close());
        seg->Release();
    }
    unlink(path.c_str());

    // A late object (prop pox, PLAN 11): a kNodeClass object's Write refers to a kEarlyClass object nobody registered before,
    // after the kEarlyClass record (40 objects, compressed: over 50 bytes) was written and closed. The save's next round
    // reopens that record to append the late object; the original game's writer takes the same path (Windows 0x005d3de0,
    // objects registered while writing land in a later round). Every object must load back, the late one included.
    const std::string latePath = path + ".late";
    g_created = 0;
    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        CHECK(seg->Init());
        cRZString p(latePath.c_str());
        CHECK(seg->SetPath(p));
        CHECK(seg->Open(false, true));
        std::vector<Node*> early;
        for (std::uint32_t i = 0; i < 40; ++i) {
            early.push_back(new Node(kEarlyClass));
            early.back()->AddRef();
            early.back()->value = 0x1000 + i;
        }
        Node* late = new Node(kEarlyClass);
        late->AddRef();
        late->value = 0x7777;
        Node* holder = new Node(kNodeClass);
        holder->AddRef();
        holder->value = 99;
        holder->child = late;   // registered only when holder is written, in the save's first round
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(rootKey, &os, true));
        for (Node* n : early) CHECK(SC4WriteGZSerializable(*os, n));
        CHECK(SC4WriteGZSerializable(*os, holder));
        CHECK(seg->CloseOStream(os));
        os->Release();
        CHECK(seg->Close());
        seg->Release();
        for (Node* n : early) n->Release();
        late->Release();
        holder->Release();
    }
    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        seg->Init();
        cRZString p(latePath.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(true, false));
        const cGZPersistResourceKey earlyKey{kEarlyClass, kClassObjectGroup, 0};
        CHECK(seg->GetRecordCompressed(earlyKey));
        CHECK(seg->AsIGZPersistDBSegment()->GetRecordSize(earlyKey) == 41 * 24);   // 40 + the late one, each 24 bytes
        CHECK(seg->LoadClassObjects(0x41));
        CHECK(g_created == 42);
        cISC4DBSegmentIStream* is = nullptr;
        CHECK(seg->OpenIStream(rootKey, &is));
        cRZAutoRefCount<cRZVariant> version(new cRZVariant(0x41u));
        is->SetUserData(version.get());
        bool valuesOk = true;
        std::vector<Node*> read;
        for (std::uint32_t i = 0; i < 41; ++i) {
            void* raw = nullptr;
            if (!SC4ReadGZSerializable(*is, kGZIID_cIGZSerializable, &raw, false)) { valuesOk = false; break; }
            read.push_back(static_cast<Node*>(static_cast<cIGZSerializable*>(raw)));
        }
        for (std::uint32_t i = 0; i < 40 && i < read.size(); ++i) valuesOk = valuesOk && read[i]->value == 0x1000 + i;
        CHECK(valuesOk);
        Node* holder = read.size() == 41 ? read[40] : nullptr;
        CHECK(holder && holder->value == 99 && holder->child && holder->child->value == 0x7777);
        CHECK(seg->CloseIStream(is));
        is->Release();
        if (holder && holder->child) holder->child->Release();
        for (Node* n : read) n->Release();
        CHECK(seg->Close());
        seg->Release();
    }
    unlink(latePath.c_str());

    // A class the factory cannot create, as the original (Windows 0x005d38d0): the city is refused only when no good object
    // of a later class follows it.
    const std::string lostPath = path + ".lost";
    {
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        CHECK(seg->Init());
        cRZString p(lostPath.c_str());
        CHECK(seg->SetPath(p));
        CHECK(seg->Open(false, true));
        Node* low = new Node(kNodeClass);
        low->AddRef();
        Node* high = new Node(kLeafClass);
        high->AddRef();
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(rootKey, &os, true));
        CHECK(SC4WriteGZSerializable(*os, low));
        CHECK(SC4WriteGZSerializable(*os, high));
        CHECK(seg->CloseOStream(os));
        os->Release();
        CHECK(seg->Close());
        seg->Release();
        low->Release();
        high->Release();
    }
    for (const std::uint32_t refused : {kNodeClass, kLeafClass}) {
        g_refused = refused;
        g_created = 0;
        cSC4DBSegment* seg = new cSC4DBSegment();
        seg->AddRef();
        seg->Init();
        cRZString p(lostPath.c_str());
        seg->SetPath(p);
        CHECK(seg->Open(true, false));
        CHECK(seg->LoadClassObjects(0x41) == (refused == kNodeClass));
        CHECK(g_created == 1);   // the other class's object is there
        CHECK(seg->Close());
        seg->Release();
    }
    g_refused = 0;
    unlink(lostPath.c_str());
    std::printf(failures ? "FAILED (%d)\n" : "PASS sc4_dbsegment\n", failures);
    return failures != 0;
}
