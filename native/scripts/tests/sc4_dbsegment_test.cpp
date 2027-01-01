#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>

#include "jobs/ParallelRunner.h"
#include "rz/cRZAutoRefCount.h"
#include "rz/cRZString.h"
#include "rz/cRZVariant.h"
#include "rz/nRZHash.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "sc4/CellKey.h"
#include "sc4/DBSegment.h"

// Large pieces of memory asked for by other threads than the main one: from the g_mostLarge-th on they are refused. With g_ownToo it is one
// piece only, the g_mostLarge-th, whoever asks.
static std::atomic<int> g_large{0}, g_mostLarge{INT_MAX};
static std::thread::id g_main;
static bool g_ownToo = false;
void* operator new(std::size_t bytes) {
    if (bytes > 1000000 && (g_ownToo ? g_large++ == g_mostLarge : std::this_thread::get_id() != g_main && g_large++ >= g_mostLarge)) throw std::bad_alloc();
    if (void* const p = std::malloc(bytes ? bytes : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t bytes) { return operator new(bytes); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace sc4;

namespace {
constexpr std::uint32_t kNodeClass = 0xaaaa0001;
constexpr std::uint32_t kLeafClass = 0xaaaa0002;
constexpr std::uint32_t kEarlyClass = 0xaaaa0000;   // sorts first: its record is written and closed before kNodeClass's

constexpr std::uint32_t kReadsNo = 0xbad;   // the value of an object whose Read says no, with nothing wrong in the stream
std::uint32_t g_readSum = 0;   // of the values that were read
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
        ++writes;
        if (ownRecord) {   // as the terrain and the water do; its class is met in a later round too, and the record is written again
            std::uint32_t bytes[100] = {value, value};
            cIGZPersistDBSegment* segment = static_cast<cISC4DBSegmentOStream&>(s).GetSegment()->AsIGZPersistDBSegment();
            if (!segment->WriteRecord({0x30303030, 1, classId_}, bytes, sizeof bytes)) return false;
        }
        for (const Node* n : more) SC4WriteGZSerializable(s, n);
        for (std::uint32_t i = 0; i < words; ++i) s.SetUint32(i * 2654435761u + value);
        if (!text.empty()) {
            s.SetRZCharStr(text.c_str());
            static_cast<cISC4DBSegmentOStream&>(s).WriteVariant(cRZVariant(cRZString(text.c_str())));
            s.SetVoid(text.data(), static_cast<std::uint32_t>(text.size()));
        }
        if (ownField) static_cast<cISC4DBSegmentOStream&>(s).GetRecord()->SetFieldUint32(ownField);
        if (unreadable) return static_cast<cISC4DBSegmentOStream&>(s).GetRecord()->SeekRelative(4);
        return (SC4WriteGZSerializable(s, child) && !s.GetError() && !fails) || blind;
    }
    bool Read(cIGZIStream& s) override {
        s.GetUint32(value);
        s.GetFloat32(weight);
        g_readSum += value;
        if (value == kReadsNo) return false;
        void* p = nullptr;
        if (!SC4ReadGZSerializable(s, kGZIID_cIGZSerializable, &p, false)) return false;
        child = static_cast<Node*>(static_cast<cIGZSerializable*>(p));
        return !s.GetError();
    }
    std::uint32_t GetGZCLSID() const override { return classId_; }

    std::uint32_t value = 0;
    float weight = 0;
    Node* child = nullptr;   // borrowed
    std::vector<const Node*> more;   // borrowed, null ones too: written before the child, never read back
    bool fails = false;              // its Write says no when all is written
    bool blind = false;              // its Write says yes, also when the stream has an error, as a grid's does
    bool ownRecord = false;
    std::uint32_t words = 0;         // then so many numbers,
    std::string text;                // this in three forms,
    std::uint32_t ownField = 0;      // and this through the record itself
    bool unreadable = false;         // it ends behind what it wrote: what lies between cannot be read back
    mutable int writes = 0;
    std::uint32_t Refs() const { return refs_; }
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

// The checksum as the original counts it, one byte at a time.
std::uint32_t PlainCRC32(const unsigned char* data, std::size_t length) {
    std::uint32_t crc = 0xffffffffu;
    for (; length != 0; --length, ++data) {
        crc ^= std::uint32_t(*data) << 24;
        for (int bit = 0; bit < 8; ++bit) crc = (crc & 0x80000000u) ? (crc << 1) ^ 0x04c11db7u : crc << 1;
    }
    return crc;
}

void TestChecksum() {
    std::vector<std::uint32_t> lengths{249999};
    for (std::uint32_t n = 0; n <= 70; ++n) lengths.push_back(n);
    for (const std::uint32_t n : lengths)
        for (std::uint32_t skip = 0; skip < 4; ++skip) {   // every alignment; the block ends with the data: a read behind it is an address error
            const std::unique_ptr<unsigned char[]> block(new unsigned char[skip + n]);
            for (std::uint32_t i = 0; i < skip + n; ++i) block[i] = static_cast<unsigned char>((i * 2654435761u) >> 23);
            CHECK(nRZHash::CRC32(block.get() + skip, n) == PlainCRC32(block.get() + skip, n));
        }
}

using Nodes = std::vector<std::unique_ptr<Node>>;
// Objects referred to several times, before and after they were written; a class met only while a higher one is written, and one met again
// after its record was closed (three rounds); objects whose Write fails, one of them after it named a new object; null references.
// The roots are written, then all that they name.
Nodes SaveGraph(cSC4DBSegment& seg, bool ownRecords) {
    Nodes nodes;
    const auto make = [&](std::uint32_t classId) {
        nodes.push_back(std::make_unique<Node>(classId));
        Node* n = nodes.back().get();
        n->AddRef();
        n->value = static_cast<std::uint32_t>(nodes.size()) * 0x01010101u;
        n->weight = static_cast<float>(nodes.size()) * 0.75f;
        n->ownRecord = ownRecords;
        return n;
    };
    std::vector<const Node*> roots;
    for (int i = 0; i < 60; ++i) {
        Node* node = make(i % 3 ? kNodeClass : kLeafClass);
        roots.push_back(node);
        if (i % 4 == 0) node->more.push_back(nullptr);
        if (i > 5) node->more.push_back(roots[static_cast<std::size_t>(i) / 2]);   // named before
        if (i % 5 == 0) {   // the class is the one being written, and names another of it in turn; or it comes later in this round
            node->child = make(kLeafClass);
            node->child->child = make(kLeafClass);
        }
        if (i % 7 == 0) {                                                          // a lower class: the next round
            Node* early = make(kEarlyClass);
            node->more.push_back(early);
            node->more.push_back(early);
            early->child = make(kNodeClass);                                       // its record was written in the first round
            early->child->child = make(i % 2 ? kEarlyClass : kLeafClass);          // the third round, or this one
            early->child->more.push_back(roots[0]);                                // written long ago
        }
        node->fails = i % 11 == 3;
    }
    make(kLeafClass);   // nobody names it: not written
    cISC4DBSegmentOStream* os = nullptr;
    CHECK(seg.OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
    for (const Node* n : roots) CHECK(SC4WriteGZSerializable(*os, n));
    CHECK(SC4WriteGZSerializable(*os, nullptr) && SC4WriteGZSerializable(*os, roots[9]));
    CHECK(seg.CloseOStream(os));
    os->Release();
    CHECK(seg.SaveClassObjects());
    for (const auto& n : nodes) CHECK(n->writes == (n == nodes.back() ? 0 : 1));
    return nodes;
}

// A file, which goes, without its two dates.
std::vector<unsigned char> TakeFile(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    std::vector<unsigned char> bytes{std::istreambuf_iterator<char>(file), {}};
    unlink(path.c_str());
    CHECK(bytes.size() > 0x60);
    if (bytes.size() > 0x60) std::fill(bytes.begin() + 0x18, bytes.begin() + 0x20, 0);   // created, modified
    return bytes;
}

// The bytes of a save are the same as before its collecting was made cheaper: the checksum below is that of the file which commit 34a47740
// wrote for this graph.
void TestSameFile(const std::string& path) {
    {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        const Nodes nodes = SaveGraph(*seg, false);
        CHECK(seg->Close());
    }
    const std::vector<unsigned char> bytes = TakeFile(path);
    const std::uint32_t sum = PlainCRC32(bytes.data(), bytes.size());
    CHECK(bytes.size() == 2703 && sum == 0xe61f5886u);
    if (failures) std::printf("the file: %zu bytes, checksum %08x\n", bytes.size(), sum);
}

struct FullDisk {   // while it lives no file gets larger than 2.5 MB
    rlimit was{};
    void (*handler)(int) = std::signal(SIGXFSZ, SIG_IGN);
    FullDisk() {
        CHECK(getrlimit(RLIMIT_FSIZE, &was) == 0);
        const rlimit low{2500000, was.rlim_max};
        CHECK(setrlimit(RLIMIT_FSIZE, &low) == 0);
    }
    ~FullDisk() {
        CHECK(setrlimit(RLIMIT_FSIZE, &was) == 0);
        std::signal(SIGXFSZ, handler);
    }
};

// What a save collects in blocks of 1 MB is the file that writing each number to its record made: size and checksum are those of the file which
// commit 03601968 wrote for these objects. full: on a full disk the save says so.
void TestBlocks(const std::string& path) {
    constexpr std::uint32_t kBlock = 1 << 20, kEmpty = 24;   // an object without words
    struct Made { std::uint32_t classId, bytes; bool fails; std::uint32_t text, ownField; };
    const std::vector<Made> list{
        {kEarlyClass, 900000, false, 0, 0}, {kEarlyClass, 1060000, true, 0, 0},   // refused, larger than a block, and the record stays below 2,000,000
        {kEarlyClass, 700000, false, 0, 0}, {kEarlyClass, 700000, false, 0, 0},   // over what it left, past the 2,000,000: a temporary file
        {kEarlyClass, 1300000, false, 0, 0}, {kEarlyClass, 3000000, true, 0, 0}, {kEarlyClass, 40, false, 0, 0},   // the last one's bytes stay behind this
        {kNodeClass, 1000, false, 0, 0}, {kNodeClass, kBlock - 1000, false, 0, 0},   // the block is full to the last byte
        {kNodeClass, kBlock - 100, false, 0, 0}, {kNodeClass, 40, false, 90, 0},     // a text over its end
        {kNodeClass, kBlock - 32, false, 90, 0},                                     // and in an object that is larger than a block by it
        {kNodeClass, kBlock - 1000, false, 0, 0}, {kNodeClass, 5000, true, 0, 0}, {kNodeClass, 40, false, 0, 0},   // refused over its end, a short one last
        {kLeafClass, 400, false, 0, 0}, {kLeafClass, 400, false, 30, 77}, {kLeafClass, 60, false, 0, 0}, {kLeafClass, 400, true, 0, 0}};
    std::vector<std::unique_ptr<Node>> nodes;
    for (const Made& made : list) {
        nodes.push_back(std::make_unique<Node>(made.classId));
        Node& n = *nodes.back();
        n.AddRef();
        n.value = static_cast<std::uint32_t>(nodes.size());
        n.words = (made.bytes - kEmpty) / 4;
        n.fails = made.fails;
        n.text = std::string(made.text, 'x');
        n.ownField = made.ownField;
    }
    for (const bool full : {false, true}) {
        if (full)   // without those larger than a block: they are read back for their checksum, which notices by itself
            for (const auto& n : nodes)
                if (n->words > kBlock / 4 - 20) n->words = 0;
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
        for (const auto& n : nodes) CHECK(SC4WriteGZSerializable(*os, n.get()));
        CHECK(seg->CloseOStream(os));
        os->Release();
        std::optional<FullDisk> disk;
        if (full) disk.emplace();
        CHECK(seg->SaveClassObjects() == !full);
        CHECK(seg->Close() == !full);
        disk.reset();
        if (full) { unlink(path.c_str()); break; }
        const std::vector<unsigned char> bytes = TakeFile(path);
        const std::uint32_t sum = PlainCRC32(bytes.data(), bytes.size());
        CHECK(bytes.size() == 10800201 && sum == 0xe1942fa8u);
        if (failures) std::printf("the blocks: %zu bytes, checksum %08x\n", bytes.size(), sum);
    }
}

// Three objects fill a block each to its last byte. The fourth's first number finds no room, and the disk refuses the third: the fourth has
// nothing in the block, though its Write says yes. The save fails, and the block is not touched behind its end (the address check).
void TestFullAtHeader(const std::string& path) {
    cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
    CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
    std::vector<std::unique_ptr<Node>> nodes;
    cISC4DBSegmentOStream* os = nullptr;
    CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
    for (int i = 0; i < 4; ++i) {
        nodes.push_back(std::make_unique<Node>(kNodeClass));
        nodes.back()->AddRef();
        nodes.back()->words = i < 3 ? ((1 << 20) - 24) / 4 : 0;
        nodes.back()->blind = i == 3;
        CHECK(SC4WriteGZSerializable(*os, nodes.back().get()));
    }
    CHECK(seg->CloseOStream(os));
    os->Release();
    {
        const FullDisk disk;
        CHECK(!seg->SaveClassObjects() && nodes.back()->writes == 1);
        CHECK(!seg->Close());
    }
    unlink(path.c_str());
}

// An object that cannot be read back for its checksum fails the save.
void TestUnreadable(const std::string& path) {
    for (const bool unreadable : {false, true}) {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        Node node(kNodeClass);
        node.AddRef();
        node.unreadable = unreadable;
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true) && SC4WriteGZSerializable(*os, &node) && seg->CloseOStream(os));
        os->Release();
        CHECK(seg->SaveClassObjects() == !unreadable && node.writes == 1);
        seg->Close();
        TakeFile(path);
    }
}

int g_passes = 0;   // compressing on several threads
std::size_t g_threads = 0;
// The save that lets the city go on: its bytes are collected with the writes held, then the objects are let go, change and die, and another
// thread writes. The file is the one that a save which writes as it collects makes, and nothing is compressed while the city stands.
void TestHeld(const std::string& path) {
    jobs::SetParallelRunner([](std::size_t chunks, void (*run)(void*, std::size_t), void* context) {
        ++g_passes;
        g_threads = chunks;
        for (std::size_t i = 0; i < chunks; ++i) run(context, i);
    });
    std::vector<unsigned char> files[2];
    for (const bool hold : {false, true}) {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true) && (!hold || seg->HoldWrites()));
        g_passes = 0;
        Nodes nodes = SaveGraph(*seg, true);
        CHECK((g_passes == 0) == hold);
        if (hold) {
            CHECK(seg->LetGo());
            for (const auto& n : nodes) {
                CHECK(n->Refs() == 1);   // this test's own
                n->value = 0xdeadbeef;
            }
            nodes.clear();
            bool wrote = false;
            std::thread([&] { wrote = seg->WriteHeld() && seg->Close(); }).join();
            CHECK(wrote && g_passes == 1 && g_threads == 4);
        } else CHECK(seg->Close());
        files[hold] = TakeFile(path);
    }
    CHECK(files[0] == files[1]);
    jobs::SetParallelRunner(nullptr);
}

