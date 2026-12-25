// Observable behaviour of the driver's texture table: handle allocation / reuse, creation limits, parameters, alpha queries and
// the pixel conversions of LoadTextureLevel; and the upload queue the simulation thread uses (built-in mod "simthread"): the
// backend sees the operations in the order the city lock changed hands, and no thread waits while the backend works.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/wait.h>
#include <unistd.h>

#include "platform/CityLock.h"
#include "platform/PictureCount.h"
#include "render/gd/TextureTable.h"
#include "app/FshTexture.h"
#include "s3d/FSH.h"

using namespace gd;
static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Recorder final : ITextureBackend {
    struct Surf { std::uint32_t format, w, h, mips; std::map<std::uint32_t, std::vector<std::uint8_t>> levels; };
    std::map<std::uint32_t, Surf> surfaces;
    int created = 0, destroyed = 0, uploads = 0;
    std::vector<std::string> events;   // "create ID", "destroy ID", "load ID FIRSTBYTE", in order
    std::function<void()> working;     // called inside each operation, once it is in `events`
    void Event(std::string e) { events.push_back(std::move(e)); if (working) working(); }
    bool CreateSurface(std::uint32_t id, std::uint32_t f, std::uint32_t w, std::uint32_t h, std::uint32_t m) override { surfaces[id] = {f, w, h, m, {}}; ++created; Event("create " + std::to_string(id)); return true; }
    void DestroySurface(std::uint32_t id) override { surfaces.erase(id); ++destroyed; Event("destroy " + std::to_string(id)); }
    bool UploadLevel(std::uint32_t id, std::uint32_t level, std::uint32_t, std::uint32_t, std::uint32_t rw, std::uint32_t rh, const std::uint8_t* d, bool compressed) override {
        ++uploads;
        auto& s = surfaces[id];
        const std::uint32_t w = rw, h = rh;
        const std::size_t n = compressed ? ((w + 3) / 4) * ((h + 3) / 4) * (s.format == kFmtDXT1 ? 8 : 16) : std::size_t(w) * h * 4;
        s.levels[level].assign(d, d + n);
        Event("load " + std::to_string(id) + " " + std::to_string(d[0]));
        return true;
    }
};
// The two driver calls native::CreateFshTexture makes, onto the table (as the drivers route them).
struct TableDriver {
    cTextureTable& table;
    std::vector<std::string> calls;   // "create FORMAT WxH LEVELS", "load LEVEL WxH FORMAT TYPE FIRSTBYTE"
    std::uint32_t CreateTexture(std::uint32_t format, std::uint32_t w, std::uint32_t h, std::uint32_t mips, std::uint32_t hint) {
        calls.push_back("create " + std::to_string(format) + " " + std::to_string(w) + "x" + std::to_string(h) + " " + std::to_string(mips));
        const std::uint32_t id = table.NewTexture();
        return table.CreateTexture(id, hint, format, w, h, mips) ? id : 0;
    }
    void LoadTextureLevel(std::uint32_t id, std::uint32_t level, std::uint32_t x, std::uint32_t y, std::uint32_t w, std::uint32_t h,
                          std::uint32_t format, std::uint32_t type, std::uint32_t row, const void* pixels) {
        calls.push_back("load " + std::to_string(level) + " " + std::to_string(w) + "x" + std::to_string(h) + " " + std::to_string(format) + " " +
                        std::to_string(type) + " " + std::to_string(static_cast<const std::uint8_t*>(pixels)[0]));
        CHECK(table.LoadTextureLevel(id, level, x, y, w, h, format, type, row, pixels));
    }
};
// An FSH file of one frame; `levels` more levels, each on a multiple of 16 bytes.
std::vector<std::uint8_t> Fsh(std::uint8_t code, std::uint8_t w, std::uint8_t h, std::uint8_t levels, const std::vector<std::uint8_t>& pixels) {
    std::vector<std::uint8_t> v(40, 0);
    std::memcpy(v.data(), "SHPI", 4);
    v[8] = 1; v[20] = 24; v[24] = code; v[28] = w; v[30] = h; v[39] = std::uint8_t(levels << 4);
    v.insert(v.end(), pixels.begin(), pixels.end());
    const auto total = static_cast<std::uint32_t>(v.size());
    std::memcpy(&v[4], &total, 4);
    return v;
}
// The simulation thread's tick (a fake one, on a real city lock): a texture made and loaded with pattern A, another deleted.
struct UploadTick final : platform::CityWorkerHooks {
    cTextureTable* table = nullptr;
    cTextureQueue* queue = nullptr;
    std::uint32_t x = 0, y = 0, other = 0;
    bool done = false, yStillValid = false, xNotYetThere = false;
    std::atomic<int> steps{0}, ticks{0};   // ticks that only take the city, wanted; all that ran
    bool CanTick() override { return !done || steps > 0; }
    double MsUntilTick() override { return 0.0; }
    std::uint32_t Tick(std::uint32_t) override {
        if (done) { --steps; ++ticks; return 0; }
        const std::uint8_t a[4] = {0xaa, 0xaa, 0xaa, 0xaa};
        x = queue->NewTexture();
        queue->CreateTexture(x, 0, kFmtARGB8888, 1, 1, 1, true);
        queue->LoadTextureLevel(x, 0, 0, 0, 1, 1, 3, 1, 0, a, true);
        queue->FreeTexture(y, true);
        other = queue->NewTexture();   // the deleted handle is not handed out while its delete is queued
        yStillValid = queue->IsValid(y) && other != y;
        xNotYetThere = queue->IsValid(x) && !table->HasTexture(x);
        done = true;
        ++ticks;
        return 1;
    }
};
cTextureQueue* g_queue = nullptr;
void RunQueue() { if (g_queue) g_queue->Run(); }   // the reacquire hook (the driver's RunUploads)
}  // namespace

