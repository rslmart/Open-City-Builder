// Driver textures by key for the thread that draws (built-in mod "simthread", port). The city side loads textures and tells of each
// one; the drawing keeps the table and never waits for a load:
//   hit   the table is the drawing thread's own, so an answer takes no lock at all
//   miss  the key goes to the city side, once; until it is there the caller draws on with the texture it drew with last
//   late  the next Acquire reports everyone who asked: a picture that was kept (the static view's) still shows the old texture
// Between the sides there is no lock (platform/HandOver.h). A texture is told of after its work was given to the driver's queue
// (render/gd/TextureTable.h), so the drawing acquires first and runs the uploads then.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "platform/HandOver.h"
#include "render/scene/SceneLink.h"

namespace scene {

struct TextureKey {
    std::uint32_t group = 0, instance = 0;   // instance 0: none
    friend auto operator<=>(const TextureKey&, const TextureKey&) = default;
};
struct Texture {
    std::vector<std::uint32_t> ids;   // by frame; empty: the game's data has no such texture
    bool hasAlpha = false;            // lot textures only
};

class TextureRequests {
public:
    // Textures that the city is about to delete (app/TextureRelease.h): copies, which go to the drawing and come back with its answer.
    struct Released {
        TextureKey key;
        std::vector<std::uint32_t> ids;
        bool goes = true;     // unless the drawing keeps it: then it is out of the table with the answer. Else the city only wants to know.
        bool named = false;   // the answer: the drawing keeps one of the numbers
    };
    struct Release {
        std::uint64_t pass = 0;   // which one: an answer that comes too late is another's
        std::vector<Released> textures;
        std::size_t cell = 0;     // the drawing's: how far it is, and its longest piece in ms
        double longest = 0.0;
    };

    // ---- the city's side (the caller holds the city lock) ----
    // A texture came or took another's place (nothing in the game does the second today).
    void Set(const TextureKey& key, Texture texture) { news_.Push({key, std::move(texture)}); }
    std::vector<TextureKey> TakeWanted() { return wanted_.Take(); }
    void Offer(Release release) {   // in place of what was offered before
        answer_.Take();
        auto offered = std::make_unique<Release>(std::move(release));
        offer_.Put(offered);
    }
    bool TakeAnswer(Release& asked) {   // false: it is not there yet. (The caller gave its textures away with the offer.)
        const auto answer = answer_.Take();
        if (!answer || answer->pass != asked.pass) return false;   // another's goes: nobody waits for it
        asked = std::move(*answer);
        return true;
    }

    // Both sides (the main thread, with the city): the texture is about to be deleted. Who wants it again asks for it.
    void Forget(const TextureKey& key) {
        Exchange();   // no news of it is on the way
        table_.erase(key);
    }

    // ---- the drawing side ----
    // Before a picture: what the city told since. late(asker) once for each who asked for a texture that is there now; a handle of an
    // epoch that ended is reported too, and its link no longer finds it. True: a texture that may have been drawn was replaced, so
    // everything kept is to be drawn again.
    template <class Fn>
    bool Acquire(Fn&& late) {
        Exchange();
        for (const Handle& asker : std::exchange(late_, {})) late(asker);
        return std::exchange(redrawAll_, false);
    }
    // The texture to draw with, good until the next call here: the wanted one, whose key `drawn` becomes, or while it is missing the one
    // of `drawn` (null: none). asker: who is reported when it comes; no handle for what is drawn anew in every picture.
    // loadNow(key): whoever holds the city loads the texture, tells of it and returns true; false: it is asked for.
    template <class Fn>
    const Texture* Ask(const TextureKey& wanted, TextureKey& drawn, const Handle& asker, Fn&& loadNow) {
        const Texture* texture = Find(wanted);
        if (!texture && loadNow(wanted)) {
            Exchange();
            texture = Find(wanted);
        }
        if (texture) {
            drawn = wanted;
            return texture;
        }
        const auto [askers, first] = askers_.try_emplace(wanted);
        if (asker) askers->second.insert(asker);
        if (first) wanted_.Push(wanted);
        return Find(drawn);
    }
    // What the city offered, as of the last Acquire: so no news of these is on the way that the city told of before. Null: nothing.
    Release* Asked() { return asked_.get(); }
    // names(id): the drawing keeps it. What goes is out of the table before the city hears of it.
    template <class Fn>
    void Answer(Fn&& names) {
        for (Released& texture : asked_->textures) {
            for (const std::uint32_t id : texture.ids) texture.named = texture.named || names(id);
            if (texture.goes && !texture.named) table_.erase(texture.key);
        }
        answer_.Put(asked_);
        asked_.reset();   // an answer nobody took
    }

private:
    const Texture* Find(const TextureKey& key) const {
        const auto found = table_.find(key);
        return found == table_.end() ? nullptr : &found->second;
    }
    void Exchange() {
        if (auto offer = offer_.Take()) asked_ = std::move(offer);   // before the news: what was told before it is in the table then
        for (const auto& [key, texture] : news_.Take()) {
            const Texture* const before = Find(key);   // the same one again: it was told of twice
            redrawAll_ |= before && before->ids != texture.ids;
            table_.insert_or_assign(key, texture);
            if (const auto asked = askers_.find(key); asked != askers_.end()) {
                late_.insert(asked->second.begin(), asked->second.end());
                askers_.erase(asked);
            }
        }
    }

    // between the sides
    platform::HandOver<std::pair<TextureKey, Texture>> news_;
    platform::HandOver<TextureKey> wanted_;
    platform::Newest<Release> offer_, answer_;
    // the drawing thread's
    std::map<TextureKey, Texture> table_;
    std::map<TextureKey, std::set<Handle>> askers_;   // by the key that is missing
    std::set<Handle> late_;
    bool redrawAll_ = false;
    std::unique_ptr<Release> asked_;
};

}  // namespace scene
