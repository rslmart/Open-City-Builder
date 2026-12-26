// The drawing's texture table (render/scene/TextureRequests.h): a miss draws on with the last texture and asks once, a late answer
// reports each asker once, a replaced texture leaves no stale id, neither side waits for the other, a handle of an ended epoch is not found again, a load
// at once; and a drawing thread that asks while the city answers. Run it with SAN=thread too.
#include <atomic>
#include <cstdio>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>

#include "render/scene/TextureRequests.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

using namespace scene;
using Keys = std::vector<TextureKey>;
using Handles = std::vector<Handle>;

template <class Fn> static void Elsewhere(Fn&& work) { std::thread(work).join(); }   // it comes back: so nothing there waited for this thread

int main() {
    const auto later = [](const TextureKey&) { return false; };
    const Handle one{1, 1, 1}, two{2, 1, 1};
    const TextureKey a{7, 1}, b{7, 2}, none{7, 3};
    {
        TextureRequests table;
        Handles told;
        const auto acquire = [&] { told.clear(); return table.Acquire([&](const Handle& h) { told.push_back(h); }); };
        const auto id = [](const Texture* t) { return t && !t->ids.empty() ? t->ids[0] : 0; };
        TextureKey drawn, fresh;
        table.Set(a, {{10, 11}, true});
        CHECK(!acquire() && told.empty());
        const Texture* hit = table.Ask(a, drawn, one, later);
        CHECK(hit && hit->ids.size() == 2 && hit->hasAlpha && drawn == a && table.TakeWanted().empty());
        // a miss: the last one drawn, or none; asked for once, however often and by whom
        CHECK(id(table.Ask(b, drawn, one, later)) == 10 && drawn == a && id(table.Ask(b, drawn, one, later)) == 10);
        CHECK(!table.Ask(b, fresh, two, later) && fresh == TextureKey{} && !table.Ask(b, fresh, {}, later));
        CHECK(table.TakeWanted() == Keys{b} && table.TakeWanted().empty());
        // the answer is seen from the next Acquire on, and each who asked is told once
        table.Set(b, {{20}, false});
        CHECK(id(table.Ask(b, drawn, one, later)) == 10);
        CHECK(!acquire() && told == (Handles{one, two}) && id(table.Ask(b, drawn, one, later)) == 20 && drawn == b);
        // replaced: the new id, and everything kept is drawn again
        table.Set(b, {{21}, false});
        CHECK(acquire() && id(table.Ask(b, drawn, one, later)) == 21 && !acquire());
        // told of, and not seen before the next Acquire: it is asked for all the same
        const TextureKey d{8, 2};
        table.Set(d, {{40}, false});
        CHECK(id(table.Ask(d, drawn, one, later)) == 21 && id(table.Ask(none, drawn, two, later)) == 21 && table.TakeWanted() == (Keys{d, none}));
        CHECK(!acquire() && told == Handles{one} && id(table.Ask(d, drawn, one, later)) == 40 && table.TakeWanted().empty());
        // the game has no such texture: that is an answer too
        table.Set(none, {});
        const bool all = acquire();
        const Texture* missing = table.Ask(none, drawn, two, later);
        CHECK(!all && told == Handles{two} && missing && missing->ids.empty() && table.TakeWanted().empty());
        // whoever has the city loads at once: the same picture has it, nobody is told
        const TextureKey c{8, 1};
        CHECK(id(table.Ask(c, drawn, one, [&](const TextureKey& key) { table.Set(key, {{30}, false}); return true; })) == 30);
        CHECK(!acquire() && told.empty() && table.TakeWanted().empty());
    }
    {   // another city before the answer: its asker's handle finds nothing, though the slot is taken again
        struct Thing : Returnable {} old, now;
        SceneLink<Thing, int> link(1024);
        TextureRequests table;
        TextureKey drawn;
        link.BeginEpoch(1);
        const Handle before = link.Insert(&old, 0);
        table.Ask(a, drawn, before, later);
        link.BeginEpoch(2);
        const Handle after = link.Insert(&now, 0);
        link.Publish();
        link.Acquire(1);
        table.Set(a, {{10}, false});
        int told = 0;
        table.Acquire([&](const Handle& h) { ++told; CHECK(h == before && !link.Find(h)); });
        CHECK(told == 1 && before.index == after.index && link.Find(after) == &now);
    }
    {   // a deleted texture: gone from the table, also one whose news waits; who asks again is a new asker
        TextureRequests table;
        TextureKey drawn;
        table.Set(a, {{10}, false});
        table.Acquire([](const Handle&) {});
        table.Set({1, 77}, {{11}, false});
        table.Forget(a);
        table.Forget({1, 77});
        CHECK(!table.Ask(a, drawn, {}, later) && !table.Ask({1, 77}, drawn, {}, later) && table.TakeWanted().size() == 2);
        table.Set(a, {{12}, false});
        CHECK(!table.Acquire([](const Handle&) {}));   // a new one, not one in another's place
        const Texture* again = table.Ask(a, drawn, {}, later);
        CHECK(again && again->ids == std::vector<std::uint32_t>{12});
    }
    {   // what the city is about to delete: the drawing answers for its table and for what it keeps, once, and only the pass that asked hears it
        TextureRequests table;
        TextureKey drawn, fresh;
        const auto acquire = [&] { return table.Acquire([](const Handle&) {}); };
        const TextureRequests::Released* moved = nullptr;   // the first offer's list
        const auto offer = [&](std::uint64_t pass) {
            TextureRequests::Release release;
            release.pass = pass;
            release.textures = {{a, {10, 11}}, {b, {20}}, {none, {30}, false}};
            TextureRequests::Release asker = release;
            if (pass == 1) moved = release.textures.data();
            table.Offer(std::move(release));
            return asker;
        };
        table.Set(a, {{10, 11}, false}), table.Set(b, {{20}, false}), table.Set(none, {{30}, false});
        TextureRequests::Release first = offer(1);
        CHECK(!table.Asked() && !table.TakeAnswer(first));
        acquire();
        CHECK(table.Asked() && table.Asked()->pass == 1 && table.Ask(a, drawn, {}, later));   // told of before: it is in the table first
        table.Answer([](std::uint32_t id) { return id == 11; });
        CHECK(!table.Asked() && table.TakeAnswer(first) && first.textures.data() == moved);   // never copied on its way
        CHECK(first.textures[0].named && !first.textures[1].named && !table.TakeAnswer(first));
        CHECK(table.Ask(a, drawn, {}, later) && !table.Ask(b, fresh, {}, later) && !first.textures[2].named && table.Ask(none, fresh, {}, later));   // the third stays
        offer(2);
        acquire();
        const TextureRequests::Release third = offer(3);   // another pass meanwhile: the answer is too late for it
        table.Answer([](std::uint32_t) { return true; });
        TextureRequests::Release asked = third;
        CHECK(!table.TakeAnswer(asked) && !asked.textures[0].named);
        acquire();
        CHECK(table.Asked() && table.Asked()->pass == 3);
        table.Set(a, {{10, 11}, false});   // the same one again: nothing kept is stale
        CHECK(!acquire());
    }
    {   // each side is put aside in the middle of a call: the other goes on, all it told comes, and the last of it counts
        TextureRequests table;
        TextureKey drawn, fresh;
        const auto offer = [&](std::uint64_t pass) {
            TextureRequests::Release release;
            release.pass = pass;
            release.textures = {{a, {10}}, {b, {22}}};
            table.Offer(std::move(release));
        };
        TextureRequests::Release asked;
        CHECK(!table.Ask(a, drawn, one, later) && !table.Ask(b, fresh, two, later));
        table.Set(a, {{10}, false});
        int told = 0;
        table.Acquire([&](const Handle& h) {   // the drawing
            CHECK(h == one && ++told == 1);
            Elsewhere([&] {
                CHECK(table.TakeWanted() == (Keys{a, b}));
                table.Set(b, {{21}, false}), table.Set(b, {{22}, false});
                offer(1);
            });
        });
        CHECK(told == 1 && !table.Asked());
        CHECK(table.Acquire([&](const Handle& h) { CHECK(h == two && ++told == 2); }) && told == 2 && table.Asked());
        const Texture* last = table.Ask(b, fresh, {}, later);
        CHECK(last && last->ids[0] == 22);
        bool once = false;
        table.Answer([&](std::uint32_t) {
            if (!std::exchange(once, true)) Elsewhere([&] {
                asked.pass = 1;
                CHECK(!table.TakeAnswer(asked));
                table.Set(none, {{30}, false});
                offer(2);
            });
            return false;
        });
        asked.pass = 2;
        CHECK(!table.TakeAnswer(asked));   // the first pass's
        table.Ask(none, drawn, {}, [&](const TextureKey&) {   // the city, on the thread that has both
            Elsewhere([&] { CHECK(!table.TakeAnswer(asked) && table.TakeWanted().empty()); });
            return true;
        });
        CHECK(drawn == none && table.Asked() && table.Asked()->pass == 2);
        table.Answer([](std::uint32_t) { return true; });
        CHECK(table.TakeAnswer(asked) && asked.textures.size() == 2 && asked.textures[1].named);
    }
    {   // two threads: every id that is drawn with was uploaded before, and nobody who asked is forgotten or told twice
        constexpr std::uint32_t kKeys = 3000;
        TextureRequests table;
        std::mutex mutex;
        std::vector<std::uint32_t> queue;   // the driver's
        std::atomic<bool> done{false};
        std::thread city([&] {
            while (!done) {
                for (const TextureKey& key : table.TakeWanted()) {
                    { std::lock_guard<std::mutex> lock(mutex); queue.push_back(key.instance); }
                    table.Set(key, {{key.instance}, false});
                }
                std::this_thread::yield();
            }
        });
        std::set<std::uint32_t> uploaded;
        std::map<std::uint32_t, int> open;   // asked for and not told yet, by asker = key
        std::uint32_t next = 1, late = 0, bad = 0;
        while (next <= kKeys || !open.empty()) {
            bad += table.Acquire([&](const Handle& h) { bad += open.erase(h.index) != 1; ++late; });
            { std::lock_guard<std::mutex> lock(mutex); uploaded.insert(queue.begin(), queue.end()); queue.clear(); }
            for (std::uint32_t n = 0; n < 10 && next <= kKeys; ++n, ++next) open[next] = 0;
            for (auto& [key, asks] : open) {
                TextureKey drawn;
                bad += table.Ask({1, key}, drawn, {key, 1, 1}, later) != nullptr;   // told of when it can be seen, not after
                ++asks;
            }
            for (std::uint32_t key = 1; key < next; key += 7) {
                TextureKey drawn;
                const Texture* t = open.count(key) ? nullptr : table.Ask({1, key}, drawn, {}, later);
                if (!open.count(key)) bad += !t || t->ids != std::vector<std::uint32_t>{key} || !uploaded.count(key);
            }
        }
        done = true;
        city.join();
        CHECK(bad == 0 && late == kKeys && table.TakeWanted().empty());
    }
    std::printf("%s\n", failures ? "FAILED" : "texture requests: all checks passed");
    return failures ? 1 : 0;
}
