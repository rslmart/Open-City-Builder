#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

#include "gz/cGZMessageServer.h"

#include "rz/Threading.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

// The plug-in folder watcher (GOG Windows 0x005c0bf0..0x005c1140, thread 0x005c0f90): a real folder, a target that
// counts the change notices (message 0x87163754, param = the watcher).
namespace {
struct CountingTarget final : cIGZMessageTarget {
    std::atomic<int> notices{0}, refs{0};
    const void* lastSource = nullptr;
    bool QueryInterface(std::uint32_t, void**) override { return false; }
    std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
    std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
    bool DoMessage(cGZMessage& message) override {
        if (message.type != 0x87163754) return false;
        lastSource = reinterpret_cast<const void*>(message.param1);
        ++notices;
        return true;
    }
};

bool WaitFor(const std::atomic<int>& value, int at_least, int ms = 3000) {
    for (int waited = 0; value < at_least && waited < ms; waited += 20) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    return value >= at_least;
}

void Settle() { std::this_thread::sleep_for(std::chrono::milliseconds(300)); }

std::string MakeFolder() {
    std::string pattern = (std::filesystem::temp_directory_path() / "rzwatch-XXXXXX").string();
    return mkdtemp(pattern.data()) ? pattern : std::string();
}

bool StartWatching(FileChangeNotification& watcher, const std::string& folder, std::uint32_t changes, std::uint32_t options,
                   CountingTarget& target) {
    return watcher.SetWatchedDirectory(cRZString(folder.c_str())) && watcher.SetChangeTypeFlags(changes) &&
           watcher.SetOptionFlags(options) && (watcher.SetNotificationTarget(&target), watcher.Init()) && watcher.Start();
}
}  // namespace

static void WatcherChecks() {
    {   // nothing to watch: Start refuses (no change flags, then no directory)
        FileChangeNotification idle;
        CHECK(idle.Init() && !idle.Start() && !idle.IsStarted() && !idle.Stop() && idle.Shutdown());
        idle.Directory().AssignFromCString("/tmp/watched");
        cRZString out;
        CHECK(idle.GetWatchedDirectory(out) && std::string(out.ToChar()) == "/tmp/watched");
        CHECK(!idle.Start());                                   // change flags still 0
    }
    const std::string folder = MakeFolder();
    CHECK(!folder.empty());
    std::ofstream(folder + "/old.ini") << "a";
    std::filesystem::create_directory(folder + "/sub");
    {   // the application's settings (file names, the folder itself)
        CountingTarget target;
        FileChangeNotification watcher;
        CHECK(StartWatching(watcher, folder, 1, 0, target) && watcher.IsStarted());
        CHECK(target.refs == 1);                                // the target is referenced
        CHECK(!watcher.SetChangeTypeFlags(2) && !watcher.SetOptionFlags(1) && !watcher.SetWatchedDirectory(cRZString("/x")));
        Settle();
        CHECK(target.notices == 0);                             // control: nothing changed, nothing reported
        std::ofstream(folder + "/old.ini", std::ios::app) << "b";
        std::ofstream(folder + "/sub/inner.so") << "lib";
        Settle();
        CHECK(target.notices == 0);                             // a write to an old file and the subtree are not watched
        {
            std::ofstream library(folder + "/new.so");
            library << "half";
            library.flush();
            Settle();
            CHECK(target.notices == 0);                         // a new file is reported once its writer closes it
        }
        CHECK(WaitFor(target.notices, 1) && target.lastSource == &watcher);
        const int after_new = target.notices;
        std::filesystem::rename(folder + "/new.so", folder + "/renamed.so");
        CHECK(WaitFor(target.notices, after_new + 1));          // a rename is a name change
        const int after_rename = target.notices;
        std::filesystem::remove(folder + "/renamed.so");
        CHECK(WaitFor(target.notices, after_rename + 1));       // and a deletion
        CHECK(watcher.Stop() && !watcher.IsStarted());
        CHECK(!watcher.Stop());                                 // already stopped
        CHECK(watcher.Shutdown() && target.refs == 0);          // the target released
        CHECK(watcher.SetChangeTypeFlags(1));                   // settable again once stopped
    }
    {   // last write (0x10) reports a write to an old file; the subtree option reports changes below
        CountingTarget target;
        FileChangeNotification watcher;
        CHECK(StartWatching(watcher, folder, 0x10, 1, target));
        Settle();
        std::ofstream(folder + "/sub/inner.so", std::ios::app) << "more";
        CHECK(WaitFor(target.notices, 1));
        watcher.Shutdown();
        CHECK(!watcher.IsStarted() && target.refs == 0);
    }
    {   // report once (option 2): the thread ends after the first change
        CountingTarget target;
        FileChangeNotification watcher;
        CHECK(StartWatching(watcher, folder, 1, 2, target));
        Settle();
        std::ofstream(folder + "/one.so") << "x";
        CHECK(WaitFor(target.notices, 1));
        for (int i = 0; i < 100 && watcher.IsStarted(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(!watcher.IsStarted());
        std::ofstream(folder + "/two.so") << "y";
        Settle();
        CHECK(target.notices == 1);
        CHECK(watcher.Start() && watcher.IsStarted());          // a second run of the same watcher
        watcher.Shutdown();
    }
    {   // a folder that does not exist: the thread ends without a report
        CountingTarget target;
        FileChangeNotification watcher;
        CHECK(StartWatching(watcher, folder + "/missing", 1, 0, target));
        for (int i = 0; i < 100 && watcher.IsStarted(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK(!watcher.IsStarted() && target.notices == 0);
    }
    {   // the destructor stops a running watcher
        CountingTarget target;
        {
            FileChangeNotification watcher;
            CHECK(StartWatching(watcher, folder, 1, 0, target));
        }
        CHECK(target.refs == 0);
    }
    std::error_code error;
    std::filesystem::remove_all(folder, error);
}

int main() {
    cRZString name("test");
    auto* mutex = new cRZMutex(name);
    CHECK(mutex->IsValid());
    CHECK(mutex->Lock());
    std::thread other([&] { CHECK(!mutex->TryLock()); });
    other.join();
    CHECK(mutex->Unlock());
    CHECK(mutex->TryLock() && mutex->Unlock());
    alignas(8) unsigned char handle[sizeof(pthread_mutex_t)];
    CHECK(mutex->GetMutexHandle(handle));
    CHECK(!mutex->Release());                       // destroys itself, reports false

    auto* signal = new cRZThreadSignal(1);
    CHECK(signal->IsValid() && signal->ManualReset() && signal->Unsignal());
    CHECK(signal->Signal() && signal->Broadcast());
    unsigned char event[sizeof(pthread_cond_t)];
    CHECK(signal->GetEventHandle(event));
    const int waited = signal->TimedWait(10);       // never locked mutex: reports "timed out" / error, not "signalled"
    CHECK(waited != 1);
    CHECK(!signal->Release());

    WatcherChecks();
    std::printf(failures ? "FAILED\n" : "OK\n");
    return failures != 0;
}