// The records of a file: the class records as plain lists, whichever way they were saved.
std::map<std::uint32_t, std::vector<std::uint8_t>> Lists(const std::string& path, bool packed) {
    std::map<std::uint32_t, std::vector<std::uint8_t>> lists;
    cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
    cRZAutoRefCount<cGZPersistResourceKeyList> keys(new cGZPersistResourceKeyList());
    CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(true, false) && seg->GetResourceKeyList(*keys));
    for (std::uint32_t k = 0; k < keys->Size(); ++k) {
        const cGZPersistResourceKey key = *keys->GetKey(k);
        std::vector<std::uint8_t> record, list;
        CHECK(SC4ReadBinaryRecord(seg.get(), key, record, UINT32_MAX));
        std::string error;
        if (packed && key.group == kClassObjectGroup && key.type != kClassTableType) {
            CHECK(UnpackObjectList(record.data(), record.size(), UINT32_MAX, list, error));
            record.swap(list);
        }
        lists[key.type ^ key.group] = record;
    }
    return lists;
}

// A packed save has the lists of a plain one: refused objects, which leave no trace, but for what the last of a plain list leaves behind its
// end; objects met late, which go to the end of a class that was already written; objects larger than the block, and than a packed one.
void TestPackedSave(const std::string& path) {
    for (const bool graph : {true, false})
        for (const bool byNumber : {false, true}) {
            std::map<std::uint32_t, std::vector<std::uint8_t>> lists[2];
            for (const bool packed : {false, true}) {
                cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
                CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true) && seg->HoldWrites());
                seg->PackLists(packed);
                g_saveNumberByNumber = byNumber;
                Nodes nodes;
                if (graph) nodes = SaveGraph(*seg, true);
                else {
                    cISC4DBSegmentOStream* os = nullptr;
                    CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
                    for (const std::uint32_t bytes : {100u, 1300000u, 3000000u, 40u, 9000000u, 1048576u, 60u}) {
                        nodes.push_back(std::make_unique<Node>(kNodeClass));
                        nodes.back()->AddRef();
                        nodes.back()->value = bytes;
                        nodes.back()->words = bytes / 4;
                        nodes.back()->fails = bytes == 3000000;
                        nodes.back()->ownField = bytes == 60 ? 77 : 0;   // through the record itself
                        CHECK(SC4WriteGZSerializable(*os, nodes.back().get()));
                    }
                    CHECK(seg->CloseOStream(os));
                    os->Release();
                    CHECK(seg->SaveClassObjects());
                }
                g_saveNumberByNumber = false;
                CHECK(seg->WriteHeld() && seg->Close());
                lists[packed] = Lists(path, packed);
                unlink(path.c_str());
            }
            CHECK(lists[0].size() == lists[1].size() && lists[0].size() > 2);
            for (auto& [type, plain] : lists[0]) {
                const std::vector<std::uint8_t>& packed = lists[1][type];
                if (type == (kClassTableType ^ kClassObjectGroup)) {   // the same but for the counts: a packed save leaves the refused ones out
                    CHECK(packed.size() == plain.size() && std::equal(packed.begin(), packed.begin() + 12, plain.begin()));
                    std::uint32_t objects = 0, sum = 0;
                    std::memcpy(&objects, packed.data() + 8, 4);
                    for (std::size_t at = 12; at + 8 <= packed.size(); at += 8) {
                        std::uint32_t count = 0;
                        std::memcpy(&count, packed.data() + at + 4, 4);
                        sum += count;
                        CHECK(std::equal(packed.begin() + static_cast<std::ptrdiff_t>(at), packed.begin() + static_cast<std::ptrdiff_t>(at) + 4, plain.begin() + static_cast<std::ptrdiff_t>(at)));
                    }
                    CHECK(sum == objects);
                    continue;
                }
                std::uint32_t behind = 1;   // a refused object at the end of a plain list: it has no size
                if (plain.size() >= packed.size() + 4) std::memcpy(&behind, plain.data() + packed.size(), 4);
                CHECK(!packed.empty() && (packed.size() == plain.size() || behind == 0));
                CHECK(packed.size() <= plain.size() && std::equal(packed.begin(), packed.end(), plain.begin()));
            }
        }
}