// While a picture is kept, what waited is deleted some at a time for each picture that is taken, in order, whoever asked for it.
void TestDeletesInPieces(Recorder& rec, cTextureQueue& queue) {
    constexpr std::size_t kMost = cTextureQueue::kDeletesPerPicture;
    std::vector<std::uint32_t> ids(kMost * 2 + 5);
    for (std::uint32_t& id : ids) {
        id = queue.NewTexture();
        CHECK(queue.CreateTexture(id, 0, kFmtARGB8888, 1, 1, 1, false));
    }
    const auto gone = [&] {   // the first ones, and no other
        std::size_t n = 0;
        while (n < ids.size() && rec.surfaces.count(ids[n]) == 0) ++n;
        for (std::size_t i = n; i < ids.size(); ++i) CHECK(rec.surfaces.count(ids[i]) == 1 && queue.IsValid(ids[i]));
        return n;
    };
    const auto take = [&] {
        platform::PictureBegins();
        platform::PictureTaken(true);
    };
    take();
    for (std::size_t i = 0; i < ids.size(); ++i) queue.FreeTexture(ids[i], i >= kMost);   // a part of them through the queue
    queue.Run();
    CHECK(gone() == 0);
    cTextureQueue::longestDeletes = 0.0;
    take();
    for (int run = 0; run < 3; ++run) {   // a turn runs the queue more than once
        queue.Run();
        CHECK(gone() == kMost);
    }
    CHECK(cTextureQueue::longestDeletes > 0.0);
    take();
    queue.Run();
    CHECK(gone() == 2 * kMost);
    take();
    queue.Run();
    CHECK(gone() == ids.size());
    platform::PictureTaken(false);
}

