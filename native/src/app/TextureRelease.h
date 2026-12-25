// A pass over the cached textures of the models, networks and lots (when one goes: app/TextureHold.h), by the threads that know who uses
// them (port). One thread that has the city and draws (the mod off, lockstep, a tutorial city, no city) makes all of it: Here. With a city and
// the simulation thread neither knows it alone, and none of it needs the main thread to have the city:
//   InStep       the city's owner: what nobody of the city uses, nor any record on its way to the drawing or kept there (TextureUses, whose counts
//                are the city's). A model's or a network's texture goes with that: the drawing has it from records alone. The number of a lot texture
//                the drawing keeps by itself too, in its table and in its ground textures: about those it is asked, with copies.
//   ReleaseDrawn the drawing, after a picture: its ground textures of other zooms forget theirs, and what none names then it strikes from its table.
//   InStep       what the drawing let go, unless the city has looked it up since: it leaves the cache first, so that nobody finds its number any more,
//                and then goes to the driver's queue, which deletes it when a picture is taken that was begun later (gd::cTextureQueue::Delete).
// Nobody waits: without an answer a half goes on with its next step or picture. A pass that began the other way (a city came or went, or its
// thread was hidden) is given up; the next message begins another.
#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

#include "app/TextureHold.h"
#include "platform/CityLock.h"
#include "platform/LiveCount.h"
#include "platform/PerfLog.h"
#include "render/gd/TextureTable.h"
#include "render/scene/TextureRequests.h"
#include "render/scene/TextureUses.h"

namespace native {

// The caches: maps of pointers to what app/NativeModelMaker.cpp has there. All of it is the city's.
template <class Models, class Lots>
class TextureRelease {
public:
    TextureRelease(Models& models, Lots& lots, scene::TextureRequests& table, std::uint32_t lotGroup) : models_(models), lots_(lots), table_(table), lotGroup_(lotGroup) {}

    void Ask() {
        platform::AssertCityOwner("TextureRelease::Ask");
        if (GoesOn()) return;
        const std::uint64_t number = pass_.asked.pass + 1;
        pass_ = {};
        pass_.part = TexturePass::kRecords;
        pass_.apart = platform::CityRunsAlone();
        pass_.asked.pass = number;
    }
    // A piece, before the frame's picture (one that names a deleted texture is made anew in the same frame: cTextureQueue::Freed). The main thread
    // may have a city of the simulation thread's for a while, by name: its pass stands still.
    template <class Statics, class Driver>
    void Here(Statics* statics, int zoom, Driver& driver) {
        platform::AssertCityOwner("TextureRelease::Here");
        platform::AssertMainSide("TextureRelease::Here");
        if (!platform::CityRunsAlone()) Piece(statics, zoom, driver);
    }
    template <class Statics, class Driver>
    void InStep(Statics* statics, int zoom, Driver& driver) {
        platform::AssertCityOwner("TextureRelease::InStep");
        Piece(statics, zoom, driver);
    }
    // The drawing asked for it in vain, so its table has not got it: a pass that was given up may have struck it.
    void Missed(const scene::TextureKey& key) {
        if (key.group != lotGroup_) return;
        if (const auto found = lots_.find(key.instance); found != lots_.end()) found->second->told = false;
    }

private:
    struct Pass : TexturePass {
        typename Models::key_type model = {};   // where the next piece of the part goes on
        std::size_t cell = 0;
        typename Lots::key_type lot = {};
        std::size_t count = 0, bytes = 0;   // that went
        double longestPiece = 0.0, longestDeletes = 0.0;   // ms
        bool apart = false;                 // the drawing is asked; then:
        bool sent = false;
        std::size_t next = 0;               // of asked.textures
        scene::TextureRequests::Release asked;
    };
    bool GoesOn() {
        if (pass_.apart != platform::CityRunsAlone()) pass_.part = TexturePass::kParts;
        return pass_.part != TexturePass::kParts;
    }
    using Lot = typename Lots::mapped_type::element_type;
    template <class Drawn>
    static bool Gone(Lot& lot, int zoom, const Drawn& drawn) {   // once a pass
        lot.hold.uses = lot.binding.uses;
        const bool named = std::any_of(lot.ids.begin(), lot.ids.end(), [&](std::uint32_t id) { return scene::TextureUses::Named(id) || drawn(id); });
        return !lot.ids.empty() && lot.hold.Gone(named, zoom);
    }
    static bool UsedAgain(const Lot& lot) {   // since the drawing was asked
        return lot.hold.used || lot.hold.pinned || lot.binding.uses > 0 || std::any_of(lot.ids.begin(), lot.ids.end(), &scene::TextureUses::Named);
    }