// A packed save with refused objects loads, one of them named by another object, and so does one with a class of which all were refused; the
// table counts what is there. An object whose Read says no is passed over, as in a plain save.
void TestPackedRefusals(const std::string& path) {
    Nodes nodes;
    {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        seg->PackLists(true);
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
        for (std::uint32_t i = 0; i < 9; ++i) {   // 0..3 and 8: a mixed class, 1 and 2 refused; 4..6: all refused; 7 comes after both
            nodes.push_back(std::make_unique<Node>(i < 4 || i == 8 ? kNodeClass : i < 7 ? kEarlyClass : kLeafClass));
            nodes.back()->AddRef();
            nodes.back()->value = i == 3 ? kReadsNo : 100 + i;
            nodes.back()->fails = i == 1 || i == 2 || (i >= 4 && i < 7);
            CHECK(SC4WriteGZSerializable(*os, nodes.back().get()));
        }
        nodes[7]->child = nodes[1].get();
        CHECK(seg->CloseOStream(os));
        os->Release();
        CHECK(seg->SaveClassObjects() && seg->Close());
    }
    cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
    std::vector<std::uint8_t> table;
    CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(true, false));
    CHECK(SC4ReadBinaryRecord(seg.get(), {kClassTableType, kClassObjectGroup, 0}, table, 1000) && table.size() == 36);
    std::uint32_t counts[9] = {};
    std::memcpy(counts, table.data(), std::min(table.size(), sizeof counts));
    CHECK(counts[1] == 3 && counts[2] == 4 && counts[4] == 0 && counts[6] == 3 && counts[8] == 1);
    SetCityLoadRefused(false);
    g_created = g_readSum = 0;
    CHECK(seg->LoadClassObjects(kPackedWideVersion) && CityLoadFault().empty());
    CHECK(g_created == 5 && g_readSum == 100 + kReadsNo + 108 + 107);   // the four, and an empty one for the one that 7 names
    cISC4DBSegmentIStream* is = nullptr;
    CHECK(seg->OpenIStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &is));
    cRZAutoRefCount<cRZVariant> version(new cRZVariant(kPackedWideVersion));
    is->SetUserData(version.get());
    for (int i = 0; i < 9; ++i) {   // each reference is answered, those to refused ones too
        void* raw = nullptr;
        CHECK(SC4ReadGZSerializable(*is, kGZIID_cIGZSerializable, &raw, false) && raw);
        auto* node = static_cast<Node*>(static_cast<cIGZSerializable*>(raw));
        if (node && node->child) node->child->Release();   // Read's reference
        if (node) node->Release();
    }
    CHECK(seg->CloseIStream(is));
    is->Release();
    CHECK(seg->Close());
    unlink(path.c_str());
}

