// cGZPersistDirectoryWatcher (GOG Windows table 0x00ada628) and nSCRes::cFileParser's watched folders (0x00681da0):
// a real folder, the real message server 2 (the notices are posted and delivered on its tick), and the class factory
// stood in for by the maker the watcher registers for cGZResManCOMDirector.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <unistd.h>

#include "gz/PersistDirectoryWatcher.h"
#include "gz/cGZMessageServer2.h"
#include "rz/COMDirectors.h"
#include "rz/cRZCOMDllDirector.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZSysServPtr.h"
#include "sc4/SCResParser.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// ---- the class factory: the maker registered by name, as cGZResManCOMDirector holds it ----------------------------
namespace {
std::string g_registeredName;
gz::DirectorMaker g_maker = nullptr;
int g_creates = 0;

struct FactoryCOM final : cIGZCOM {
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool CreateInstance(std::uint32_t clsid, std::uint32_t iid, void** out) override {
        if (clsid != kGZCLSID_cGZPersistDirectoryWatcher || !g_maker) return false;
        ++g_creates;
        cIGZUnknown* object = g_maker();
        if (object->QueryInterface(iid, out)) return true;
        object->AddRef();
        object->Release();
        return false;
    }
    cIGZFrameWork* GetFrameWork() override { return nullptr; }
} g_com;

cGZMessageServer2* g_server = nullptr;
bool Resolve(std::uint32_t service, std::uint32_t iid, void** out) {
    return g_server && service == kGZSID_cGZMessageServer2 && g_server->QueryInterface(iid, out);
}
}  // namespace

namespace gz {
void RegisterDirectorMaker(const char* className, DirectorMaker maker) {
    g_registeredName = className;
    g_maker = maker;
}
}  // namespace gz
cIGZCOM* GZCOM() { return &g_com; }

namespace {
struct Listener final : cIGZMessageTarget2 {
    int refs = 1, heard = 0;
    std::uint64_t data = 0;
    std::string directory;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
    bool DoMessage(cIGZMessage2* message) override {
        if (message->GetType() != kGZMessageDirectoryChanged) return false;
        ++heard;
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        data = standard->GetData1();
        cIGZString* text = nullptr;
        if (standard->GetString(kGZIID_cIGZString, reinterpret_cast<void**>(&text)) && text) {
            directory = text->ToChar();
            text->Release();
        }
        return true;
    }
};

// ticks the server until the condition holds (3 s at most)
template <class F> bool TickUntil(F done) {
    for (int waited = 0; waited < 3000; waited += 20) {
        g_server->OnTick(16);
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

void Settle() {
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    g_server->OnTick(16);
}
}  // namespace

int main() {
    g_server = new cGZMessageServer2();
    g_server->AddRef();
    SetRZServiceResolver(&Resolve);
    std::string pattern = (std::filesystem::temp_directory_path() / "gzwatch-XXXXXX").string();
    CHECK(mkdtemp(pattern.data()) != nullptr);
    const std::string folder = pattern;
    std::filesystem::create_directory(folder + "/deep");

    // the maker is registered under the director's class name; QueryInterface answers 1 and 0xe953da64 only
    CHECK(g_registeredName == "cGZPersistDirectoryWatcher" && g_maker);
    cIGZPersistDirectoryWatcher* watcher = nullptr;
    CHECK(GZCOM()->CreateInstance(kGZCLSID_cGZPersistDirectoryWatcher, kGZIID_cIGZPersistDirectoryWatcher,
                                  reinterpret_cast<void**>(&watcher)) && watcher);
    void* other = nullptr;
    CHECK(!watcher->QueryInterface(0x452294aa, &other) && watcher->QueryInterface(1, &other) && other == watcher);
    watcher->Release();

    {   // a listener of every 0x6ae76406 (no target): the message carries the user value and the directory
        Listener everyone;
        CHECK(g_server->AddNotification(&everyone, kGZMessageDirectoryChanged));
        CHECK(watcher->Init() && !watcher->Start());            // no directory, no flags yet
        watcher->SetWatch(cRZString(folder.c_str()), 0x18, 1);  // size and last write, the subtree (the parser's)
        watcher->SetUserData(77);
        CHECK(watcher->GetChangeTypeFlags() == 0x18 && watcher->GetOptionFlags() == 1);
        cRZString seen;
        CHECK(!watcher->GetWatchedDirectory(seen) && std::string(seen.ToChar()) == folder);   // copies, answers false
        CHECK(watcher->Start() && watcher->IsStarted());
        Settle();
        CHECK(everyone.heard == 0);                             // control: no change, no message
        std::ofstream(folder + "/deep/effects.txt") << "set a 1\n";
        CHECK(TickUntil([&] { return everyone.heard >= 1; }));
        CHECK(everyone.data == 77 && everyone.directory == folder);
        CHECK(watcher->Stop() && !watcher->IsStarted());
        CHECK(watcher->Shutdown());
        g_server->RemoveNotification(&everyone, kGZMessageDirectoryChanged);
        CHECK(everyone.refs == 1);
    }
    watcher->Release();

    {   // the parser: a file added with flag 2 gets its folder watched; a change marks the files modified
        std::ofstream(folder + "/rules.txt") << "set one 1\n";
        auto* files = new nSCRes::cFileParser();
        files->AddRef();
        auto* commands = new nSCRes::cCommandParser;
        files->SetParser(commands);
        void* target = nullptr;
        CHECK(files->QueryInterface(0x452294aa, &target) && target == static_cast<cIGZMessageTarget2*>(files));
        files->Release();
        const int before = g_creates;
        files->AddInputFilePath((folder + "/rules.txt").c_str(), 0);
        CHECK(g_creates == before);                             // control: without flag 2 no watcher
        files->AddInputFilePath((folder + "/rules.txt").c_str(), 3);
        files->AddInputFilePath((folder + "/rules.txt").c_str(), 2);
        CHECK(g_creates == before + 1);                         // one watcher per folder
        CHECK(files->ParseFiles() && !files->ParseFilesModified());
        Settle();
        CHECK(!files->ParseFilesModified());                    // control: nothing changed
        std::ofstream(folder + "/rules.txt", std::ios::app) << "set two 2\n";
        CHECK(TickUntil([&] { return files->ParseFilesModified(); }));
        CHECK(files->ParseFiles() && std::string(commands->Variable("two")) == "2");
        files->Shutdown();                                      // the watchers released (their threads stopped)
        Settle();
        // A change event of the "two" write can still be queued when the watchers go (a file write can raise more than
        // one) and be delivered by the tick above; only a write after the shutdown is under test here.
        files->SetParseFilesModified(false);
        std::ofstream(folder + "/rules.txt", std::ios::app) << "set three 3\n";
        Settle();
        CHECK(!files->ParseFilesModified());                    // nobody watches any more
        files->Release();
    }

    {   // DoMessage takes only the change message
        auto* files = new nSCRes::cFileParser();
        files->AddRef();
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(0x12345678);
        CHECK(!files->DoMessage(message));
        message->SetType(kGZMessageDirectoryChanged);
        CHECK(files->DoMessage(message) && files->ParseFilesModified());
        message->Release();
        files->Release();
    }

    std::error_code error;
    std::filesystem::remove_all(folder, error);
    SetRZServiceResolver(nullptr);
    g_server->Release();
    std::puts(failures ? "gz_persistdirectorywatcher: FAILED" : "gz_persistdirectorywatcher: all passed");
    return failures ? 1 : 0;
}