    template <class Statics, class Driver>
    void Piece(Statics* statics, int zoom, Driver& driver) {
        if (!GoesOn()) return;
        Pass& pass = pass_;
        TexturePiece piece;
        const auto more = [&] { return !piece.Over(); };
        double deletes = 0.0;
        const auto drop = [&](const std::uint32_t* ids, std::size_t count, std::size_t bytes) {
            const double begin = piece.Ms();
            driver.DeleteTextures(static_cast<int>(count), ids);
            deletes += piece.Ms() - begin;
            for (std::size_t i = 0; i < count; ++i) OCB_LIVE_DEC("gltex_cached");
            piece.Took(count);
            pass.count += count;
            pass.bytes += bytes;
        };
        // (A step's picture frees what the drawing gave back: cStaticScene::Extract.)
        pass.Go(TexturePass::kRecords, piece, [&] { return pass.apart || !statics || statics->FreeReplaced(more); });
        pass.Go(TexturePass::kModels, piece, [&] {
            return SweepTextures(models_, pass.model, piece, [&](const auto&, auto& binding) {
                if (binding.id == 0 || !binding.hold.Gone(scene::TextureUses::Named(binding.id), zoom)) return false;   // a missing one costs nothing
                if (binding.lit) --binding.lit->hold.uses;
                drop(&binding.id, 1, binding.bytes);
                return true;
            });
        });
        pass.Go(TexturePass::kCells, piece, [&] { return pass.apart ? DrawingAnswers(zoom, piece) : !statics || statics->drawing.KeepZoom(zoom, pass.cell, more); });
        pass.Go(TexturePass::kLots, piece, [&] {
            if (pass.apart) return ReleaseAnswered(piece, drop);
            return SweepTextures(lots_, pass.lot, piece, [&](std::uint32_t instance, Lot& lot) {
                if (!Gone(lot, zoom, [&](std::uint32_t id) { return statics && statics->drawing.Names(id); })) return false;
                drop(lot.ids.data(), lot.ids.size(), lot.bytes);   // the game's have 8 frames at most
                if (lot.told) table_.Forget({lotGroup_, instance});
                return true;
            });
        });
        pass.longestPiece = std::max(pass.longestPiece, piece.Ms());
        pass.longestDeletes = std::max(pass.longestDeletes, deletes);
        if (pass.part != TexturePass::kParts) return;
        // Those that waited for a picture (TextureTable.h) since the last line, so the pass's last ones are in the next line.
        pass.longestDeletes = std::max(pass.longestDeletes, gd::cTextureQueue::longestDeletes.exchange(0.0));
        if (platform::PerfLogOn())
            platform::PerfNote("textures released: %zu, %.1f MB; longest piece %.2f ms (records %.2f, models %.2f, cells %.2f, lots %.2f), deletes %.2f ms; kept %zu of models and networks, %zu of lots",
                               pass.count, static_cast<double>(pass.bytes) / 1048576.0, pass.longestPiece, pass.longest[TexturePass::kRecords],
                               pass.longest[TexturePass::kModels], pass.longest[TexturePass::kCells], pass.longest[TexturePass::kLots], pass.longestDeletes,
                               models_.size(), lots_.size());
    }
    // Asks for the lot textures that the city does not use; also those that stay for this pass, as one that is only drawn is used too. True:
    // the answer is here.
    bool DrawingAnswers(int zoom, TexturePiece& piece) {
        Pass& pass = pass_;
        std::vector<scene::TextureRequests::Released>& textures = pass.asked.textures;
        if (!pass.sent) {
            const bool all = SweepTextures(lots_, pass.lot, piece, [&](std::uint32_t instance, Lot& lot) {
                const bool goes = Gone(lot, zoom, [](std::uint32_t) { return false; });
                if (!lot.hold.used && !lot.ids.empty()) textures.push_back({{lotGroup_, instance}, lot.ids, goes});
                return false;
            });
            if (!all || textures.empty()) return all;
            const std::uint64_t number = pass.asked.pass;
            table_.Offer(std::exchange(pass.asked, {}));   // no copy: it comes back
            pass.asked.pass = number;
            pass.sent = true;
        }
        if (!table_.TakeAnswer(pass.asked)) return false;
        for (const scene::TextureRequests::Released& texture : textures) {
            Lot& lot = *lots_.find(texture.key.instance)->second;   // only a pass takes one out
            if (texture.named) lot.hold.used = true;
            else if (texture.goes && lot.told) {   // it is out of the drawing's table
                lot.told = UsedAgain(lot);
                if (lot.told) table_.Set(texture.key, {lot.ids, lot.binding.hasAlpha});
            }
        }
        pass.longest[TexturePass::kCells] = std::max(pass.longest[TexturePass::kCells], pass.asked.longest);
        return true;
    }
    template <class Drop>
    bool ReleaseAnswered(TexturePiece& piece, const Drop& drop) {
        for (Pass& pass = pass_; pass.next < pass.asked.textures.size(); ++pass.next) {
            if (piece.Over()) return false;
            const scene::TextureRequests::Released& texture = pass.asked.textures[pass.next];
            const auto found = lots_.find(texture.key.instance);
            if (texture.named || !texture.goes || UsedAgain(*found->second)) continue;
            const auto lot = std::move(found->second);
            lots_.erase(found);
            drop(lot->ids.data(), lot->ids.size(), lot->bytes);
        }
        return true;
    }

    Models& models_;
    Lots& lots_;
    scene::TextureRequests& table_;
    const std::uint32_t lotGroup_;
    Pass pass_;
};

// The drawing's half, after its picture, with its own view's zoom: a piece.
template <class Statics>
void ReleaseDrawn(scene::TextureRequests& table, Statics* statics, int zoom) {
    platform::AssertMainSide("ReleaseDrawn");
    scene::TextureRequests::Release* const asked = table.Asked();
    if (!asked) return;
    TexturePiece piece;
    const bool done = !statics || statics->drawing.KeepZoom(zoom, asked->cell, [&] { return !piece.Over(); });
    asked->longest = std::max(asked->longest, piece.Ms());
    if (done) table.Answer([&](std::uint32_t id) { return statics && statics->drawing.Names(id); });
}

}  // namespace native