// Helpers pack the blocks while the objects are collected: the file is the one that a thread alone makes, with any number of them, for a class
// that goes on in a later round too. A save in which a helper finds no memory, or that breaks off while helpers have blocks of it, says no,
// and has none of them left when it does: objects, segment and pool go at once (the address and thread checks).
void TestPackedHelpers(const std::string& path) {
    const auto save = [&](bool breaksOff) {
        Nodes nodes;
        const auto make = [&](std::uint32_t classId, std::uint32_t words) {
            nodes.push_back(std::make_unique<Node>(classId));
            nodes.back()->AddRef();
            nodes.back()->value = static_cast<std::uint32_t>(nodes.size());
            nodes.back()->words = words;
            return nodes.back().get();
        };
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        seg->PackLists(true);
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
        for (int i = 0; i < 48; ++i) {   // four to a block; one of three pieces; every eighth names one of a lower class, and that one of this
            Node* const node = make(kNodeClass, i == 20 ? 2300000 : 240000);
            if (i % 8 == 0) (node->child = make(kEarlyClass, 240000))->child = make(kNodeClass, 200000);
            node->unreadable = breaksOff && i == 40;
            CHECK(SC4WriteGZSerializable(*os, node));
        }
        CHECK(seg->CloseOStream(os));
        os->Release();
        const bool saved = seg->SaveClassObjects();
        return seg->Close() && saved;
    };
    CHECK(save(false));
    const std::vector<unsigned char> alone = TakeFile(path);
    g_ownToo = true;   // the thread that collects finds no memory itself: for a block or for a list
    for (const int first : {1, 8, 20}) {
        g_mostLarge = g_large + first;
        CHECK(!save(false));
        g_mostLarge = INT_MAX;
        unlink(path.c_str());
    }
    g_ownToo = false;
    for (const std::size_t helpers : {1u, 2u, 6u})
        for (int round = 0; round < 3; ++round) {
            jobs::JobSystem pool(helpers);
            jobs::SetParallelPool(&pool);
            CHECK(save(false) && TakeFile(path) == alone);
            g_mostLarge = round == 0 ? g_large + 3 : INT_MAX;   // the second block of a helper
            CHECK(!save(round != 0));
            g_mostLarge = INT_MAX;
            unlink(path.c_str());   // the next one is to begin a file
            jobs::SetParallelPool(nullptr);
        }
}

