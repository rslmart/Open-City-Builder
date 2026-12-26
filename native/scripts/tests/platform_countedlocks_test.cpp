// The small locks that both sides take (platform/PerfLog.h), each in the place where it is: another thread holds it until it has seen this
// one's wait for it under its own name.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "app/DispatchShownWindows.h"
#include "app/NativeFonts.h"
#include "app/TextureCounts.h"
#include "audio/GZSndMgr.h"
#include "gz/GZFramework.h"
#include "gz/cGZMessageServer.h"
#include "gz/cGZMessageServer2.h"
#include "held_look.h"
#include "platform/CityLock.h"
#include "platform/ToolEvents.h"
#include "platform/WaitProbe.h"

using namespace platform;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

struct platform::CountedLocksTest {
    static auto& Posts(cGZMessageServer2& server) { return server.queueLock_; }
    static auto& General(cGZMessageServer2& server) { return server.generalLock_; }
    static auto& Notifications(cGZMessageServer& server) { return server.notificationLock_; }
    static auto& List(cGZMessageServer& server) { return server.listeners_; }
    static auto& List(cGZFramework& framework) { return framework.listed_; }
    static auto& List(cGZCOM& com) { return com.classes_; }
    static auto& List(cGZSndMgr& sounds) { return sounds.systemSounds_; }
    static auto& Of(auto& owner) { return owner.mutex_; }
    static auto& Lock(auto& owner) { return owner.lock_; }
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

// The call comes back while another thread, put aside there, has the mutex.
template <class Mutex>
bool GoesOnWhileHeld(Mutex& mutex, const std::function<void()>& call) {
    std::atomic<bool> held{false}, go{false}, late{false};
    std::thread holder([&] {
        const std::lock_guard lock(mutex);
        held = true;
        for (int i = 0; i < 5000 && !go; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        late = !go;
    });
    while (!held) std::this_thread::yield();
    call();
    go = true;
    holder.join();
    return !late;
}

// What a line of text is laid out and drawn with: each glyph's advance, place and picture, at the sizes of the city's signs and names.
std::vector<int> Glyphs(IFontFace& face) {
    std::vector<int> out;
    CHECK(face.SelectCharmap(0x756e6963));
    for (const std::uint32_t size : {10, 13, 16})
        for (const char* text : {"Mayor's House", "Willow & 5th Ave", "Fjord-Quay 1024"}) {
            CHECK(face.SetPixelSizes(size, size));
            int width = 0;
            for (const char* c = text; *c; ++c) {
                const auto glyph = face.LoadGlyph(face.GetCharIndex(static_cast<unsigned char>(*c)));
                CHECK(glyph && glyph->ConvertToBitmap(false));
                if (!glyph) continue;
                width += glyph->AdvanceX();
                const FontBitmap& bitmap = glyph->Bitmap();
                out.insert(out.end(), {static_cast<int>(glyph->AdvanceX()), static_cast<int>(bitmap.left), static_cast<int>(bitmap.top)});
                out.insert(out.end(), bitmap.buffer, bitmap.buffer + bitmap.rows * bitmap.pitch);
            }
            CHECK(width > 0);
            out.push_back(width);
        }
    return out;
}
}  // namespace

int main() {
    setenv("SC4_PERFLOG", "/dev/null", 1);   // waits are counted with the log on only
    MarkMainThread();
    using Locks = CountedLocksTest;
    {   // the tools' replies need none: in their order, a save's leave what stays, and that comes before what is said after it
        ToolReplies replies;
        std::vector<int> order;
        const auto say = [&](int i, bool stays) { replies.Make([&, i] { order.push_back(i); }, stays); };
        tAheadOfSave = true;
        say(1, true);
        say(2, false);
        tAheadOfSave = false;
        replies.Run(true);
        CHECK(order == std::vector<int>({2}));
        tAheadOfSave = true;
        say(3, false);
        tAheadOfSave = false;
        replies.Run();
        CHECK(order == std::vector<int>({2, 1, 3}));
    }
    {
        cGZMessageServer2 server;
        CHECK(Counts(Locks::Posts(server), CountedLockId::Posts, [&] { server.GetMessageQueueSize(); }));
        CHECK(Counts(Locks::General(server), CountedLockId::General, [&] { server.SendGeneralMessages(); }));
    }
    {   // the first server: a tip is sent while the other side, put aside there, is adding a listener (the sign tool), and the other way round
        struct Listener final : cIGZMessageTarget {
            std::atomic<int> refs{1}, heard{0};
            bool QueryInterface(std::uint32_t, void**) override { return false; }
            std::uint32_t AddRef() override { return static_cast<std::uint32_t>(++refs); }
            std::uint32_t Release() override { return static_cast<std::uint32_t>(--refs); }
            bool DoMessage(cGZMessage&) override { return ++heard > 0; }
        } tips, tool;
        cGZMessageServer first;
        first.AddNotification(&tips, 7);
        const auto send = [&] { for (int i = 0; i < 1000; ++i) first.MessageSend(cGZMessage{7, 0, 0, 0}); };
        CHECK(NobodyWaits(Locks::Notifications(first), Locks::List(first), send, [&] {
            CHECK(first.AddNotification(&tool, 7) && first.RemoveNotification(&tool, 7) && tool.refs == 2);   // let go with the first change behind the look
        }));
        CHECK(tool.refs == 1);
        std::thread comes([&] { for (int i = 0; i < 1000; ++i) first.AddNotification(&tool, 7), first.RemoveNotification(&tool, 7); });
        send();
        comes.join();
        first.AddNotification(&tips, 8), first.RemoveNotification(&tips, 8);
        CHECK(tips.heard == 2000 && tips.refs == 2 && tool.refs == 1);
    }
    {   // the shown windows need none: only the last picture's are found, and once it was looked at that one stays
        native::DispatchShownWindows shown;
        std::vector<sc4::DispatchViewChildWindow> windows(2), seen;
        cRZRect area{};
        CHECK(!shown.Area(area));
        shown.Publish(false, {}, windows);
        windows.assign(3, {});
        shown.Publish(true, cRZRect{1, 2, 3, 4}, windows);
        std::thread([&] {
            for (int i = 0; i < 2; ++i) {
                CHECK(shown.Area(area) && area.right == 3);
                shown.Windows(seen);
                CHECK(seen.size() == 3);
            }
        }).join();
    }
    native::TextureCounts textures;
    native::TextureCounts::Rows rows{};
    CHECK(!textures.Take(rows));
    textures.Add(1, 7, {s3d::FshLevel{2, 2, std::vector<std::uint8_t>(16)}});
    CHECK(textures.Take(rows) && rows[1][7].count == 1 && rows[1][7].bytes == 16 && rows[1][7].bytes32 == 16 && !textures.Take(rows));
    CHECK(Counts(Locks::Of(textures), CountedLockId::TextureCounts, [&] { textures.Take(rows); }));
    native::FreeTypeFontHost fonts;
    CHECK(fonts.Ok() && Counts(native::g_freeType, CountedLockId::Fonts, [&] { CHECK(!fonts.NewFace("/no/such/font.ttf")); }));
    {
        cGZFramework framework;
        CHECK(Counts(Locks::Lock(framework), CountedLockId::Services, [&] { framework.AddRef(); }));
        // a service is looked up while another thread has that lock, by two threads at once, and no reference is lost
        struct Service final : cRZSystemService {
            explicit Service(std::uint32_t id = 77) : cRZSystemService(id, 0) {}
            bool OnTick(std::uint32_t number) override { return last = number, ++ticks > 0; }
            bool OnIdle(std::uint32_t) override { return ++idles > 0; }
            std::atomic<int> ticks{0}, idles{0};
            std::atomic<std::uint32_t> last{0};
        };
        auto* const service = new Service;
        service->AddRef();
        CHECK(framework.AddSystemService(service));
        const std::uint32_t before = service->RefCount();
        const auto look = [&] {
            for (int i = 0; i < 20000; ++i) {
                void* found = nullptr;
                if (framework.GetSystemService(77, kGZIID_cIGZSystemService, &found)) static_cast<cIGZSystemService*>(found)->Release();
            }
        };
        CHECK(GoesOnWhileHeld(Locks::Lock(framework), [&] {
            std::thread other(look);
            look();
            other.join();
        }));
        // the services of a picture and those of a step tick meanwhile, each once a pass
        auto* const steps = new Service(79);
        steps->AddRef();
        CHECK(framework.AddToTick(service) && framework.AddToTick(steps) && framework.AddToOnIdle(service));
        constexpr std::uint32_t kPicture = 77, kStep = 79;
        CHECK(GoesOnWhileHeld(Locks::Lock(framework), [&] {
            std::thread other([&] { for (int i = 0; i < 1000; ++i) framework.TickServices(&kStep, 1); });
            for (int i = 0; i < 1000; ++i) framework.TickServices(&kPicture, 1);
            other.join();
            framework.TickService(kPicture);
        }));
        CHECK(service->ticks == 1001 && steps->ticks == 1000 && service->last == 2000 && service->idles > 0);
        CHECK(NobodyWaits(Locks::Lock(framework), Locks::List(framework), [&] { framework.TickServices(&kStep, 1), look(); }, [&] {
            CHECK(framework.RemoveFromTick(steps) && framework.AddToTick(steps));
        }));
        std::atomic<bool> stop{false};
        std::thread ticks([&] { while (!stop) framework.TickServices(&kStep, 1); });
        for (int i = 0; i < 200; ++i) {   // one comes and goes while the other side goes through the list
            auto* const comes = new Service(80);
            comes->AddRef();
            CHECK(framework.AddToTick(comes) && framework.RemoveFromTick(comes));
            comes->Release();   // goes now or, if the other one looks, with a later change
        }
        stop = true;
        ticks.join();
        CHECK(framework.RemoveFromTick(steps) && steps->Release() == 0 && framework.RemoveFromOnIdle(service) && framework.RemoveFromTick(service));
        void* none = nullptr;
        CHECK(service->RefCount() == before && !framework.GetSystemService(78, kGZIID_cIGZSystemService, &none));
        CHECK(framework.RemoveSystemService(service) && !framework.GetSystemService(77, kGZIID_cIGZSystemService, &none));
        CHECK(service->Release() == 0);
        cGZCOM com(nullptr);
        CHECK(Counts(Locks::Lock(com), CountedLockId::Com, [&] { com.FreeUnusedLibraries(); }));
        // a class is found, and its object made, while another thread has that lock (a new lot's number is waited for with it, up to a second);
        // and by two threads while a third registers more
        static std::atomic<int> made{0};
        struct Maker final : cRZCOMDllDirector {
            std::uint32_t GetDirectorID() const override { return 1; }
            Maker(std::uint32_t first, int count) {
                for (int i = 0; i < count; ++i) AddCls(first + static_cast<std::uint32_t>(i), +[](std::uint32_t, void** out) { *out = &made; return ++made > 0; });
            }
        } first(1000, 100), more(2000, 3000), empty(1000, 0);
        com.AddLoadedLibrary(cRZString("one"), &first);
        const auto make = [&] {
            for (std::uint32_t i = 0; i < 20000; ++i) {
                void* object = nullptr;
                if (!com.GetClassObject(1000 + i % 100, 1, &object) || !object) return false;
            }
            return true;
        };
        CHECK(NobodyWaits(Locks::Lock(com), Locks::List(com), [&] { CHECK(make()); }, [&] { com.AddLoadedLibrary(cRZString("none"), &empty); }));
        std::atomic<bool> theirs{false};
        std::thread other([&] { theirs = make(); });
        std::thread registers([&] { com.AddLoadedLibrary(cRZString("two"), &more); });
        CHECK(make());
        other.join();
        registers.join();
        void* object = nullptr;
        CHECK(theirs && made == 60000 && com.GetClassObject(4999, 1, &object) && object == &made);
        cGZSndMgr sounds;
        CHECK(Counts(Locks::Lock(sounds), CountedLockId::Sounds, [&] { sounds.SetSystemSndID(1, 5); }));
        CHECK(NobodyWaits(Locks::Lock(sounds), Locks::List(sounds), [&] { CHECK(sounds.SystemSndID(1) == 5 && sounds.SystemSndID(2) == 0); },   // a button's
                          [&] { sounds.SetSystemSndID(1, 5); }));
        std::thread sets([&] { for (std::int32_t i = 2; i < 3000; ++i) sounds.SetSystemSndID(i, 5); });
        for (std::int32_t i = 1; i < 3000; ++i) CHECK((sounds.SystemSndID(i) | 5) == 5);
        sets.join();
    }

    struct Idle final : CityWorkerHooks {
        bool CanTick() override { return false; }
        double MsUntilTick() override { return 0; }
        std::uint32_t Tick(std::uint32_t) override { return 0; }
    } idle;
    CityStartWorker(SimThreadMode::Normal, &idle);
    {   // the simulation thread's fonts have a library of their own: it opens and draws while another thread has the windows' lock, to the same widths and pictures
        const char* game = std::getenv("SC4_TEST_GAME_DIR");
        const std::string file = std::string(game ? game : "") + "/Fonts/Arial MT.mxf";   // hinted otherwise by FreeType's default interpreter, in width too
        const auto windows = fonts.NewFace(file);
        if (!windows) std::printf("platform_countedlocks: no %s, the two libraries' glyphs are not compared\n", file.c_str());
        const std::vector<int> theirs = windows ? Glyphs(*windows) : std::vector<int>();
        std::vector<int> city;
        std::atomic<bool> done{false};
        std::unique_lock lock(native::g_freeType);
        std::thread simulation([&] {
            CHECK(!fonts.NewFace("/no/such/font.ttf"));
            if (const auto face = fonts.NewFace(file)) city = Glyphs(*face);
            done = true;
        });
        for (int i = 0; i < 5000 && !done; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(done);
        lock.unlock();
        simulation.join();
        CHECK(city == theirs);
        const auto draws = [&] {   // both at once: a library has a list of its open fonts
            for (int i = 0; windows && i < 100; ++i) {
                const auto face = fonts.NewFace(file);
                CHECK(face && (i % 20 || Glyphs(*face) == theirs));
            }
        };
        std::thread both(draws);
        draws();
        both.join();
    }
    CityShutdownRelease();
    if (failures == 0) std::printf("platform_countedlocks: all checks passed\n");
    return failures == 0 ? 0 : 1;
}
