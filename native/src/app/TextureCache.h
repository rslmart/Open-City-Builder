// The keyed driver textures of the models, the networks and the lots, and when one goes. The original's binding factory counts its
// bindings (Windows 0x008090e0); one without any goes to a pool of free textures that is trimmed by size (0x0080a4d0), and the shared
// network cache gives its bindings back when the zoom changes (0x0061c5f0). Here a pass over the caches (native::ReleaseUnusedTextures)
// looks for what has no holder left: a second pass that finds it so deletes it, and the first one when the city is closed.
#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "platform/LiveCount.h"
#include "render/gd/IGZGDriver.h"
#include "sc4/CellTextureModel.h"

namespace native {

struct TextureUse {
    int zoom = -1;        // a network's: the view's zoom at its last look-up; it stays while the view has that zoom
    bool kept = false;    // its number was given away without a count: it stays for the process
    bool recent = true;   // used since the last pass: in play it stays until the next one

    bool Over(int holders, int viewZoom, bool cityClosed) {
        if (kept || holders > 0) return !(recent = true);
        if (cityClosed) return true;
        if (zoom >= 0 && zoom == viewZoom) return !(recent = true);
        return !std::exchange(recent, false);
    }
};

// A material layer points at a texture binding whose first word points at the texture record that starts with the driver texture id.
struct TextureBinding {
    const std::uint32_t* record = &id;
    std::uint32_t id = 0;
    int width = 0, height = 0;   // SC4_TEXDEBUG
    std::uint32_t group = 0, instance = 0;   // the key it was asked for (the binding factory's GetTextureKey)
    int holders = 0;                 // material layers of model resources, model shadows, the texture this is the lit twin of
    TextureBinding* lit = nullptr;   // its lit twin, which it holds
    TextureUse use;

    int Holders() const { return holders; }
    void Delete(gd::cIGZGDriver& driver) {
        if (lit) --lit->holders;
        if (id == 0) return;   // a missing one
        driver.DeleteTextures(1, &id);
        OCB_LIVE_DEC("gltex_cached");
    }
};

// A lot base texture: every frame of the FSH.
struct LotTexture {
    std::vector<std::uint32_t> ids;
    sc4::CellTextureBinding binding;   // counts the cells that show it
    TextureUse use;

    int Holders() const { return binding.holders; }
    void Delete(gd::cIGZGDriver& driver) {
        if (!ids.empty()) driver.DeleteTextures(static_cast<int>(ids.size()), ids.data());
        for (std::size_t i = 0; i < ids.size(); ++i) OCB_LIVE_DEC("gltex_cached");
    }
};

template <class Key, class Record>
class TextureCache {
public:
    // The texture of `key`; load(record) makes it when it is not there (any more).
    template <class Load>
    Record& Get(const Key& key, Load load) {
        std::unique_ptr<Record>& slot = records_[key];
        if (!slot) {
            slot = std::make_unique<Record>();
            load(*slot);
        }
        slot->use.recent = true;
        return *slot;
    }
    void Release(gd::cIGZGDriver& driver, int viewZoom, bool cityClosed) {
        for (auto at = records_.begin(); at != records_.end();) {
            Record& record = *at->second;
            if (!record.use.Over(record.Holders(), viewZoom, cityClosed)) {
                ++at;
                continue;
            }
            record.Delete(driver);
            at = records_.erase(at);
        }
    }

private:
    std::map<Key, std::unique_ptr<Record>> records_;
};

}  // namespace native
