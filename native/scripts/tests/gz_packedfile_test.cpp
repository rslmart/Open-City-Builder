#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <set>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <random>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <sys/resource.h>
#endif

#include "jobs/ParallelRunner.h"
#include "dbpf/DBPFReader.h"
#include "gz/cGZDBSegmentPackedFile.h"
#include "gz/cGZPersistDBSegmentMultiPackedFiles.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "held_look.h"
#include "held_read.h"
#include "platform/CityLock.h"
#include "rz/cRZString.h"

struct platform::CountedLocksTest {
    static auto& Lock(auto& segment) { return segment.mutex_; }
    static auto& List(cGZDBSegmentPackedFile& package) { return package.readable_; }
    static auto& List(cGZPersistDBSegmentMultiPackedFiles& folder) { return folder.packages_; }
};
using Locks = platform::CountedLocksTest;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

static cGZDBSegmentPackedFile* NewSegment(const std::string& path) {
    auto* seg = new cGZDBSegmentPackedFile();
    seg->AddRef();
    seg->Init();
    cRZString p(path.c_str());
    seg->SetPath(p);
    return seg;
}

static std::vector<std::uint8_t> Payload(std::size_t n, int mode, std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<std::uint8_t> v(n);
    for (std::size_t i = 0; i < n; ++i)
        v[i] = mode == 0 ? static_cast<std::uint8_t>(i % 13) : mode == 1 ? static_cast<std::uint8_t>(rng()) : 0x55;
    return v;
}

// The record as a load reads it; empty when it does not open. `left`: who else has the record after that.
static std::vector<std::uint8_t> Bytes(cIGZPersistDBSegment& seg, const cGZPersistResourceKey& key, std::uint32_t* left = nullptr) {
    std::vector<std::uint8_t> out;
    cIGZPersistDBRecord* rec = nullptr;
    if (!seg.OpenRecord(key, &rec, 1)) return out;
    void* raw = nullptr;
    if (rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw)) {
        auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
        out.resize(serial->GetSize());
        if (!serial->GetFieldVoid(out.data(), static_cast<std::uint32_t>(out.size()))) out.clear();
        serial->Release();
    }
    seg.CloseRecord(rec);
    const std::uint32_t others = rec->Release();
    if (left) *left = others;
    return out;
}

struct AskingFilter final : cIGZPersistResourceKeyFilter {
    std::function<void()> asked;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool IsKeyIncluded(const cGZPersistResourceKey&) override { asked(); return true; }
};