// While the backend works on a run's operation (the main thread is inside it), a second thread's queries and queued calls finish; it
// sees each texture as it was before the operation or after it; what it queues runs next, in its order; a handle whose delete is
// queued or under way is not handed out. The caller has a worker running that does not tick, and an empty queue.
void TestCallsDuringRun(Recorder& rec, cTextureQueue& queue) {
    const auto load = [&](std::uint32_t id, std::uint8_t v, bool queued) {
        const std::uint8_t px[4] = {v, v, v, v};
        return queue.LoadTextureLevel(id, 0, 0, 0, 1, 1, 3, 1, 0, px, queued);
    };
    const std::uint32_t y = queue.NewTexture(), x = queue.NewTexture();
    CHECK(queue.CreateTexture(y, 0, kFmtARGB8888, 1, 1, 1, false));
    queue.CreateTexture(x, 0, kFmtARGB8888, 1, 1, 1, true);
    load(x, 1, true);
    queue.FreeTexture(y, true);
    const std::string xs = std::to_string(x), ys = std::to_string(y);
    rec.events.clear();
    std::vector<std::future<void>> calls;   // on a failure they end after the run
    std::vector<std::string> seen;          // per operation: is there an x, has it alpha, is y valid
    std::vector<std::uint32_t> taken;
    bool finished = true;
    rec.working = [&] {
        if (!finished) return;
        const auto step = std::uint8_t(rec.events.size());
        calls.push_back(std::async(std::launch::async, [&, step] {
            TextureParams p;
            seen.push_back(std::to_string(queue.HasTexture(x)) + std::to_string(queue.HasAlpha(x)) + std::to_string(queue.IsValid(y)));
            queue.Params(x, p);
            taken.push_back(queue.NewTexture());
            load(x, std::uint8_t(10 + step), true);
            if (step == 3) {
                queue.CreateTexture(taken[0], 0, kFmtARGB8888, 0, 1, 1, true);   // fails: no width
                queue.FreeTexture(x, true);
            }
        }));
        finished = calls.back().wait_for(std::chrono::seconds(5)) == std::future_status::ready;
    };
    CHECK(queue.Run() == 0);
    rec.working = nullptr;
    for (auto& c : calls) c.wait();
    CHECK(finished);   // nobody waited for the backend
    CHECK((rec.events == std::vector<std::string>{"create " + xs, "load " + xs + " 1", "destroy " + ys}));
    CHECK((seen == std::vector<std::string>{"001", "111", "111"}));
    CHECK(taken.size() == 3 && taken[0] != y && taken[1] != y && taken[2] != y);
    CHECK(!queue.Empty() && queue.HasTexture(x) && !queue.IsValid(y) && queue.NewTexture() == y);
    // the calls made during the run come next, before an operation of the main thread that runs at once
    rec.events.clear();
    CHECK(!load(x, 99, false));   // x is deleted by then
    CHECK((rec.events == std::vector<std::string>{"load " + xs + " 11", "load " + xs + " 12", "load " + xs + " 13", "destroy " + xs}));
    queue.CreateTexture(taken[0], 0, kFmtARGB8888, 0, 1, 1, true);
    load(taken[0], 1, true);
    CHECK(queue.Run() == 2 && queue.Empty());   // failures are counted
    // a run or an operation at once from inside a run leaves the outer run alone: each of its operations runs once, in order
    rec.events.clear();
    load(taken[1], 1, true);   // (no surface: fails)
    queue.CreateTexture(taken[1], 0, kFmtARGB8888, 1, 1, 1, true);
    load(taken[1], 2, true);
    load(taken[1], 3, true);
    bool nested = false;
    rec.working = [&] {   // once, inside the create
        if (std::exchange(nested, true)) return;
        load(0, 4, true);
        CHECK(queue.Run() == 0 && load(0, 5, false) && !queue.Empty());
    };
    CHECK(queue.Run() == 1);
    rec.working = nullptr;
    CHECK(queue.Run() == 0 && queue.Empty());
    const std::string ts = std::to_string(taken[1]);
    CHECK((rec.events == std::vector<std::string>{"create " + ts, "load 0 5", "load " + ts + " 2", "load " + ts + " 3", "load 0 4"}));
    // a DXT5 texture's blocks, whole, though the caller's buffer is gone by the run
    std::vector<std::uint8_t> blocks(4 * 16, 7);
    queue.CreateTexture(taken[1], 0, kFmtDXT5, 8, 8, 2, true);
    queue.LoadTextureLevel(taken[1], 0, 0, 0, 8, 8, 10, 0, 8, blocks.data(), true);
    queue.LoadTextureLevel(taken[1], 1, 0, 0, 4, 4, 10, 0, 4, blocks.data(), true);
    std::fill(blocks.begin(), blocks.end(), std::uint8_t(0));
    CHECK(queue.Run() == 0 && rec.surfaces[taken[1]].levels[0] == std::vector<std::uint8_t>(64, 7) &&
          rec.surfaces[taken[1]].levels[1] == std::vector<std::uint8_t>(16, 7));
}

