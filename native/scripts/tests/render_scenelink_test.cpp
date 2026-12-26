// The link between the city and the drawing (render/scene/SceneLink.h) with a writer thread and a reader: things removed and
// changed while they are drawn, a stream over its limit, the picture kept through it and the reset after it, a new epoch, and a reader that stands still for
// 10,000 packets; and what the packets' tapes hold after far larger pictures. Run it with SAN=thread too.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <map>
#include <thread>
#include <vector>

#include "render/scene/DrawTape.h"
#include "render/scene/SceneLink.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

namespace {
struct Thing : scene::Returnable {
    explicit Thing(int v) : value(v) {}
    int value;
};
struct Seen { scene::Handle handle; int value; };
using Link = scene::SceneLink<Thing, std::vector<Seen>>;
constexpr std::size_t kLimit = 64 * 1024, kPayload = 100;

// The city: what lives, and how many resources are out.
struct City {
    explicit City(Link& l) : link(l) {}
    Link& link;
    struct Entry { scene::Handle handle; int value; };
    std::map<int, Entry> alive;
    int made = 0, freed = 0, next = 0;
    std::uint32_t seed = 1;

    std::uint32_t Random(std::uint32_t n) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % n;
    }
    Thing* Make(int value) { ++made; return new Thing(value); }
    void Step() {
        const std::uint32_t kind = Random(10);
        if (kind < 4 || alive.empty()) {
            const int value = ++next;
            alive[value] = {link.Insert(Make(value), kPayload), value};
            return;
        }
        auto it = alive.lower_bound(static_cast<int>(Random(static_cast<std::uint32_t>(next)) + 1));
        if (it == alive.end()) it = alive.begin();
        if (kind < 7) {
            it->second.value = -(++next);
            link.Change(it->second.handle, Make(it->second.value), kPayload);
        } else {
            link.Remove(it->second.handle);
            alive.erase(it);
        }
    }
    void Publish() {
        if (link.WantsBaseline()) {
            link.BeginBaseline();
            for (auto& [key, e] : alive) link.Change(e.handle, Make(e.value), kPayload);
            link.EndBaseline();
        }
        std::vector<Seen>& body = link.PacketBody();
        body.clear();
        if (!link.Lost()) for (auto& [key, e] : alive) body.push_back({e.handle, e.value});
        link.Publish();
        Free();
    }
    void Free() { link.FreeReturned([this](Thing* t) { ++freed; delete t; }); }
};

// One picture: every listed thing is there with the value it had when the packet was made.
bool Draw(Link& link) {
    for (const Seen& seen : link.Current().body) {
        const Thing* thing = link.Find(seen.handle);
        if (!thing || thing->value != seen.value) return false;
    }
    return true;
}
}  // namespace

