// Driver textures by key for the thread that draws (built-in mod "simthread", port). The city side loads textures and tells of each
// one; the drawing keeps the table and never waits for a load:
//   hit   the table is the drawing thread's own, so an answer takes no lock at all
//   miss  the key goes to the city side, once; until it is there the caller draws on with the texture it drew with last
//   late  the next Acquire reports everyone who asked: a picture that was kept (the static view's) still shows the old texture
// The mutex guards only the two lists between the sides, and the drawing never waits for it: news or keys that could not change hands
// do so with the next try. A texture is told of after its work was given to the driver's queue
// (render/gd/TextureTable.h), so the drawing acquires first and runs the uploads then.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "platform/WaitProbe.h"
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
    void Set(const TextureKey& key, Texture texture) {
        std::lock_guard lock(mutex_);
        news_.emplace_back(key, std::move(texture));
    }
    std::vector<TextureKey> TakeWanted() {
        std::lock_guard lock(mutex_);
        return std::exchange(wanted_, {});
    }
    // In place of what was offered before, which goes after the mutex is let go: there may be thousands.
    void Offer(Release release) {
        std::optional<Release> offered(std::move(release)), late;
        std::lock_guard lock(mutex_);
        offer_.swap(offered);
        answer_.swap(late);
    }
    bool TakeAnswer(Release& asked) {   // false: it is not there yet. (The caller gave its textures away with the offer.)
        std::lock_guard lock(mutex_);
        if (!answer_ || answer_->pass != asked.pass) return false;
        asked = std::move(*answer_);
        answer_.reset();
        return true;
    }

    // Both sides (the main thread, with the city): the texture is about to be deleted. Who wants it again asks for it.
    void Forget(const TextureKey& key) {
        Exchange(Lock(mutex_));   // no news of it is on the way
        table_.erase(key);
    }

    // ---- the drawing side ----
    // Before a picture: what the city told since. late(asker) once for each who asked for a texture that is there now; a handle of an
    // epoch that ended is reported too, and its link no longer finds it. True: a texture that may have been drawn was replaced, so
    // everything kept is to be drawn again.
    template <class Fn>
    bool Acquire(Fn&& late) {
        Exchange(Lock(mutex_, std::try_to_lock));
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
            Exchange(Lock(mutex_));   // free: the city's side is this thread
            texture = Find(wanted);
        }
        if (texture) {
            drawn = wanted;
            return texture;
        }
        const auto [askers, first] = askers_.try_emplace(wanted);
        if (asker) askers->second.insert(asker);
        if (first) asking_.push_back(wanted);
        if (!asking_.empty()) HandOver(Lock(mutex_, std::try_to_lock));
        return Find(drawn);
    }
    // What the city offered, as of the last Acquire: so no news of these is on the way that the city told of before. Null: nothing.
    Release* Asked() { return asked_ ? &*asked_ : nullptr; }
    // names(id): the drawing keeps it. What goes is out of the table before the city hears of it.
    template <class Fn>
    void Answer(Fn&& names) {
        for (Released& texture : asked_->textures) {
            for (const std::uint32_t id : texture.ids) texture.named = texture.named || names(id);
            if (texture.goes && !texture.named) table_.erase(texture.key);
        }
        answered_ = std::exchange(asked_, std::nullopt);
        HandOver(Lock(mutex_, std::try_to_lock));
    }

private:
    friend struct TextureRequestsTest;   // holds the mutex
    friend struct platform::CountedLocksTest;
    using Mutex = platform::CountedMutex<std::mutex, platform::CountedLockId::TextureKeys>;   // what the city's side waits; the drawing's tries are no waits
    using Lock = std::unique_lock<Mutex>;
    using News = std::vector<std::pair<TextureKey, Texture>>;
    const Texture* Find(const TextureKey& key) const {
        const auto found = table_.find(key);
        return found == table_.end() ? nullptr : &found->second;
    }
    void HandOver(const Lock& lock) {
        if (!lock) return;
        wanted_.insert(wanted_.end(), asking_.begin(), asking_.end());
        asking_.clear();
        if (answered_) answer_ = std::exchange(answered_, std::nullopt);
    }
    void Exchange(Lock lock) {
        if (!lock) return;
        HandOver(lock);
        const News news = std::exchange(news_, {});
        if (offer_) asked_ = std::exchange(offer_, std::nullopt);
        lock.unlock();
        for (const auto& [key, texture] : news) {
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
    Mutex mutex_;
    News news_;
    std::vector<TextureKey> wanted_;
    std::optional<Release> offer_, answer_;
    // the drawing thread's
    std::map<TextureKey, Texture> table_;
    std::vector<TextureKey> asking_;                  // not handed over yet
    std::map<TextureKey, std::set<Handle>> askers_;   // by the key that is missing
    std::set<Handle> late_;
    bool redrawAll_ = false;
    std::optional<Release> asked_, answered_;         // not handed over yet: the second
};

}  // namespace scene