// The city stays free while the driver works: the frame that goes for its turn runs the uploads first, and a tick takes the city, whole,
// in the middle of one. The delete waits for the turn.
void TestCityFreeDuringUpload(Recorder& rec, cTextureQueue& queue, UploadTick& tick) {
    tick.y = queue.NewTexture();
    CHECK(queue.CreateTexture(tick.y, 0, kFmtARGB8888, 1, 1, 1, false));
    platform::SetCityReacquireHook(&RunQueue, &RunQueue);
    rec.events.clear();
    const auto waitTicks = [&](int n) {
        const double end = platform::PerfNowMs() + 5000;
        while (tick.ticks < n && platform::PerfNowMs() < end) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return tick.ticks >= n;
    };
    int stepped = 0;
    {
        const platform::CityLoop loop;
        const platform::NestScope nest;
        CHECK(platform::CityBeginFrame(true, false));   // it has the city still
        const int before = tick.ticks;
        tick.done = false;
        platform::CityEndFrame();
        CHECK(waitTicks(before + 1) && rec.events.empty());
        rec.working = [&] {
            if (rec.events.size() > 2) return;   // the create, the load
            const int now = tick.ticks;
            tick.steps = 1;
            platform::citylock::Wake(platform::CityLockData());
            stepped += waitTicks(now + 1);
        };
        while (!platform::CityBeginFrame(true, true)) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        rec.working = nullptr;
        CHECK(stepped == 2);
        const std::string x = std::to_string(tick.x);
        CHECK((rec.events == std::vector<std::string>{"create " + x, "load " + x + " 170", "destroy " + std::to_string(tick.y)}));
        platform::CityEndFrame();
    }
    platform::SetCityReacquireHook(nullptr);
}