int main() {
    {   // two threads: the reader draws each packet while the writer goes on
        Link link(kLimit);
        City city(link);
        link.BeginEpoch(1);
        constexpr int kPackets = 6000;
        std::atomic<bool> done{false};
        std::thread writer([&] {
            for (int i = 0; i < kPackets; ++i) {
                if (i == kPackets / 2) {   // another city: nothing of the first one is found again
                    const scene::Handle old = city.alive.empty() ? scene::Handle{} : city.alive.begin()->second.handle;
                    link.BeginEpoch(2);
                    city.alive.clear();
                    link.Remove(old);   // a late removal from the old city frees no slot of the new one
                }
                for (int n = 0; n < 5; ++n) city.Step();
                city.Publish();
                if (i % 16 == 0) std::this_thread::sleep_for(std::chrono::microseconds(50));
            }
            done = true;
        });
        std::uint64_t picture = 0, drawn = 0, bad = 0;
        std::uint32_t epoch = 0;
        for (bool last = false; !last;) {
            last = done;
            if (!link.Acquire(++picture)) continue;
            CHECK(link.Current().epoch >= epoch);
            epoch = link.Current().epoch;
            if (!Draw(link)) ++bad;
            ++drawn;
            // what this picture took out is still held until the picture after it is done
            link.FinishPicture(picture - 1);
            if (picture % 1000 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        writer.join();
        CHECK(bad == 0 && drawn > 100 && epoch == 2);
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
        std::printf("threads: %llu pictures, %llu packets skipped, %llu resets\n", static_cast<unsigned long long>(drawn),
                    static_cast<unsigned long long>(link.Skipped()), static_cast<unsigned long long>(link.Resets()));
    }
    {   // the reader stands still: what waits is bounded, and one baseline brings it back
        Link link(kLimit);
        City city(link);
        link.BeginEpoch(1);
        for (int n = 0; n < 50; ++n) city.Step();
        city.Publish();
        link.Acquire(1);
        const scene::Handle drawnNow = link.Current().body.front().handle;
        const Thing* held = link.Find(drawnNow);
        std::size_t most = 0;
        int out = 0;
        for (int i = 0; i < 10000; ++i) {
            city.Step();
            city.Publish();
            most = std::max(most, link.WaitingBytes());
            out = std::max(out, city.made - city.freed);
        }
        CHECK(most <= kLimit + 1024 && out < 1000 && link.Lost() && link.Resets() == 0);
        CHECK(link.KeptBytes() == static_cast<std::size_t>(city.made - city.freed) * kPayload);   // also those that were refused
        CHECK(link.Find(drawnNow) == held && held);   // still whole: the reader has not let it go
        // it catches up with what was sent, but the last whole picture stays, resources and all
        CHECK(!link.Acquire(2) && link.Current().complete && !link.Current().body.empty() && Draw(link) && link.Find(drawnNow) == held);
        CHECK(link.HeldBack() > 0);
        link.FinishPicture(2);
        city.Publish();                                 // the reset, everything there is ...
        for (int n = 0; n < 20; ++n) city.Step();       // ... and changes after it
        city.Publish();
        CHECK(link.Resets() == 1 && link.Acquire(3) && link.Current().complete && !link.Current().body.empty() && Draw(link));
        CHECK(link.HeldBack() == 0);
        // both sides on one thread: a baseline can follow at once, and no picture is incomplete
        while (!link.Lost()) city.Step();
        link.HoldBack();
        city.Publish();
        CHECK(link.Acquire(4) && link.Current().complete && Draw(link));
        // the last whole picture of a city that has ended is not kept
        while (!link.Lost()) city.Step();
        city.Publish();
        CHECK(!link.Acquire(5) && link.Current().complete && Draw(link));
        link.BeginEpoch(2);
        city.alive.clear();
        city.Publish();
        CHECK(link.Acquire(6) && link.Current().epoch == 2 && link.Current().body.empty() && !link.Find(drawnNow));
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed && link.KeptBytes() == 0);
    }
    {   // the stream overflows again after every recovery, before the reader sees a whole packet: the picture stays, and what is held
        // back is one baseline and the changes after it, not one more with each recovery
        Link link(kLimit);
        City city(link);
        link.BeginEpoch(1);
        constexpr int kThings = 300, kChanges = static_cast<int>(kLimit / kPayload);
        for (int value = 1; value <= kThings; ++value) city.alive[value] = {link.Insert(city.Make(value), kPayload), value};
        city.Publish();
        CHECK(link.Acquire(1) && Draw(link));
        int out = 0;
        std::size_t held = 0, waiting = 0;
        for (std::uint64_t round = 0; round < 50; ++round) {
            for (auto it = city.alive.begin(); !link.Lost(); it = std::next(it) == city.alive.end() ? city.alive.begin() : std::next(it)) {
                it->second.value = -(++city.next);
                link.Change(it->second.handle, city.Make(it->second.value), kPayload);
            }
            waiting = std::max(waiting, link.WaitingBytes());
            out = std::max(out, city.made - city.freed);
            city.Publish();   // incomplete
            CHECK(!link.Acquire(2 + round) && link.Current().complete && Draw(link));
            link.FinishPicture(2 + round);
            held = std::max(held, link.HeldBack());
            city.Publish();   // the baseline; the next round's overflow covers it
            CHECK(link.Resets() == round + 1 && !link.Lost());
        }
        CHECK(held <= 1 + kThings + kChanges && out <= 3 * kThings + 2 * kChanges && waiting <= 2 * (kThings * 200 + kLimit));
        CHECK(link.Acquire(100) && link.Current().complete && Draw(link) && link.HeldBack() == 0);
        link.FinishPicture(100);
        city.Free();
        CHECK(city.made - city.freed == kThings);
        std::printf("50 recoveries: at most %zu held back, %d resources out\n", held, out);
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
    }
    {   // the city closes between a packet and its picture: nothing of it is drawn, by whichever thread it was made
        Link link(kLimit);
        City city(link);
        link.BeginEpoch(1);
        const auto elsewhere = [&](int steps) {
            std::thread writer([&] {
                for (int n = 0; n < steps; ++n) city.Step();
                city.Publish();
            });
            writer.join();
        };
        CHECK(!link.Unread());
        elsewhere(50);
        CHECK(link.Unread() && link.Acquire(1) && !link.Unread() && Draw(link));
        elsewhere(50);
        CHECK(link.Unread());
        link.HoldNext();   // left out: it is read, and still the one that waits; what comes after it is no part of it
        CHECK(!link.Unread() && link.Next().mark == link.Published());
        for (int n = 0; n < 50; ++n) city.Step();
        CHECK(!link.Unread() && link.WaitingBytes() > 0);
        link.Drop();
        link.BeginEpoch(2);
        city.alive.clear();
        CHECK(!link.Unread() && !link.Acquire(2) && !link.Current().complete);
        elsewhere(50);
        CHECK(link.Acquire(3) && link.Current().epoch == 2 && link.Current().complete && Draw(link));
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
    }
    {   // everything sent anew again and again (a new epoch each time) before a reader that stands still: one copy waits, not all
        Link link(kLimit);
        City city(link);
        std::uint32_t epoch = 0;
        const auto resend = [&] {
            const bool may = link.MayResend();
            if (may) {
                link.BeginEpoch(++epoch);
                const std::size_t reset = link.WaitingBytes();
                link.BeginBaseline();
                CHECK(link.WaitingBytes() == reset);   // the epoch's reset is the baseline's too
                for (auto& [key, e] : city.alive) e.handle = link.Insert(city.Make(e.value), kPayload);
                link.EndBaseline();
            }
            city.Publish();
            return may;
        };
        for (int value = 1; value <= 2000; ++value) city.alive[value] = {{}, value};
        CHECK(resend());
        const std::size_t one = link.WaitingBytes();
        CHECK(one > kLimit);
        for (int i = 0; i < 20; ++i) CHECK(!resend());
        CHECK(link.WaitingBytes() == one && link.Acquire(1) && !link.Current().complete);
        CHECK(resend() && link.Acquire(2) && link.Current().complete && link.Current().epoch == 2 && Draw(link));
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
    }
    // the drawing catches up in the city's time while it holds changes back: the older ones come first
    {
        Link link(kLimit);
        City city(link);
        const scene::Handle handle = link.Insert(city.Make(1), 8);
        link.Publish();
        CHECK(link.Acquire(1));
        link.Change(handle, city.Make(2), 8);
        link.HoldBack();
        link.Change(handle, city.Make(3), 8);
        link.ReadOn(2, [](const Thing*, const Thing*) {});
        CHECK(link.HeldBack() == 0 && link.Find(handle)->value == 3);
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
    }
    {   // pictures that change everything keep their lists' storage; it goes after 120 pictures in a row that need little of it
        Link link(~std::size_t{0});
        City city(link);
        constexpr std::size_t kThings = 300000, kPlaces = 524288 * 24;   // as a vector grows, one place after the other
        std::vector<scene::Handle> handles(kThings);
        for (scene::Handle& handle : handles) handle = link.Insert(city.Make(1), 8);
        link.Publish();
        CHECK(link.Acquire(1));
        std::uint64_t picture = 1;
        const auto draw = [&](int pictures, std::size_t changed) {
            for (int i = 0; i < pictures; ++i) {
                for (std::size_t at = 0; at < changed; ++at) link.Change(handles[at], city.Make(2), 8);
                link.Publish();
                CHECK(link.Acquire(++picture));
                link.FinishPicture(picture);
            }
        };
        draw(1, kThings);
        const std::size_t large = link.DrawingTableBytes();
        CHECK(large > kPlaces && link.Find(handles.back())->value == 2);
        draw(100, 1);
        draw(1, kThings);   // the count starts again
        draw(119, 1);
        CHECK(link.DrawingTableBytes() == large);
        draw(1, 1);
        CHECK(link.DrawingTableBytes() <= kPlaces);
        link.Drop();
        city.Free();
        CHECK(city.made == city.freed);
    }
    // a save's region pictures record the whole city's shadows, one packet after another: the four packets keep that size while such
    // pictures follow each other, and give it back when ordinary ones do
    {
        struct Picture { scene::DrawTape<int> tape; };
        scene::SceneLink<Thing, Picture> link(kLimit);
        std::uint64_t picture = 0;
        const std::vector<std::byte> triangles(3000 * 32);
        const auto draw = [&](int batches) {   // returns what the packet still held when it was cleared
            Picture& packet = link.PacketBody();
            packet.tape.Clear();
            const std::size_t held = packet.tape.Held();
            for (int i = 0; i < batches; ++i) packet.tape.Keep(triangles.data(), triangles.size());
            link.Publish();
            CHECK(link.Acquire(++picture));
            return held;
        };
        const auto drawFour = [&](int batches) { std::size_t held = 0; for (int i = 0; i < 4; ++i) held += draw(batches); return held; };
        CHECK(drawFour(350) == 0);
        const std::size_t large = drawFour(350);
        CHECK(large >= 4 * 350 * triangles.size() && drawFour(5) == large);   // kept from one large picture to the next
        const std::size_t small = drawFour(5);
        CHECK(small == 0 && drawFour(5) > 0);   // given back once; then an ordinary picture's own size stays
        std::printf("tapes: %zu bytes held after large pictures, %zu after ordinary ones\n", large, drawFour(5));
    }
    // what was given back is freed in pieces: each call goes on where the last one stopped, and one without a limit frees all
    {
        Link link(~std::size_t{0});
        City city(link);
        std::vector<scene::Handle> handles;
        for (int i = 0; i < 6; ++i) handles.push_back(link.Insert(city.Make(1), 100));
        const auto giveBack = [&](int from, int to) {
            for (int i = from; i < to; ++i) link.Remove(handles[i]);
            link.Publish();
            CHECK(link.Acquire(1));
            link.FinishPicture(1);
        };
        const auto free = [&](int most) {
            return link.FreeReturned([&](Thing* t) { ++city.freed; delete t; }, [&] { return most-- > 0; });
        };
        giveBack(0, 4);
        CHECK(!free(3) && city.freed == 3 && link.KeptBytes() == 300);
        giveBack(4, 6);   // more comes before the rest is gone
        CHECK(!free(2) && city.freed == 5 && link.KeptBytes() == 100);
        CHECK(!free(0) && city.freed == 5);
        city.Free();
        CHECK(city.freed == 6 && link.KeptBytes() == 0 && free(0));   // nothing is left: done, whatever the limit
    }
    std::printf("%s\n", failures ? "FAILED" : "scene link: all checks passed");
    return failures ? 1 : 0;
}