// A package open for reading is read and unpacked without its lock, alone and in a folder (OCB-P5 L5).
static void ReadsSideBySide(const std::filesystem::path& root) {
    const cGZPersistResourceKey packed{0x20, 1, 1}, other{0x20, 1, 2}, plain{0x20, 1, 3}, big{0x20, 1, 4};
    const std::map<std::uint32_t, std::vector<std::uint8_t>> data = {
        {1, Payload(5000, 0, 1)}, {2, Payload(300, 0, 2)}, {3, Payload(5000, 1, 3)}, {4, Payload(8000000, 0, 4)}};
    std::filesystem::create_directories(root);
    const std::string path = (root / "side.dat").string();
    auto* seg = NewSegment(path);
    CHECK(seg->Open(true, true));
    for (const auto& [id, bytes] : data) CHECK(seg->WriteRecord({0x20, 1, id}, const_cast<std::uint8_t*>(bytes.data()), static_cast<std::uint32_t>(bytes.size())));
    CHECK(seg->Close() && seg->Open(true, false));
    CHECK(seg->GetRecordCompressed(packed) && !seg->GetRecordCompressed(plain) && seg->GetRecordCompressed(big));
    auto* folder = new cGZPersistDBSegmentMultiPackedFiles();
    folder->AddRef();
    folder->Init();
    folder->SetPath(cRZString(root.string().c_str()));
    CHECK(folder->Open(true, false) && folder->GetSegmentCount() == 1);

    const auto whole = [](cIGZPersistDBSegment& of, const cGZPersistResourceKey& key) {
        std::vector<std::uint8_t> out(5000);
        std::uint32_t size = 5000;
        return of.ReadRecord(key, out.data(), size) == 5000 ? out : std::vector<std::uint8_t>();
    };
    for (cIGZPersistDBSegment* one : {static_cast<cIGZPersistDBSegment*>(seg), static_cast<cIGZPersistDBSegment*>(folder)}) {
        for (const auto& key : {packed, plain})   // one thread is held in the read of a record: the other gets another one, and the same
            for (const bool opened : {true, false}) {
                std::vector<std::uint8_t> theirs;
                HeldRead held;
                std::thread reader([&] { theirs = opened ? Bytes(*one, key) : whole(*one, key); });
                CHECK(held.Reading());
                CHECK(Bytes(*one, other) == data.at(2) && (opened ? whole(*one, key) : Bytes(*one, key)) == data.at(key.instance));
                CHECK(held.Go());
                reader.join();
                CHECK(theirs == data.at(key.instance));
            }
        bool beside = false;   // ... and while the other unpacks a large one: no look-up and read takes half as long as that, once in five times
        for (int i = 0; i < 5 && !beside; ++i) {
            using Clock = std::chrono::steady_clock;
            std::atomic<bool> done{false};
            Clock::duration unpacking{}, longest{};
            std::thread reader([&] {
                cIGZPersistDBRecord* rec = nullptr;
                const auto start = Clock::now();
                CHECK(one->OpenRecord(big, &rec, 1));
                unpacking = Clock::now() - start;
                done = true;
                if (!rec) return;
                one->CloseRecord(rec);
                rec->Release();
            });
            while (!done) {
                const auto start = Clock::now();
                CHECK(Bytes(*one, other) == data.at(2));
                longest = std::max(longest, Clock::now() - start);
            }
            reader.join();
            beside = longest > Clock::duration::zero() && longest * 2 < unpacking;
        }
        CHECK(beside);
        int turn = 0;   // interrupted, and in pieces
        beforeRead = [&](std::size_t count) { return ++turn % 2 ? -1 : static_cast<ssize_t>(std::min<std::size_t>(count, 100)); };
        CHECK(Bytes(*one, packed) == data.at(1) && whole(*one, plain) == data.at(3) && turn > 50);
        beforeRead = nullptr;

        // with the simulation beside the drawing nothing that a load asks for takes the lock, which another thread has all the time
        const auto mode = platform::CityLockData().mode.exchange(platform::SimThreadMode::Normal);
        std::atomic<bool> has{false}, go{false}, late{false};
        std::thread holder([&] {
            for (cIGZPersistDBSegment* each : {one, static_cast<cIGZPersistDBSegment*>(seg)}) each->Lock();
            has = true;
            for (int i = 0; i < 5000 && !go; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            late = !go;
            for (cIGZPersistDBSegment* each : {one, static_cast<cIGZPersistDBSegment*>(seg)}) each->Unlock();
        });
        while (!has) std::this_thread::yield();
        CHECK(one->TestForRecord(packed) && !one->TestForRecord({0x20, 1, 5}));
        CHECK(one != seg || (seg->GetRecordSize(packed) == 5000 && seg->GetRecordSize({0x20, 1, 5}) == 0xffffffffu));
        cIGZPersistDBRecord* twice = nullptr;
        CHECK(one->OpenRecord(plain, &twice, 1));
        for (const auto& [id, bytes] : data) {
            std::uint32_t left = 1;
            CHECK(Bytes(*one, {0x20, 1, id}, &left) == bytes && left == 0);
        }
        CHECK(whole(*one, packed) == data.at(1) && whole(*one, plain) == data.at(3));
        CHECK(one->CloseRecord(twice));
        CHECK(!late);
        go = true;
        holder.join();
        CHECK(!one->CloseRecord(twice) && twice->Release() == 0 && !seg->IsRecordOpen(plain));   // it is closed once
        platform::CityLockData().mode = mode;
    }

    // a folder that lists its keys asks the filter without its lock
    AskingFilter filter;
    std::atomic<bool> got{false};
    std::thread reader;
    filter.asked = [&] {
        if (reader.joinable()) return;
        reader = std::thread([&] { got = Bytes(*folder, other) == data.at(2); });
        for (int i = 0; i < 5000 && !got; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(got);
    };
    CHECK(folder->GetResourceKeyList(nullptr, &filter) == 4);
    reader.join();

    // a package and a folder are closed and opened while another thread stands in a look at them, and asked while one stands in a change of them
    const auto nobodyWaits = [&](auto& one) {
        return NobodyWaits(Locks::Lock(one), Locks::List(one), [&] { CHECK(one.TestForRecord(packed) && whole(one, packed) == data.at(1)); }, [&] {
            CHECK(one.Close() && !one.TestForRecord(packed) && one.Open(true, false) && whole(one, packed) == data.at(1));
        });
    };
    CHECK(nobodyWaits(*seg) && nobodyWaits(*folder));
    folder->Close();
    folder->Shutdown();
    folder->Release();

    // closed while a record is read: the reader gets it, nothing keeps it, and the file is closed with the read
#if defined(_WIN32)   // a file that is open cannot be renamed
    const auto nextFile = [&] {
        const auto from = std::filesystem::path(path), to = root / "free";
        std::error_code error;
        std::filesystem::rename(from, to, error);
        if (error) return -1;
        std::filesystem::rename(to, from);
        return 0;
    };
#else
    const auto nextFile = [] { const int file = dup(0); close(file); return file; };
#endif
    CHECK(seg->Close());
    const int free = nextFile();
    CHECK(seg->Open(true, false));
    {
        std::vector<std::uint8_t> theirs;
        std::uint32_t left = 1;
        HeldRead held;
        std::thread late([&] { theirs = Bytes(*seg, packed, &left); });
        CHECK(held.Reading());
        CHECK(seg->Close() && !seg->TestForRecord(packed));
        CHECK(!seg->Open(true, true));   // not for writing while that read goes on
        CHECK(held.Go());
        late.join();
        CHECK(theirs == data.at(1) && left == 0 && nextFile() == free);
        CHECK(seg->Open(true, true) && seg->Close());
    }

    // the file cut short behind an open package: the answers of a package open for writing, which reads as ever
    std::vector<std::vector<std::uint8_t>> answers[2];
    std::ifstream in(path, std::ios::binary);
    const std::vector<std::uint8_t> file((std::istreambuf_iterator<char>(in)), {});
    in.close();
    const auto part = std::search(file.begin(), file.end(), data.at(3).begin(), data.at(3).end()) - file.begin() + 1234;   // 1234 bytes of `plain` are left
    for (const bool write : {false, true}) {
        const std::string cut = (root / (write ? "cut2.dat" : "cut1.dat")).string();
        std::filesystem::copy_file(path, cut);
        auto* cutSeg = NewSegment(cut);
        CHECK(cutSeg->Open(true, write));
        for (const std::ptrdiff_t length : {part, std::ptrdiff_t{0x60}}) {
            std::filesystem::resize_file(cut, static_cast<std::uintmax_t>(length));
            for (const auto& key : {packed, plain}) {
                std::vector<std::uint8_t> out(5000);
                std::uint32_t size = 5000;
                const std::uint32_t result = cutSeg->ReadRecord(key, out.data(), size);
                CHECK(result == size && size == (key == packed && length == part ? 5000 : 0));
                answers[write].push_back(out);
                answers[write].push_back(Bytes(*cutSeg, key));
            }
        }
        cutSeg->Close();
        cutSeg->Shutdown();
        cutSeg->Release();
    }
    CHECK(answers[0] == answers[1]);
    CHECK(std::equal(data.at(3).begin(), data.at(3).begin() + 1234, answers[0][2].begin()) && answers[0][2][1234] == 0);
    CHECK(readsOneAtATime == 0);
    seg->Shutdown();
    seg->Release();
}

// Lengths that pass 4 GB when they are added to their place: of a record, of the index, of the holes. The file is not opened.
static void WrappedLengths(const std::filesystem::path& root) {
    const std::string path = (root / "wrapped.dat").string();
    for (const int which : {0, 1, 2, 3}) {   // 0: as it was written
        auto* seg = NewSegment(path);
        std::uint8_t bytes[200] = {1};
        CHECK(seg->Open(false, true) && seg->WriteRecord({1, 2, 3}, bytes, sizeof bytes) && seg->Close());
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        std::uint32_t header[24] = {};
        file.read(reinterpret_cast<char*>(header), sizeof header);
        CHECK(header[9] != 0);   // the record's entry is the first
        const std::uint32_t at = which == 1 ? header[10] + 16 : which == 2 ? 0x2c : 0x38, length = 0xfffffff0;
        if (which == 3) header[13] = 0x60, file.seekp(0x34), file.write(reinterpret_cast<const char*>(&header[13]), 4);
        if (which != 0) file.seekp(at), file.write(reinterpret_cast<const char*>(&length), 4);
        file.close();
        CHECK(seg->Open(true, false) == (which == 0));
        seg->Close();
        seg->Shutdown();
        seg->Release();
        std::filesystem::remove(path);
    }
}

#if !defined(_WIN32)   // Windows has no such limit
// `writes` with no file allowed to grow over 1,000,000 bytes: a full disk.
static void WithFileLimit(const std::function<void()>& writes) {
    rlimit limit{};
    CHECK(getrlimit(RLIMIT_FSIZE, &limit) == 0);
    rlimit low = limit;
    low.rlim_cur = 1000000;
    const auto handler = std::signal(SIGXFSZ, SIG_IGN);
    CHECK(setrlimit(RLIMIT_FSIZE, &low) == 0);
    writes();
    CHECK(setrlimit(RLIMIT_FSIZE, &limit) == 0);
    std::signal(SIGXFSZ, handler);
}
#endif

// Opens `key` for writing, as the save does, and adds `bytes` at its end.
static bool Append(cGZDBSegmentPackedFile& seg, const cGZPersistResourceKey& key, const std::vector<std::uint8_t>& bytes) {
    cIGZPersistDBRecord* rec = nullptr;
    void* raw = nullptr;
    if (!seg.OpenRecord(key, &rec, 2) || !rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw)) return false;
    auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
    bool ok = serial->SeekAbsolute(serial->GetSize()) && serial->SetFieldVoid(bytes.data(), static_cast<std::uint32_t>(bytes.size()));
    serial->Release();
    cIGZPersistDBRecord* again = nullptr;   // open: refused, and WriteHeld() waits for it
    std::uint8_t byte = 0;
    ok = ok && !seg.OpenRecord(key, &again, 1) && !seg.OpenRecord(key, &again, 2) && !seg.DeleteRecord(key) && !seg.WriteRecord(key, &byte, 1) && !seg.WriteHeld();
    return seg.CloseRecord(&rec) && ok;
}

// HoldWrites and WriteHeld: a list of calls done at once and held gives the same answers on the way and the same file but for its two dates.
static void HeldWrites(const std::filesystem::path& root) {
    constexpr std::uint32_t kType = 0x5a7e0001;   // the temporary files of these records alone
    int before = 0;   // what a run that crashed left
    const auto temporaryFiles = [&before] {
        int count = -before;
        for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::temp_directory_path()))
            count += entry.path().filename().string().rfind("Record_5a7e0001_", 0) == 0;
        return count;
    };
    before = temporaryFiles();
    enum Do { kAppend, kWhole, kDelete };
    const struct Call { Do what; std::uint32_t id; std::vector<std::uint8_t> bytes; } calls[] = {
        {kAppend, 1, Payload(5000, 0, 1)},      // new, will be compressed
        {kWhole, 2, Payload(300, 0, 2)},        // whole, will be compressed
        {kWhole, 3, Payload(5000, 1, 3)},       // whole, does not compress
        {kAppend, 4, Payload(2100000, 1, 4)},   // new, in a temporary file
        {kDelete, 3, {}},
        {kDelete, 3, {}},                       // gone already: refused
        {kAppend, 5, Payload(4000, 1, 5)},      // fits the hole of 3
        {kAppend, 1, Payload(3000, 1, 6)},      // to one that is compressed
        {kAppend, 4, Payload(100000, 0, 7)},    // to one over 2 MB, twice
        {kAppend, 4, Payload(7, 1, 8)},
        {kDelete, 2, {}},
        {kAppend, 2, Payload(900, 1, 9)},       // deleted, then written again
        {kWhole, 3, Payload(2100000, 1, 10)},   // the same, whole and over 2 MB
        {kAppend, 3, Payload(50, 0, 11)},
        {kWhole, 6, {}},                        // empty, whole and closed
        {kAppend, 7, {}},
        {kAppend, 6, Payload(60, 0, 12)},
        {kAppend, 7, Payload(60, 1, 13)},       // (a file with a record that was closed empty does not open again)
    };
    std::filesystem::create_directories(root);
    std::vector<std::vector<std::uint8_t>> answers[2];
    std::vector<std::vector<char>> files[2];
    for (const bool hold : {false, true}) {
        const std::string path = (root / (hold ? "held.dat" : "direct.dat")).string();
        auto* seg = NewSegment(path);
        for (int round = 0; round < 2; ++round) {   // the second one over the file of the first
            CHECK(seg->Open(true, true) && seg->SetHoleUseFlags(2));   // not compacted at the end, which would hide the order
            CHECK(!hold || seg->HoldWrites());
            const auto length = std::filesystem::file_size(path);
            std::deque<std::vector<std::uint8_t>> city;
            for (const Call& call : calls) {
                const cGZPersistResourceKey key{kType, 1, call.id};
                std::vector<std::uint8_t>& mine = city.emplace_back(call.bytes);
                bool ok = call.what == kDelete ? seg->DeleteRecord(key)
                          : call.what == kAppend ? Append(*seg, key, mine) : seg->WriteRecord(key, mine.data(), static_cast<std::uint32_t>(mine.size()));
                std::fill(mine.begin(), mine.end(), 0xee);   // the city goes on: the bytes are no longer the save's
                answers[hold].push_back({ok});
                for (std::uint32_t id = 1; id <= 7; ++id) {
                    const cGZPersistResourceKey asked{kType, 1, id};
                    std::uint32_t size = 0, got = seg->GetRecordSize(asked);
                    std::vector<std::uint8_t> whole(got == 0xffffffffu ? 4 : got);
                    const std::uint32_t answered = seg->ReadRecord(asked, nullptr, size);
                    size = static_cast<std::uint32_t>(whole.size());
                    ok = seg->TestForRecord(asked) == (got != 0xffffffffu) && answered == got && (size == 0 || seg->ReadRecord(asked, whole.data(), size) == got);
                    whole.push_back(ok);
                    answers[hold].push_back(whole);
                    answers[hold].push_back(Bytes(*seg, asked));
                }
            }
            CHECK(!hold || std::filesystem::file_size(path) == length);
            bool wrote = false;
            if (hold) std::thread([&] { wrote = seg->WriteHeld(); }).join();
            CHECK(wrote == hold && temporaryFiles() == 0 && seg->Close());
            std::ifstream in(path, std::ios::binary);
            files[hold].emplace_back(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            CHECK(files[hold].back().size() > 4200000);
            std::fill_n(files[hold].back().begin() + 0x18, 8, 0);   // created, modified
        }
        seg->Shutdown();
        seg->Release();
    }
    CHECK(answers[0] == answers[1] && answers[0][0] == std::vector<std::uint8_t>{1} && answers[0][1].back() == 1);
    CHECK(files[0] == files[1]);

    for (const int end : {0, 1, 2}) {   // dropped, closed, or a write failed midway: no temporary file stays, and the close says no
        auto* seg = NewSegment((root / "failed.dat").string());
        CHECK(seg->Open(true, true) && seg->HoldWrites());
        for (std::uint32_t id : {1, 2, 3}) CHECK(Append(*seg, {kType, 1, id}, Payload(id == 1 ? 5000 : 2100000, 1, id)));
        CHECK(temporaryFiles() == 2);
#if !defined(_WIN32)
        if (end == 2) WithFileLimit([&] { CHECK(!seg->WriteHeld() && temporaryFiles() == 0 && seg->TestForRecord({kType, 1, 1}) && !seg->TestForRecord({kType, 1, 3})); });
#endif
        if (end != 0) CHECK(!seg->Close());
        seg->Release();
        CHECK(temporaryFiles() == 0);
        std::filesystem::remove(root / "failed.dat");
    }
    {   // a held record cannot be read when more is to be added: refused, and the save fails, though all could be written later
        auto* seg = NewSegment((root / "failed.dat").string());
        const cGZPersistResourceKey key{kType, 1, 1};
        std::set<std::filesystem::path> others;
        const auto spilled = [&] {
            std::filesystem::path found;
            for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::temp_directory_path()))
                if (entry.path().filename().string().rfind("Record_5a7e0001_", 0) == 0 && others.count(entry.path()) == 0) found = entry.path();
            return found;
        };
        for (std::filesystem::path other; !(other = spilled()).empty();) others.insert(other);
        CHECK(seg->Open(true, true) && seg->HoldWrites() && Append(*seg, key, Payload(2100000, 1, 1)));
        const std::filesystem::path spill = spilled(), away = root / "away";
        std::filesystem::rename(spill, away);
        cIGZPersistDBRecord* rec = nullptr;
        CHECK(!seg->OpenRecord(key, &rec, 2));
        std::filesystem::rename(away, spill);
        CHECK(!seg->WriteHeld() && !seg->Close());
        seg->Release();
        CHECK(temporaryFiles() == 0);
    }
}