// The order test: the worker's queued create X / load X with A / delete Y reach the backend when the main thread takes the lock
// back, before the main thread's own load of X with B; and Y is handed out again only after its delete reached the backend.
void TestUploadOrder() {
    platform::MarkMainThread();
    Recorder rec;
    cTextureTable table(&rec);
    cTextureQueue queue(table);
    table.Init();
    UploadTick tick;
    tick.table = &table;
    tick.queue = &queue;
    tick.y = queue.NewTexture();
    CHECK(queue.CreateTexture(tick.y, 0, kFmtARGB8888, 1, 1, 1, false));
    rec.events.clear();
    g_queue = &queue;
    platform::SetCityReacquireHook(&RunQueue);
    platform::CityStartWorker(platform::SimThreadMode::Normal, &tick);
    {
        platform::CityReleaseWindow window;   // the worker ticks while the main thread is released
        window.WaitForDay(5000);
        CHECK(tick.done && rec.events.empty());   // nothing reached the backend from the worker
    }
    // the main thread has the lock back: the queue ran first
    const std::uint8_t b[4] = {0xbb, 0xbb, 0xbb, 0xbb};
    CHECK(queue.LoadTextureLevel(tick.x, 0, 0, 0, 1, 1, 3, 1, 0, b, false));
    const std::uint32_t reused = queue.NewTexture();
    const std::string x = std::to_string(tick.x), y = std::to_string(tick.y);
    const std::vector<std::string> want = {"create " + x, "load " + x + " 170", "destroy " + y, "load " + x + " 187"};
    CHECK(rec.events == want);
    CHECK(tick.yStillValid && tick.xNotYetThere && reused == tick.y && queue.Empty());
    // without the reacquire's run (a frame's free part): the queue runs while the city is released, and an operation that runs at once
    // runs what was queued before it first
    platform::SetCityReacquireHook(nullptr);
    rec.events.clear();
    tick.y = reused;
    for (const bool released : {true, false}) {
        tick.done = false;
        platform::CityReleaseWindow window;
        window.WaitForDay(5000);
        CHECK(tick.done);
        if (released) CHECK(queue.Run() == 0 && queue.Empty() && !rec.events.empty());
        tick.y = tick.other;
    }
    CHECK(!queue.Empty());
    rec.events.clear();
    CHECK(queue.LoadTextureLevel(tick.x, 0, 0, 0, 1, 1, 3, 1, 0, b, false));
    CHECK(queue.Empty() && !rec.events.empty() && rec.events.back() == "load " + std::to_string(tick.x) + " 187" && rec.events.size() >= 3);
    // a paint without a turn makes its textures at once; what the simulation deleted meanwhile (the kept picture may show it) goes in the next turn
    CHECK(queue.CreateTexture(tick.y, 0, kFmtARGB8888, 1, 1, 1, false));
    const std::string gone = "destroy " + std::to_string(tick.y);
    std::uint32_t own = 0;
    rec.events.clear();
    tick.done = false;
    {
        platform::CityReleaseWindow window;
        window.WaitForDay(5000);
        const platform::PaintScope paint(true);
        own = queue.NewTexture();
        CHECK(tick.done && queue.CreateTexture(own, 0, kFmtARGB8888, 1, 1, 1, false) && rec.events.back() == "create " + std::to_string(own));
        CHECK(std::find(rec.events.begin(), rec.events.end(), gone) == rec.events.end() && queue.IsValid(tick.y));
        // a window deletes a texture that the kept picture may name too: it stays, and the next one made gets another name
        queue.FreeTexture(own, false);
        const std::uint32_t next = queue.NewTexture();
        CHECK(rec.surfaces.count(own) == 1 && next != own && next != tick.y);
    }
    queue.Run();   // the turn: a new picture comes
    CHECK(std::count(rec.events.begin(), rec.events.end(), gone) == 1 && !queue.IsValid(tick.y));
    CHECK(rec.surfaces.count(own) == 0 && queue.NewTexture() == own);
    // while a picture is kept a texture stays until one is taken that was begun after its delete, with the city or without
    const auto lives = [&](std::uint32_t id) { return queue.Run() == 0 && queue.IsValid(id); };
    platform::PictureBegins();
    platform::PictureTaken(true);
    queue.FreeTexture(own, false);
    CHECK(lives(own));
    platform::PictureBegins();
    CHECK(lives(own));   // that one is not taken yet
    platform::PictureTaken(true);
    CHECK(!lives(own) && queue.NewTexture() == own);
    queue.FreeTexture(own, true);
    CHECK(lives(own));
    platform::PictureTaken(false);
    CHECK(!lives(own) && queue.NewTexture() == own);
    TestDeletesInPieces(rec, queue);
    TestCallsDuringRun(rec, queue);
    TestCityFreeDuringUpload(rec, queue, tick);
    platform::CityShutdownRelease();
    g_queue = nullptr;
}

// The thread check (OCB_THREADCHECK, as the tests build): with a simulation thread running and the city lock released, a
// main-thread call that changes the table aborts. Run in a forked child, its stderr read back through a pipe.
void TestUnlockedMutationAborts(bool freePartWithLock) {
    int fds[2];
    CHECK(pipe(fds) == 0);
    const pid_t child = fork();
    if (child == 0) {
        dup2(fds[1], 2);
        platform::MarkMainThread();
        Recorder rec;
        cTextureTable table(&rec);
        cTextureQueue queue(table);
        UploadTick idle;
        idle.done = true;   // CanTick false: the worker only sleeps
        platform::CityStartWorker(platform::SimThreadMode::Normal, &idle);
        if (freePartWithLock) {
            platform::CityFreePart part(false);   // lockstep: the lock is held, but the work must not need it
            queue.NewTexture();
        }
        platform::CityReleaseWindow window;
        queue.NewTexture();   // cGLGDriver::GenTextures' call, without the lock
        _exit(0);
    }
    close(fds[1]);
    char buf[256] = {};
    std::string err;
    for (ssize_t n; (n = read(fds[0], buf, sizeof buf)) > 0;) err.append(buf, std::size_t(n));
    close(fds[0]);
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    CHECK(err.find(freePartWithLock ? "thread check: cTextureQueue::NewTexture reached while a picture is prepared"
                                    : "thread check: cTextureQueue::NewTexture reached without the city lock") != std::string::npos);
    std::printf("unlocked mutation: %s", err.c_str());
}

