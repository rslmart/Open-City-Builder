// What the built-in mod "simthread" keeps for the drawing, as one line of the performance log (SC4_PERFLOG), once a second at most. Bytes
// held, not only used, from sizes that are there: nothing is walked. Each side counts what is its own, so it needs no turn: the city's
// owner at the end of a step and of a named take (CountCity), the main thread when a picture is drawn (Note), which writes the line.
//   tapes, movers    the moving view's packets: three of the four (the one on its way is left out)
//   static           the static view's resources: what the drawing has, what it has replaced, what waits. statictables: both sides' tables
//   groundarrays     the prepared shadows and decals.  overlays: the ground's resources: the overlays, the terrain's tiles, the light
//   moverrecords     the moving view's resources.      links: the three links' tables and lists.   effects: one record of the three
//   heap, heapheld   with SC4_PERFMEM set too: the allocator's own numbers, in use and with what it keeps free (macOS, glibc).
//                    On macOS taking them holds the allocator's lock for a millisecond or two, which a timing run must not
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

#include "platform/PerfLog.h"
#include "sc4/GroundScene.h"
#include "sc4/MoverScene.h"
#include "sc4/StaticScene.h"

namespace sc4 {

class SceneMemory {
public:
    void CountCity(cMoverScene& movers, const cStaticScene& statics, const cGroundScene* ground, std::size_t effects) {
        const scene::MoverPicture& packet = movers.drawing.link.PacketBody();
        tapes_ = packet.tape.Held();
        lists_ = ListBytes(packet);
        records_ = movers.drawing.link.KeptBytes();
        static_ = statics.drawing.link.KeptBytes();
        tables_ = statics.TableBytes();
        things_ = statics.Count();
        overlays_ = ground ? ground->drawing.link.KeptBytes() : 0;
        links_ = movers.drawing.link.CityTableBytes() + statics.drawing.link.CityTableBytes() +
                 (ground ? ground->drawing.link.CityTableBytes() + ground->TableBytes() : 0);
        effects_ = effects;
    }
    void Note(cMoverScene& movers, const cStaticScene& statics, const cGroundScene* ground) {
        if (!platform::PerfLogOn() || platform::PerfNowMs() < next_) return;
        next_ = platform::PerfNowMs() + 1000.0;
        std::size_t tapes = tapes_, lists = lists_;
        movers.drawing.link.EachDrawn([&](const scene::MoverPicture& packet) {
            tapes += packet.tape.Held();
            lists += ListBytes(packet);
        });
        const std::size_t links = links_ + movers.drawing.link.DrawingTableBytes() + statics.drawing.link.DrawingTableBytes() +
                                  (ground ? ground->drawing.link.DrawingTableBytes() : 0);
        const std::size_t waiting = movers.drawing.link.WaitingBytes() + statics.drawing.link.WaitingBytes() + (ground ? ground->drawing.link.WaitingBytes() : 0);
        platform::PerfNote("scene memory: tapes %zu movers %zu static %zu statictables %zu things %zu groundarrays %zu overlays %zu waiting %zu moverrecords %zu "
                           "links %zu effects %zu%s", tapes, lists, static_.load(), tables_ + statics.drawing.TableBytes(), things_.load(),
                           ground ? ground->drawing.ArrayBytes() : 0, overlays_.load(), waiting, records_.load(), links, effects_.load(), Allocator().data());
    }

    // Without the mod there are no scenes: the allocator's numbers alone, if asked for, to compare a run with the mod against.
    void NoteAllocator() {
        if (!allocatorAsked_ || !platform::PerfLogOn() || platform::PerfNowMs() < next_) return;
        next_ = platform::PerfNowMs() + 1000.0;
        platform::PerfNote("scene memory:%s", Allocator().data());
    }

private:
    std::array<char, 64> Allocator() const {
        std::array<char, 64> text{};
        if (!allocatorAsked_) return text;
        std::size_t heap = 0, heapHeld = 0;
#if defined(__APPLE__)
        malloc_statistics_t all{};
        malloc_zone_statistics(nullptr, &all);
        heap = all.size_in_use;
        heapHeld = all.size_allocated;
#elif defined(__GLIBC__) && __GLIBC__ * 100 + __GLIBC_MINOR__ >= 233
        const struct mallinfo2 all = mallinfo2();
        heap = all.uordblks + all.hblkhd;
        heapHeld = all.arena + all.hblkhd;
#endif
        std::snprintf(text.data(), text.size(), " heap %zu heapheld %zu", heap, heapHeld);
        return text;
    }
    static std::size_t ListBytes(const scene::MoverPicture& p) {
        return p.moving.capacity() * sizeof p.moving[0] + p.movers.capacity() * sizeof p.movers[0] + p.sprites.capacity() * sizeof p.sprites[0] +
               p.places.capacity() * sizeof p.places[0];
    }
    std::atomic<std::size_t> tapes_{0}, lists_{0}, records_{0}, static_{0}, tables_{0}, things_{0}, overlays_{0}, links_{0}, effects_{0};   // the city's side
    double next_ = 0.0;   // the main thread's
    const bool allocatorAsked_ = std::getenv("SC4_PERFMEM") != nullptr;
};

}  // namespace sc4