int main(int argc, char** argv) {
    std::filesystem::path dir = std::filesystem::temp_directory_path() / "sc4_packed_test";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    std::string path = (dir / "test.dat").string();

    struct Rec { cGZPersistResourceKey key; std::vector<std::uint8_t> data; };
    std::vector<Rec> recs = {
        {{0x10, 0x20, 1}, Payload(10, 0, 1)},           // tiny, below the compression floor
        {{0x10, 0x20, 2}, Payload(300, 0, 2)},          // small, compressible, RAM-read
        {{0x11, 0x20, 3}, Payload(5000, 0, 3)},         // compressible, lazily read
        {{0x11, 0x21, 4}, Payload(5000, 1, 4)},         // incompressible: stored raw
        {{0x12, 0x20, 5}, Payload(70000, 2, 5)},        // very compressible
        {{0x12, 0x22, 6}, Payload(2100000, 0, 6)},      // spills to a temp file while being written
    };

    {   // create and write
        auto* seg = NewSegment(path);
        CHECK(seg->Open(true, true));
        CHECK(seg->IsOpen());
        for (const Rec& r : recs) {
            cIGZPersistDBRecord* rec = nullptr;
            CHECK(seg->CreateNewRecord(r.key, &rec));
            void* raw = nullptr;
            CHECK(rec && rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
            auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
            CHECK(serial->SetFieldVoid(r.data.data(), static_cast<std::uint32_t>(r.data.size())));
            CHECK(serial->GetSize() == r.data.size());
            serial->Release();
            CHECK(seg->CloseRecord(&rec));
        }
        CHECK(seg->Close());
        seg->Shutdown();
        seg->Release();
    }

    {   // reopen read-only: exact contents, sizes, compressed flags
        auto* seg = NewSegment(path);
        CHECK(seg->Open(true, false));
        CHECK(seg->GetRecordCount(nullptr) == recs.size() + 0 || seg->GetRecordCount(nullptr) == recs.size() + 1);
        for (const Rec& r : recs) {
            CHECK(seg->TestForRecord(r.key));
            CHECK(seg->GetRecordSize(r.key) == r.data.size());
            std::vector<std::uint8_t> out(r.data.size());
            std::uint32_t cap = static_cast<std::uint32_t>(out.size());
            CHECK(seg->ReadRecord(r.key, out.data(), cap) == r.data.size());
            CHECK(out == r.data);
            // via an opened record (RAM or lazy)
            cIGZPersistDBRecord* rec = nullptr;
            CHECK(seg->OpenRecord(r.key, &rec, 1));
            void* raw = nullptr;
            CHECK(rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
            auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
            CHECK(serial->GetSize() == r.data.size());
            std::vector<std::uint8_t> viaRecord(r.data.size());
            CHECK(serial->GetFieldVoid(viaRecord.data(), static_cast<std::uint32_t>(viaRecord.size())));
            CHECK(viaRecord == r.data);
            // a second reader of the same record is allowed, a writer is not
            cIGZPersistDBRecord* second = nullptr;
            CHECK(seg->OpenRecord(r.key, &second, 1));
            CHECK(second != nullptr);
            seg->CloseRecord(&second);
            serial->Release();
            seg->CloseRecord(&rec);
        }
        // compressed bookkeeping: repetitive data is stored compressed, random data is not
        CHECK(seg->GetRecordCompressed(recs[4].key));
        CHECK(!seg->GetRecordCompressed(recs[3].key));
        CHECK(seg->GetRecordSizeRaw(recs[4].key) < recs[4].data.size() / 4);
        CHECK(seg->GetRecordSizeRaw(recs[3].key) == recs[3].data.size());
        // key listing excludes the DIR record and honours filters
        auto* list = new cGZPersistResourceKeyList();
        list->AddRef();
        cGZPersistResourceKeyFilterByType byType(0x11);
        byType.AddRef();
        CHECK(seg->GetResourceKeyList(list, &byType) == 2 && list->Size() == 2);
        list->Release();
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }

    {   // a large raw record read in small fields: the read-ahead window gives the file's bytes at every position
        const std::string windowPath = (dir / "window.dat").string();
        const cGZPersistResourceKey key{0x13, 0x20, 7};
        const std::vector<std::uint8_t> data = Payload(200000, 1, 7);   // incompressible: stored raw, read lazily
        auto* seg = NewSegment(windowPath);
        CHECK(seg->Open(true, true));
        cIGZPersistDBRecord* rec = nullptr;
        CHECK(seg->CreateNewRecord(key, &rec));
        void* raw = nullptr;
        CHECK(rec && rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
        CHECK(static_cast<cIGZPersistDBSerialRecord*>(raw)->SetFieldVoid(data.data(), static_cast<std::uint32_t>(data.size())));
        static_cast<cIGZPersistDBSerialRecord*>(raw)->Release();
        CHECK(seg->CloseRecord(&rec));
        CHECK(seg->Close());
        CHECK(seg->Open(true, false));
        CHECK(!seg->GetRecordCompressed(key));
        CHECK(seg->OpenRecord(key, &rec, 1));
        raw = nullptr;
        CHECK(rec && rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
        auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
        // 7-byte fields straight through: they straddle every window edge
        std::vector<std::uint8_t> got(data.size());
        std::uint32_t at = 0;
        bool ok = true;
        for (; at + 7 <= data.size(); at += 7) ok = ok && serial->GetFieldVoid(got.data() + at, 7);
        ok = ok && serial->GetFieldVoid(got.data() + at, static_cast<std::uint32_t>(data.size() - at));
        CHECK(ok && got == data);
        std::uint8_t byte = 0;
        CHECK(!serial->GetFieldVoid(&byte, 1));                         // past the end
        // backward and forward seeks, inside and outside the window
        for (std::uint32_t position : {100u, 65530u, 10u, 199990u, 131072u, 65536u}) {
            std::uint8_t four[4] = {};
            CHECK(serial->SeekAbsolute(position));
            CHECK(serial->GetFieldVoid(four, 4) && std::memcmp(four, data.data() + position, 4) == 0);
            CHECK(serial->GetPosition() == position + 4);
        }
        // a field larger than the window
        std::vector<std::uint8_t> big(100000);
        CHECK(serial->SeekAbsolute(5));
        CHECK(serial->GetFieldVoid(big.data(), 100000) && std::memcmp(big.data(), data.data() + 5, 100000) == 0);
        // the last bytes, then one too many
        std::uint8_t tail[3] = {};
        CHECK(serial->SeekAbsolute(199997));
        CHECK(serial->GetFieldVoid(tail, 3) && std::memcmp(tail, data.data() + 199997, 3) == 0);
        CHECK(!serial->GetFieldVoid(tail, 1));
        // with the segment closed the window is not used: the read fails, as the direct read does
        CHECK(serial->SeekAbsolute(20));
        CHECK(serial->GetFieldVoid(&byte, 1) && byte == data[20]);
        seg->Close();
        CHECK(!serial->GetFieldVoid(&byte, 1));
        serial->Release();
        CHECK(seg->Open(true, false));                                  // the record is still listed as open
        CHECK(seg->CloseRecord(&rec));
        CHECK(seg->Close());
        seg->Shutdown();
        seg->Release();
    }

    {   // independent reader (DBPFReader) agrees
        dbpf::Package pkg;
        CHECK(pkg.Open(path));
        for (const Rec& r : recs) {
            const dbpf::Entry* e = pkg.Find(r.key.type, r.key.group, r.key.instance);
            CHECK(e != nullptr);
            std::vector<std::uint8_t> out;
            CHECK(e && pkg.Read(*e, out) && out == r.data);
        }
    }

    {   // modify, delete, free-space reuse, compaction
        auto* seg = NewSegment(path);
        CHECK(seg->Open(true, true));
        CHECK(seg->DeleteRecord(recs[5].key));
        CHECK(!seg->TestForRecord(recs[5].key));
        cIGZPersistDBRecord* rec = nullptr;
        CHECK(seg->OpenRecord(recs[2].key, &rec, 2));
        cIGZPersistDBRecord* again = nullptr;
        CHECK(!seg->OpenRecord(recs[2].key, &again, 1));   // exclusive while open for write
        void* raw = nullptr;
        CHECK(rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
        auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
        recs[2].data = Payload(8000, 0, 99);
        CHECK(serial->SetSize(0));
        CHECK(serial->SeekAbsolute(0));
        CHECK(serial->SetFieldVoid(recs[2].data.data(), 8000));
        serial->Release();
        CHECK(seg->CloseRecord(&rec));
        std::uint32_t holes = 0, free = 0;
        CHECK(seg->GetFreeSpaceMetrics(holes, free) && holes >= 1 && free > 0);
        CHECK(seg->Flush());
        CHECK(seg->CompactDatabase());
        CHECK(seg->GetFreeSpaceMetrics(holes, free) && holes == 0);
        seg->Close();
        seg->Shutdown();
        seg->Release();
        recs.pop_back();
    }
    {
        auto* seg = NewSegment(path);
        CHECK(seg->Open(true, false));
        for (const Rec& r : recs) {
            std::vector<std::uint8_t> out(r.data.size());
            std::uint32_t cap = static_cast<std::uint32_t>(out.size());
            CHECK(seg->ReadRecord(r.key, out.data(), cap) == r.data.size());
            CHECK(out == r.data);
        }
        CHECK(!seg->TestForRecord({0x12, 0x22, 6}));
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }

    // typed record fields round-trip through a package
    {
        std::string p2 = (dir / "fields.dat").string();
        auto* seg = NewSegment(p2);
        CHECK(seg->Open(true, true));
        cGZPersistResourceKey k{1, 2, 3};
        cIGZPersistDBRecord* rec = nullptr;
        CHECK(seg->CreateNewRecord(k, &rec));
        void* raw = nullptr;
        rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw);
        auto* s = static_cast<cIGZPersistDBSerialRecord*>(raw);
        CHECK(s->SetFieldUint32(0xdeadbeef) && s->SetFieldFloat32(1.5f) && s->SetFieldUint16(0x1234) &&
              s->SetFieldString(cRZString("hello")) && s->SetFieldResKey({7, 8, 9}));
        s->Release();
        seg->CloseRecord(&rec);
        seg->Close();
        CHECK(seg->Open(true, false));
        CHECK(seg->OpenRecord(k, &rec, 1));
        rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw);
        s = static_cast<cIGZPersistDBSerialRecord*>(raw);
        std::uint32_t u = 0; float f = 0; std::uint16_t h = 0; cRZString str; cGZPersistResourceKey rk;
        CHECK(s->GetFieldUint32(u) && u == 0xdeadbeef && s->GetFieldFloat32(f) && f == 1.5f &&
              s->GetFieldUint16(h) && h == 0x1234 && s->GetFieldString(str) && !std::strcmp(str.ToChar(), "hello") &&
              s->GetFieldResKey(rk) && rk.type == 7 && rk.group == 8 && rk.instance == 9);
        CHECK(!s->GetFieldUint8(*reinterpret_cast<std::uint8_t*>(&u)));   // past the end
        s->Release();
        seg->CloseRecord(&rec);
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }

    // a real game package: every record agrees with the independent reader
    if (argc > 1) {
        auto* seg = NewSegment(argv[1]);
        dbpf::Package pkg;
        CHECK(pkg.Open(argv[1]));
        CHECK(seg->Open(true, false));
        int checked = 0;
        for (const auto& e : pkg.Entries()) {
            if (e.id.type == 0xe86b1eef) continue;
            cGZPersistResourceKey key{e.id.type, e.id.group, e.id.instance};
            std::vector<std::uint8_t> want;
            if (!pkg.Read(e, want)) continue;
            CHECK(seg->GetRecordSize(key) == want.size());
            std::vector<std::uint8_t> got(want.size());
            std::uint32_t cap = static_cast<std::uint32_t>(got.size());
            CHECK(seg->ReadRecord(key, got.data(), cap) == want.size());
            CHECK(got == want);
            ++checked;
        }
        std::printf("real package records verified: %d\n", checked);
        CHECK(checked > 100);
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }

    // directory union: later (alphabetical) packages override earlier ones
    {
        std::filesystem::path root = dir / "plugins";
        std::filesystem::create_directories(root / "sub");
        auto build = [&](const std::filesystem::path& file, std::uint32_t instance, std::uint8_t fill) {
            auto* seg = NewSegment(file.string());
            CHECK(seg->Open(true, true));
            std::vector<std::uint8_t> data(64, fill);
            CHECK(seg->WriteRecord({5, 5, instance}, data.data(), 64));
            CHECK(seg->WriteRecord({6, 6, 77}, data.data(), 64));
            seg->Close();
            seg->Shutdown();
            seg->Release();
        };
        build(root / "a.dat", 1, 0xaa);
        build(root / "sub" / "b.DAT", 2, 0xbb);
        build(root / "c.dat", 3, 0xcc);
        std::ofstream(root / "ignored.txt") << "x";
        auto* multi = new cGZPersistDBSegmentMultiPackedFiles();
        multi->AddRef();
        multi->Init();
        CHECK(!multi->Open(true, true));                       // write is refused
        cRZString rootStr(root.string().c_str());
        multi->SetPath(rootStr);
        CHECK(multi->Open(true, false));
        CHECK(multi->GetSegmentCount() == 3);
        CHECK(multi->TestForRecord({5, 5, 1}) && multi->TestForRecord({5, 5, 3}) && !multi->TestForRecord({5, 5, 9}));
        std::vector<std::uint8_t> out(64);
        std::uint32_t cap = 64;
        CHECK(multi->ReadRecord({6, 6, 77}, out.data(), cap) == 64 && out[0] == 0xbb);  // sub/b.DAT sorts last and wins
        CHECK(multi->GetRecordSize({5, 5, 2}) == 64);
        CHECK(multi->GetRecordSize({5, 5, 99}) == 0);
        CHECK(!multi->WriteRecord({1, 1, 1}, out.data(), 64) && !multi->DeleteRecord({5, 5, 1}));
        CHECK(multi->GetRecordCount(nullptr) == 4);
        multi->Close();
        multi->Shutdown();
        multi->Release();
    }

    {   // the load order is cRZDirectory's (Windows 0x0091bd88): a folder's files, then its subfolders, depth first, each list in
        // NTFS order (letters folded to upper case, so '_' sorts after them: "z___NAM" after "zz"); the last package wins
        std::filesystem::path root = dir / "order";
        for (const char* sub : {"a", "zz", "z___NAM"}) std::filesystem::create_directories(root / sub);
        auto build = [&](const std::filesystem::path& file, std::uint8_t fill) {
            auto* seg = NewSegment(file.string());
            CHECK(seg->Open(true, true));
            std::vector<std::uint8_t> data(16, fill);
            CHECK(seg->WriteRecord({7, 7, 7}, data.data(), 16));
            seg->Close();
            seg->Shutdown();
            seg->Release();
        };
        build(root / "b.dat", 0x01);
        build(root / "zz.dat", 0x02);             // a root file: before every subfolder
        build(root / "a" / "x.dat", 0x03);
        build(root / "z___NAM" / "y.dat", 0x04);  // the last folder: its file wins
        build(root / "zz" / "w.dat", 0x05);
        auto* multi = new cGZPersistDBSegmentMultiPackedFiles();
        multi->AddRef();
        multi->Init();
        cRZString rootStr(root.string().c_str());
        multi->SetPath(rootStr);
        CHECK(multi->Open(true, false));
        std::vector<std::uint8_t> out(16);
        std::uint32_t cap = 16;
        CHECK(multi->ReadRecord({7, 7, 7}, out.data(), cap) == 16 && out[0] == 0x04);
        multi->Close();
        multi->Shutdown();
        multi->Release();
    }

    {   // cSCResFilterFixedGroupAndTypeId is the type-and-group filter: first field = first argument, second field = second
        cSCResFilterFixedGroupAndTypeId filter(0x6534284a, 0x89c2a517);
        cGZPersistResourceKey hit{0x6534284a, 0x89c2a517, 1}, wrongGroup{0x6534284a, 1, 1}, wrongType{1, 0x89c2a517, 1};
        CHECK(filter.IsKeyIncluded(hit) && !filter.IsKeyIncluded(wrongGroup) && !filter.IsKeyIncluded(wrongType));
    }
    {   // PrecompressOpenWriteRecords: the open write records are compressed in parallel ahead of their close. A file whose
        // records were all open, compressed on four workers and then closed in order is the file whose records were closed
        // (and compressed) one by one, apart from the header's two dates; a record written after the compression (a new
        // size) is compressed again when it closes.
        const auto write = [&](const std::string& file, bool ahead) {
            auto* seg = NewSegment(file);
            CHECK(seg->Open(true, true));
            std::vector<cIGZPersistDBRecord*> open;
            for (const Rec& r : recs) {
                cIGZPersistDBRecord* rec = nullptr;
                CHECK(seg->CreateNewRecord(r.key, &rec));
                void* raw = nullptr;
                CHECK(rec && rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
                auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
                CHECK(serial->SetFieldVoid(r.data.data(), static_cast<std::uint32_t>(r.data.size())));
                serial->Release();
                if (ahead) open.push_back(rec);
                else CHECK(seg->CloseRecord(&rec));
            }
            if (ahead) {
                seg->PrecompressOpenWriteRecords();
                for (cIGZPersistDBRecord* rec : open) {
                    void* raw = nullptr;   // the position each record was left at is kept: the next write appends
                    CHECK(rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
                    auto* serial = static_cast<cIGZPersistDBSerialRecord*>(raw);
                    CHECK(serial->GetPosition() == serial->GetSize());
                    serial->Release();
                    CHECK(seg->CloseRecord(&rec));
                }
            }
            CHECK(seg->Close());
            seg->Shutdown();
            seg->Release();
        };
        const auto bytes = [](const std::string& file) {
            std::ifstream in(file, std::ios::binary);
            std::vector<char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (data.size() >= 0x20) std::fill(data.begin() + 0x18, data.begin() + 0x20, 0);   // created, modified
            return data;
        };
        const std::string one = (dir / "one.dat").string(), ahead = (dir / "ahead.dat").string(), serial = (dir / "serial.dat").string();
        write(one, false);
        jobs::JobSystem pool(4);
        jobs::SetParallelPool(&pool);
        write(ahead, true);
        jobs::SetParallelPool(nullptr);
        write(serial, true);   // without a pool the compression ahead runs in order on the caller
        const std::vector<char> expected = bytes(one);
        CHECK(expected.size() > 0x60 && bytes(ahead) == expected && bytes(serial) == expected);
        {   // every record of the file reads back as it was written
            auto* seg = NewSegment(ahead);
            CHECK(seg->Open(true, false));
            for (const Rec& r : recs) {
                std::vector<std::uint8_t> back(r.data.size());
                std::uint32_t size = static_cast<std::uint32_t>(back.size());
                CHECK(seg->ReadRecord(r.key, back.data(), size) == r.data.size() && back == r.data);
            }
            seg->Close();
            seg->Shutdown();
            seg->Release();
        }
        {   // a record that grows after the compression ahead is compressed anew at its close
            const std::string grown = (dir / "grown.dat").string();
            auto* seg = NewSegment(grown);
            CHECK(seg->Open(true, true));
            cIGZPersistDBRecord* rec = nullptr;
            CHECK(seg->CreateNewRecord(recs[4].key, &rec));
            void* raw = nullptr;
            CHECK(rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
            auto* record = static_cast<cIGZPersistDBSerialRecord*>(raw);
            CHECK(record->SetFieldVoid(recs[4].data.data(), 35000));
            CHECK(record->SeekAbsolute(20000));   // a position inside the record: the compression ahead reads from 0 and puts it back
            seg->PrecompressOpenWriteRecords();
            CHECK(record->GetPosition() == 20000);
            CHECK(record->SeekAbsolute(35000));
            CHECK(record->SetFieldVoid(recs[4].data.data() + 35000, 35000));
            record->Release();
            CHECK(seg->CloseRecord(&rec));
            std::vector<std::uint8_t> back(70000);
            std::uint32_t size = 70000;
            CHECK(seg->ReadRecord(recs[4].key, back.data(), size) == 70000 && back == recs[4].data);
            seg->Close();
            seg->Shutdown();
            seg->Release();
        }
    }
    {   // The only compressed record replaced by a raw one leaves an empty DIR record in the file: the file still opens.
        const std::string file = (dir / "lastcompressed.dat").string();
        std::vector<std::uint8_t> packs = Payload(5000, 0, 3), raw = Payload(5000, 1, 4);
        auto* seg = NewSegment(file);
        CHECK(seg->Open(true, true) && seg->WriteRecord(recs[2].key, packs.data(), 5000) && seg->GetRecordCompressed(recs[2].key) && seg->Close());
        CHECK(seg->Open(true, true) && seg->WriteRecord(recs[2].key, raw.data(), 5000) && !seg->GetRecordCompressed(recs[2].key) && seg->Close());
        CHECK(seg->Open(true, false));
        std::vector<std::uint8_t> back(5000);
        std::uint32_t size = 5000;
        CHECK(seg->ReadRecord(recs[2].key, back.data(), size) == 5000 && back == raw);
        CHECK(seg->GetRecordSizeRaw({0xe86b1eef, 0xe86b1eef, 0x286b1f03}) == 0);   // the DIR record is there, and empty
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }
#if !defined(_WIN32)   // Windows has no such limit
    // A record of 2,000,000 bytes or more is kept in a temporary file while it is written. When the disk refuses a write to that
    // file (here a file size limit) the segment's close answers false, and the segment keeps what it had: an existing record its
    // old bytes, a new one (compressed ahead of its close) no entry.
    for (const auto& [existing, hold] : {std::pair{true, false}, {false, false}, {true, true}, {false, true}}) {   // `hold`: the same with the writes held
        const std::string file = (dir / "refused.dat").string();
        std::filesystem::remove(file);
        const cGZPersistResourceKey oldKey{0x12, 0x22, 8}, newKey{0x12, 0x22, 9};
        std::vector<std::uint8_t> data = Payload(2100000, 0, 9);
        auto* seg = NewSegment(file);
        seg->EnableCompressionForAllRecords(false);
        CHECK(seg->Open(true, true) && seg->WriteRecord(oldKey, data.data(), 2100000) && seg->Close());
        seg->EnableCompressionForAllRecords(!existing);
        CHECK(seg->Open(true, true) && (!hold || seg->HoldWrites()));
        cIGZPersistDBRecord* rec = nullptr;
        CHECK(seg->OpenRecord(existing ? oldKey : newKey, &rec, 2));
        void* raw = nullptr;
        CHECK(rec && rec->QueryInterface(kGZIID_cIGZPersistDBSerialRecord, &raw));
        auto* record = static_cast<cIGZPersistDBSerialRecord*>(raw);
        WithFileLimit([&, existing = existing] {
            const std::uint32_t patch = 0xdeadbeef;
            if (existing) CHECK(record->SeekAbsolute(1500000) && record->SetFieldVoid(&patch, 4));
            else record->SetFieldVoid(data.data(), 2100000);
            record->SeekAbsolute(0);   // the waiting bytes are written here at the latest, and refused
        });
        record->Release();
        seg->PrecompressOpenWriteRecords();
        seg->CloseRecord(&rec);
        CHECK(!seg->WriteHeld());
        CHECK(!seg->Close());
        CHECK(seg->Open(true, false));
        std::vector<std::uint8_t> back(2100000);
        std::uint32_t size = 2100000;
        CHECK(seg->ReadRecord(oldKey, back.data(), size) == 2100000 && back == data);
        CHECK(!seg->TestForRecord(newKey));
        seg->Close();
        seg->Shutdown();
        seg->Release();
    }
#endif
    ReadsSideBySide(dir / "side");
    WrappedLengths(dir);
    HeldWrites(dir / "held");
    std::filesystem::remove_all(dir);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("gz_packedfile: all tests passed");
    return 0;
}