int main() {
    {   // the check for freed numbers (on in this build): none is given out again, and a bind of one is told
        Recorder rec;
        cTextureTable t(&rec);
        t.Init();
        CHECK(cTextureTable::checkFreed && t.NewTexture() == 1 && !t.HasAlpha(1));
        t.FreeTexture(1);
        CHECK(t.NewTexture() == 2 && cTextureTable::freedBinds == 0);
        t.HasAlpha(1);
        t.HasAlpha(2);
        CHECK(cTextureTable::freedBinds == 1);
    }
    cTextureTable::checkFreed = false;   // from here on the game's own rule
    TestUnlockedMutationAborts(false);
    TestUnlockedMutationAborts(true);
    TestUploadOrder();
    Recorder rec;
    cTextureTable t(&rec);
    t.Init();
    CHECK(t.IsValid(0) && t.HasTexture(0) && !t.IsValid(1));
    CHECK(rec.surfaces[0].levels[0].size() == 4 && rec.surfaces[0].levels[0][0] == 255 && rec.surfaces[0].levels[0][3] == 255);   // opaque white
    // handles: sequential, LIFO reuse, no surface until created
    CHECK(t.NewTexture() == 1 && t.NewTexture() == 2 && t.NewTexture() == 3);
    CHECK(t.IsValid(2) && !t.HasTexture(2));
    t.FreeTexture(1);
    t.FreeTexture(3);
    CHECK(!t.IsValid(1) && !t.IsValid(3));
    CHECK(t.NewTexture() == 3 && t.NewTexture() == 1 && t.NewTexture() == 4);   // most recently freed first
    t.FreeTexture(99);                                                          // out of range: ignored
    CHECK(t.IsValid(4));
    // creation limits
    CHECK(!t.CreateTexture(50, 0, kFmtARGB8888, 8, 8, 1));                      // never allocated
    CHECK(!t.CreateTexture(1, 0, kFmtARGB8888, 4097, 8, 1) && !t.HasTexture(1));
    CHECK(!t.CreateTexture(1, 0, kFmtARGB8888, 0, 8, 1));
    CHECK(t.CreateTexture(1, 0, kFmtARGB8888, 4096, 1, 1) && t.HasTexture(1));
    CHECK(t.CreateTexture(2, 0, kFmtARGB4444, 4, 4, 3));
    // alpha: every format but RGB565 and RGB888 (0x10060bd20 compares the format's number)
    CHECK(t.HasAlpha(1) && t.HasAlpha(2));
    CHECK(t.CreateTexture(4, 0, kFmtARGB1555, 4, 4, 1) && t.HasAlpha(4));
    t.NewTexture();
    CHECK(t.CreateTexture(5, 0, kFmtRGB565, 4, 4, 1) && !t.HasAlpha(5));
    CHECK(!t.HasAlpha(77));
    // parameters
    TextureParams p;
    CHECK(t.GetTextureParams(2, p) && p.magFilter == 0 && p.minFilter == 0 && p.wrapS == 3 && p.wrapT == 3);
    CHECK(t.SetTextureParam(2, 1, 7) && t.SetTextureParam(2, 3, 2) && !t.SetTextureParam(2, 4, 1) && !t.SetTextureParam(99, 0, 1));
    t.GetTextureParams(2, p);
    CHECK(p.minFilter == 7 && p.wrapT == 2 && p.magFilter == 0);
    CHECK(!t.GetTextureParams(99, p));

    // ---- LoadTextureLevel ----
    // 8888 (BGRA bytes) into ARGB8888: unchanged
    CHECK(t.CreateTexture(1, 0, kFmtARGB8888, 2, 2, 1));
    const std::uint8_t px[16] = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150, 160};
    CHECK(t.LoadTextureLevel(1, 0, 0, 0, 2, 2, 3, 1, 0, px));
    CHECK(std::memcmp(rec.surfaces[1].levels[0].data(), px, 16) == 0);
    // same source into a 4444 texture: each channel truncated to 4 bits and re-expanded
    CHECK(t.LoadTextureLevel(2, 0, 0, 0, 2, 2, 3, 1, 0, px));
    // texture 2 is 4x4 with 3 mips; only the first uploaded 2x2 region matters for the check of precision
    const auto& l = rec.surfaces[2].levels[0];
    CHECK(l[0] == 0x00 && l[1] == 0x11 && l[2] == 0x11 && l[3] == 0x22);   // B,G,R,A = 10,20,30,40 -> nibbles 0,1,1,2 expanded
    // levels beyond the mip count fail, level 0 never does
    CHECK(!t.LoadTextureLevel(2, 3, 0, 0, 1, 1, 3, 1, 0, px));
    CHECK(t.LoadTextureLevel(2, 2, 0, 0, 1, 1, 3, 1, 0, px));
    CHECK(!t.LoadTextureLevel(2, 1, 0, 0, 2, 2, 5, 1, 0, px));              // unsupported (format, type)
    CHECK(!t.LoadTextureLevel(3, 0, 0, 0, 2, 2, 3, 1, 0, px));              // valid handle without a surface
    CHECK(!t.LoadTextureLevel(88, 0, 0, 0, 2, 2, 3, 1, 0, px));
    // 565 source (type 14) into 8888 expands with bit replication
    CHECK(t.CreateTexture(5, 0, kFmtARGB8888, 1, 1, 1));
    const std::uint16_t red565 = 0xf800;   // RGB565 "REV RGB": R in the top bits as the converter reads it
    CHECK(t.LoadTextureLevel(5, 0, 0, 0, 1, 1, 2, 14, 0, &red565));
    CHECK(rec.surfaces[5].levels[0][2] == 255 && rec.surfaces[5].levels[0][1] == 0 && rec.surfaces[5].levels[0][0] == 0);
    // row length (in source pixels) skips the padding between rows
    CHECK(t.CreateTexture(5, 0, kFmtARGB8888, 2, 2, 1));
    const std::uint32_t wide[8] = {1, 2, 99, 99, 3, 4, 99, 99};   // 2 pixels per row used, row pitch 4
    CHECK(t.LoadTextureLevel(5, 0, 0, 0, 2, 2, 3, 1, 4, wide));
    std::uint32_t got[4];
    std::memcpy(got, rec.surfaces[5].levels[0].data(), 16);
    CHECK(got[0] == 1 && got[1] == 2 && got[2] == 3 && got[3] == 4);
    // compressed: only matching block format, whole levels only
    CHECK(t.CreateTexture(5, 0, kFmtDXT1, 8, 8, 2));
    std::uint8_t blocks[32];
    for (int i = 0; i < 32; ++i) blocks[i] = static_cast<std::uint8_t>(i);
    CHECK(t.LoadTextureLevel(5, 0, 0, 0, 8, 8, 7, 1, 0, blocks));          // DXT1 source (format 7, type 1)
    CHECK(rec.surfaces[5].levels[0].size() == 32 && rec.surfaces[5].levels[0][31] == 31);
    const int before = rec.uploads;
    CHECK(t.LoadTextureLevel(5, 0, 4, 0, 4, 4, 7, 1, 0, blocks) && rec.uploads == before);   // partial write: succeeds, copies nothing
    CHECK(!t.LoadTextureLevel(5, 0, 0, 0, 8, 8, 9, 1, 0, blocks));          // DXT3 source into a DXT1 texture
    CHECK(!t.LoadTextureLevel(5, 0, 0, 0, 8, 8, 3, 1, 0, px));              // uncompressed source into a DXT texture
    // freeing destroys the surface and recycles the handle
    const int d = rec.destroyed;
    t.FreeTexture(5);
    CHECK(rec.destroyed == d + 1 && !t.IsValid(5));
    // an FSH frame with 2 more mip levels uploads as one 3-level texture, every level (SetBindingImageData @ 0x10030724e)
    {
        std::vector<std::uint8_t> fsh(16 + 8 + 16, 0);
        std::memcpy(fsh.data(), "SHPI", 4);
        fsh[8] = 1;                                                  // one entry
        fsh[20] = 24;                                                // at offset 24
        fsh[24] = 0x7d;                                              // ARGB8888
        fsh[28] = 8; fsh[30] = 8;                                    // 8 x 8
        fsh[39] = 2u << 4;                                           // misc top nibble: 2 more levels
        for (int l = 0, side = 8; l < 3; ++l, side /= 2)
            for (int i = 0; i < side * side; ++i) fsh.insert(fsh.end(), {std::uint8_t(10 * l + 1), 0, 0, 255});   // B = 1, 11, 21
        const std::uint32_t total = static_cast<std::uint32_t>(fsh.size());
        std::memcpy(&fsh[4], &total, 4);
        s3d::FshFile file;
        std::vector<s3d::FshLevel> levels;
        CHECK(file.Open(fsh.data(), fsh.size()) && file.DecodeLevels(0, levels));
        TableDriver driver{t, {}};
        const int before = rec.uploads;
        const std::uint32_t id = native::CreateFshTexture(driver, levels);
        CHECK(id != 0 && rec.surfaces[id].mips == 3 && rec.surfaces[id].w == 8 && rec.surfaces[id].h == 8);
        CHECK(rec.uploads == before + 3 && rec.surfaces[id].levels.size() == 3);
        CHECK(rec.surfaces[id].levels[0].size() == 256 && rec.surfaces[id].levels[1].size() == 64 && rec.surfaces[id].levels[2].size() == 16);
        CHECK(rec.surfaces[id].levels[0][0] == 1 && rec.surfaces[id].levels[1][0] == 11 && rec.surfaces[id].levels[2][0] == 21);   // BGRA
    }
    // DXT frames go up as their blocks, every level, when the driver takes S3TC (CreateNewBinding @ 0x100306ede)
    {
        using Calls = std::vector<std::string>;
        const auto upload = [&](const std::vector<std::uint8_t>& bytes, bool pixels, std::uint32_t& id) {
            s3d::FshFile file;
            std::vector<s3d::FshLevel> levels;
            CHECK(file.Open(bytes.data(), bytes.size()) && (pixels ? file.DecodeLevels(0, levels) : native::ReadFshLevels(file, 0, levels)));
            TableDriver driver{t, {}};
            id = native::CreateFshTexture(driver, levels);
            return driver.calls;
        };
        RendererFacts facts;
        facts.dxt = true;
        SetRendererFacts(facts);
        std::uint32_t id = 0;
        const std::vector<std::uint8_t> red = {0x00, 0xf8, 0, 0, 0, 0, 0, 0};   // a DXT1 block, all of its first colour
        CHECK(upload(Fsh(0x60, 4, 4, 0, red), false, id) == Calls({"create 5 4x4 1", "load 0 4x4 8 0 0"}));
        CHECK(rec.surfaces[id].levels[0] == red && t.HasAlpha(id));
        // DXT3, 8x8 and its three levels: 64 bytes, then a block of 16 for each, the 2x2 and the 1x1 too
        std::vector<std::uint8_t> chain(64 + 3 * 16, 1);
        for (int l = 1; l < 4; ++l) std::fill_n(chain.begin() + 48 + l * 16, 16, std::uint8_t(l + 1));
        CHECK(upload(Fsh(0x61, 8, 8, 3, chain), false, id) ==
              Calls({"create 6 8x8 4", "load 0 8x8 9 0 1", "load 1 4x4 9 0 2", "load 2 2x2 9 0 3", "load 3 1x1 9 0 4"}));
        CHECK(rec.surfaces[id].levels[0].size() == 64 && rec.surfaces[id].levels[3] == std::vector<std::uint8_t>(16, 4));
        // sides that are no multiple of four: whole blocks under the frame's own size (the game's one is 2x2)
        CHECK(upload(Fsh(0x60, 2, 2, 0, red), false, id) == Calls({"create 5 2x2 1", "load 0 2x2 8 0 0"}) && rec.surfaces[id].levels[0] == red);
        // a tinted texture asks for the pixels, and a driver without S3TC gets them: B, G, R, A
        const Calls decoded = {"create 4 4x4 1", "load 0 4x4 3 1 0"};
        CHECK(upload(Fsh(0x60, 4, 4, 0, red), true, id) == decoded);
        SetRendererFacts({});
        CHECK(upload(Fsh(0x60, 4, 4, 0, red), false, id) == decoded);
        CHECK(rec.surfaces[id].levels[0].size() == 64 && rec.surfaces[id].levels[0][2] == 255 && rec.surfaces[id].levels[0][3] == 255);
    }
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("OK");
    return 0;
}