// A packed save loads back; a damaged one is refused, and the reason names the class and the block; a full disk fails the save.
void TestPackedLoad(const std::string& path) {
    std::uint32_t sum = 0;
    const auto save = [&] {
        Nodes nodes;
        sum = 0;
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(false, true));
        seg->PackLists(true);
        cISC4DBSegmentOStream* os = nullptr;
        CHECK(seg->OpenOStream(cGZPersistResourceKey{0x10101010, 0x20202020, 7}, &os, true));
        for (std::uint32_t i = 0; i < 300; ++i) {   // three blocks and more of whole objects; one object of two pieces between small ones
            nodes.push_back(std::make_unique<Node>(i < 295 ? kNodeClass : kLeafClass));
            nodes.back()->AddRef();
            nodes.back()->value = 1000 + i;
            nodes.back()->more.push_back(nullptr);   // the child that Read finds
            nodes.back()->words = i < 295 ? 10000 : i == 297 ? 1500000 : 5;
            sum += 1000 + i;
            CHECK(SC4WriteGZSerializable(*os, nodes.back().get()));
        }
        CHECK(seg->CloseOStream(os));
        os->Release();
        const bool saved = seg->SaveClassObjects();
        return seg->Close() && saved;
    };
    const auto load = [&] {
        g_created = g_readSum = 0;
        SetCityLoadRefused(false);
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        const bool ok = seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(true, false) && seg->LoadClassObjects(kPackedWideVersion);
        seg->Close();
        return ok;
    };
    const cGZPersistResourceKey list{kNodeClass, kClassObjectGroup, 0}, table{kClassTableType, kClassObjectGroup, 0};
    const auto change = [&](const cGZPersistResourceKey& key, const std::function<void(std::vector<std::uint8_t>&)>& edit) {
        cRZAutoRefCount<cSC4DBSegment> seg(new cSC4DBSegment());
        std::vector<std::uint8_t> record;
        CHECK(seg->Init() && seg->SetPath(cRZString(path.c_str())) && seg->Open(true, true) && SC4ReadBinaryRecord(seg.get(), key, record, UINT32_MAX));
        edit(record);
        CHECK(seg->WriteRecord(key, record.data(), static_cast<std::uint32_t>(record.size())) && seg->Close());
    };
    const auto refused = [&](const char* why) { return !load() && CityLoadFault().find(why) != std::string::npos; };
    CHECK(save() && load() && CityLoadFault().empty() && g_created == 300 && g_readSum == sum);
    g_ownToo = true;
    g_mostLarge = g_large + 2;   // (the record's own bytes are asked for first)
    CHECK(refused("there is not enough memory"));
    g_mostLarge = INT_MAX;
    g_ownToo = false;
    change(list, [](auto& record) { record.resize(record.size() - 100); });
    CHECK(refused("class aaaa0001: the packed list has no end") && g_created <= 5);   // nothing of it was used
    CHECK(save());
    change(list, [](auto& record) { record[record.size() / 2] ^= 1; });
    CHECK(refused("class aaaa0001: block 1: damaged") && g_created <= 99 + 5);   // the objects of block 0 and of the other class
    CHECK(save());
    change(list, [](auto& record) { record[19] = 0x7f; });   // the first block's size is 2 GB
    CHECK(refused("class aaaa0001: block 0: its header is not the one in the index"));
    CHECK(save());
    change(table, [](auto& record) { ++record[16]; });   // one more object of the first class
    CHECK(refused("the class table is damaged") && g_created == 0);
    CHECK(save());
    change(table, [](auto& record) { --record[4]; });   // a class less: its list would not be missed
    CHECK(refused("the class table is damaged") && g_created == 0);
    CHECK(save());
    CHECK(truncate(path.c_str(), 1000000) == 0 && !load());
    {
        const FullDisk disk;
        CHECK(!save());
    }
    unlink(path.c_str());
}
}  // namespace

int main() {
    g_main = std::this_thread::get_id();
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
    TestChecksum();
    TestSameFile(path + ".same");
    TestBlocks(path + ".same");
    TestFullAtHeader(path + ".same");
    TestUnreadable(path + ".same");
    TestHeld(path + ".held");
    TestPackedSave(path + ".packed");
    TestPackedRefusals(path + ".packed");
    TestPackedHelpers(path + ".packed");
    TestPackedLoad(path + ".packed");
    {   // the same with helpers, which have the damaged block before it is its turn
        jobs::JobSystem pool(3);
        jobs::SetParallelPool(&pool);
        TestPackedLoad(path + ".packed");
        jobs::SetParallelPool(nullptr);
    }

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
