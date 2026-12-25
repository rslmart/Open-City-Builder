// The small locks that both sides take (platform/PerfLog.h), each in the place where it is: another thread holds it until it has seen this
// one's wait for it under its own name. The driver's texture table also where it takes its lock again after an upload.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <optional>
#include <thread>

#include "app/DispatchShownWindows.h"
#include "app/NativeFonts.h"
#include "app/TextureCounts.h"
#include "audio/GZSndMgr.h"
#include "gz/GZFramework.h"
#include "gz/cGZMessageServer2.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "platform/WaitProbe.h"
#include "render/gd/TextureTable.h"
#include "render/scene/TextureRequests.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/DBSegment.h"
#include "sc4/EffectsRecord.h"

// The tick manager's save and load, which nothing here calls (sc4/DBSegment.cpp).
bool sc4::SC4IsGZSerializable(cIGZUnknown*) { return false; }
bool sc4::SC4ReadGZSerializable(cIGZIStream&, std::uint32_t, void**, bool) { return false; }
bool sc4::SC4WriteGZSerializable(cIGZOStream&, const cIGZUnknown*) { return false; }

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct platform::CountedLocksTest {
    static auto& Posts(cGZMessageServer2& server) { return server.queueLock_; }
    static auto& General(cGZMessageServer2& server) { return server.generalLock_; }
    static auto& Of(auto& owner) { return owner.mutex_; }
    static auto& Lock(auto& owner) { return owner.lock_; }
    static auto& Noted(auto& owner) { return owner.notedLock_; }
};

namespace {
template <class Mutex>
class Holder {   // has the mutex when it is made, until a wait of the side that made it is counted, or for 5 s
public:
    Holder(Mutex& mutex, CountedLockId id) : thread_([this, &mutex, id, side = OnMainThread()] {
        mutex.lock();
        has_ = true;
        for (const double end = PerfNowMs() + 5000; !seen_ && PerfNowMs() < end; std::this_thread::sleep_for(std::chrono::milliseconds(1)))
            seen_ = TakeLockWait(id, side).count == 1;
        mutex.unlock();
    }) {
        while (!has_) std::this_thread::yield();
    }
    bool Seen() { thread_.join(); return seen_; }

private:
    std::atomic<bool> has_{false}, seen_{false};
    std::thread thread_;
};
bool Counts(auto& mutex, CountedLockId id, const std::function<void()>& call) {
    TakeLockWait(id, OnMainThread());
    Holder holder(mutex, id);
    call();
    return holder.Seen();
}

struct Backend final : gd::ITextureBackend {
    std::function<void()> working;
    bool CreateSurface(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t) override { return true; }
    void DestroySurface(std::uint32_t) override {}
    bool UploadLevel(std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t, const std::uint8_t*, bool) override { working(); return true; }
};
}  // namespace

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // waits are counted with the log on only
    MarkMainThread();
    using Locks = CountedLocksTest;
    ToolReplies replies;
    CHECK(Counts(Locks::Of(replies), CountedLockId::Replies, [&] { replies.Run(); }));
    {
        cGZMessageServer2 server;
        CHECK(Counts(Locks::Posts(server), CountedLockId::Posts, [&] { server.GetMessageQueueSize(); }));
        CHECK(Counts(Locks::General(server), CountedLockId::General, [&] { server.SendGeneralMessages(); }));
    }
    scene::TextureRequests requests;
    std::thread([&] { CHECK(Counts(Locks::Of(requests), CountedLockId::TextureKeys, [&] { requests.Set({1, 2}, {}); })); }).join();   // the simulation's side
    sc4::cSC4EffectsRecords records;
    CHECK(Counts(Locks::Of(records), CountedLockId::Effects, [&] { records.Take(); }));

    native::DispatchShownWindows shown;
    std::vector<sc4::DispatchViewChildWindow> windows(2), seen;
    shown.Publish(true, cRZRect{1, 2, 3, 4}, windows);
    cRZRect area{};
    CHECK(windows.empty() && shown.Area(area) && area.right == 3);
    shown.Windows(seen);
    CHECK(seen.size() == 2);
    CHECK(Counts(Locks::Of(shown), CountedLockId::Shown, [&] { shown.Area(area); }));
    native::TextureCounts textures;
    native::TextureCounts::Rows rows{};
    CHECK(!textures.Take(rows));
    textures.Add(1, 7, {s3d::FshLevel{2, 2, std::vector<std::uint8_t>(16)}});
    CHECK(textures.Take(rows) && rows[1][7].count == 1 && rows[1][7].bytes == 16 && rows[1][7].bytes32 == 16 && !textures.Take(rows));
    CHECK(Counts(Locks::Of(textures), CountedLockId::TextureCounts, [&] { textures.Take(rows); }));
    native::FreeTypeFontHost fonts;
    CHECK(fonts.Ok() && Counts(native::g_freeType, CountedLockId::Fonts, [&] { CHECK(!fonts.NewFace("/no/such/font.ttf")); }));
    CHECK(Counts(PerfLogMutex(), CountedLockId::PerfLog, [] { PerfNote("counted"); }));
    {
        cGZFramework framework;
        void* service = nullptr;
        CHECK(Counts(Locks::Lock(framework), CountedLockId::Services, [&] { framework.GetSystemService(1, 1, &service); }));
        cGZCOM com(nullptr);
        CHECK(Counts(Locks::Lock(com), CountedLockId::Com, [&] { com.FreeUnusedLibraries(); }));
        cGZSndMgr sounds;
        CHECK(Counts(Locks::Lock(sounds), CountedLockId::Sounds, [&] { sounds.SystemSndID(1); }));
    }

    struct Window final : cIGZMessageTarget2, platform::TicksWithoutCity {
        bool QueryInterface(std::uint32_t, void**) override { return false; }
        std::uint32_t AddRef() override { return 2; }
        std::uint32_t Release() override { return 1; }
        bool DoMessage(cIGZMessage2*) override { return true; }
    } window;
    sc4::cSC4AnimationTickManager ticks;
    Backend backend;
    gd::cTextureTable table(&backend);
    gd::cTextureQueue queue(table);
    struct Idle final : CityWorkerHooks {
        bool CanTick() override { return false; }
        double MsUntilTick() override { return 0; }
        std::uint32_t Tick(std::uint32_t) override { return 0; }
    } idle;
    CityStartWorker(SimThreadMode::Normal, &idle);   // the table has a lock with a simulation thread only
    CHECK(Counts(Locks::Noted(ticks), CountedLockId::TickLists, [&] { ticks.AddTickableObject(&window, 0xc0); }));
    const std::uint32_t id = queue.NewTexture();
    CHECK(Counts(Locks::Of(queue), CountedLockId::Textures, [&] { queue.CreateTexture(id, 0, gd::kFmtARGB8888, 1, 1, 1, false); }));
    std::optional<Holder<gd::cTextureTable::Mutex>> holder;   // it comes in the middle of the upload: the lock is let go for that
    backend.working = [&] { TakeLockWait(CountedLockId::Textures, true); holder.emplace(Locks::Of(queue), CountedLockId::Textures); };
    const std::uint32_t white = 0xffffffff;
    CHECK(queue.LoadTextureLevel(id, 0, 0, 0, 1, 1, 3, 1, 1, &white, false) && holder && holder->Seen());
    CityShutdownRelease();
    if (failures == 0) std::printf("platform_countedlocks: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
