// The textures that a record of the drawing names by number (port, built-in mod "simthread": tapes, movers, ground textures on their way).
// The caches of app/NativeModelMaker.cpp delete a texture only when no living record names it. The counts are the city's: records are
// filled, cleared and freed with it. A move (packets change places without it) leaves them alone.
#pragma once

#include <cstdint>
#include <utility>
#include <vector>

namespace scene {

class TextureUses {
public:
    TextureUses() = default;
    ~TextureUses() { Clear(); }
    TextureUses(const TextureUses& other) : ids_(other.ids_) {
        for (const std::uint32_t id : ids_) ++Count(id);
    }
    TextureUses(TextureUses&& other) noexcept : ids_(std::exchange(other.ids_, {})) {}
    TextureUses& operator=(TextureUses other) noexcept {
        ids_.swap(other.ids_);
        return *this;
    }
    void Add(std::uint32_t id) {   // 0: none
        if (id == 0 || (!ids_.empty() && ids_.back() == id)) return;
        ids_.push_back(id);
        ++Count(id);
    }
    void Clear() {
        for (const std::uint32_t id : ids_) --Count(id);
        ids_.clear();
    }
    static bool Named(std::uint32_t id) { return Count(id) != 0; }

private:
    static std::uint32_t& Count(std::uint32_t id) {
        static auto& counts = *new std::vector<std::uint32_t>;   // records may end after the statics
        if (id >= counts.size()) counts.resize(id + 1 + id / 2);
        return counts[id];
    }
    std::vector<std::uint32_t> ids_;
};

}  // namespace scene
