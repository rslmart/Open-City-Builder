// When a cached texture of the models, networks and lots is deleted (app/TextureHold.h), and what the drawing's records name
// (render/scene/TextureUses.h): tapes, their copies and moves, and the ground textures.
#include <cstdio>
#include <set>
#include <type_traits>
#include <utility>

#include "app/TextureHold.h"
#include "render/scene/StaticDrawing.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    using native::TextureHold;
    constexpr double kKept = TextureHold::kKeptMs;
    {   // a model's: by its uses, and a while longer
        TextureHold hold;
        hold.uses = 1;
        CHECK(!hold.Gone(false, 3, 100 * kKept));
        hold.uses = 0;
        CHECK(!hold.Gone(false, 3, 101 * kKept - 1) && hold.Gone(false, 3, 101 * kKept));
        CHECK(!hold.Gone(true, 3, 200 * kKept) && !hold.Gone(false, 3, 201 * kKept - 1));   // a record of the drawing still names it
        hold.pinned = true;
        CHECK(!hold.Gone(false, 3, 900 * kKept));
    }
    {   // a network's: while the view has the zoom it was last looked up at
        TextureHold hold;
        hold.zoom = 3;
        CHECK(!hold.Gone(false, 3, 10 * kKept) && !hold.Gone(false, 4, 11 * kKept - 1));
        CHECK(!hold.Gone(false, 3, 11 * kKept - 1) && !hold.Gone(false, 4, 11 * kKept));   // there and back in time
        CHECK(hold.Gone(false, 4, 12 * kKept) && hold.Gone(false, -1, 12 * kKept));        // another zoom; the city is closed
    }
    using scene::TextureUses;
    {   // a tape names its textures until it is cleared; a copy names them too, a move does not count
        using Tape = scene::DrawTape<SC4DrawContext>;
        static_assert(std::is_nothrow_move_constructible_v<TextureUses> && std::is_nothrow_move_assignable_v<TextureUses>);
        Tape tape;
        for (const std::uint32_t id : {0u, 5u, 5u, 900u}) tape.textures.Add(id);
        CHECK(!TextureUses::Named(0) && TextureUses::Named(5) && TextureUses::Named(900) && !TextureUses::Named(6) && !TextureUses::Named(1u << 20));
        {
            const Tape kept = tape.Trimmed();
            tape.Clear();
            CHECK(TextureUses::Named(5));
            Tape other;
            other.textures.Add(7);
            Tape moved = kept;
            std::swap(moved, other);
            other.Clear();
            CHECK(TextureUses::Named(5) && TextureUses::Named(7));
        }
        CHECK(!TextureUses::Named(5) && !TextureUses::Named(7) && !TextureUses::Named(900));
    }
    {   // the ground textures: named on their way, then the drawing's own; those of another zoom are forgotten
        scene::StaticDrawing drawing;
        drawing.link.BeginEpoch(1);
        auto* cells = new scene::StaticCells;
        for (std::uint32_t thing = 0; thing < 3; ++thing) {
            scene::GroundCell cell;
            cell.present = true;
            cell.zoom = static_cast<std::uint8_t>(thing == 1 ? 2 : 4);
            cell.texture = 30 + thing;
            cells->cells.emplace_back(thing, cell);
            cells->uses.Add(cell.texture);
        }
        drawing.link.Remove(drawing.link.Insert(cells, 1));
        drawing.link.Publish();
        const auto freeReturned = [&] { drawing.link.FreeReturned([](scene::StaticResource* r) { delete static_cast<scene::StaticCells*>(r); }); };
        CHECK(drawing.Acquire() && TextureUses::Named(30));
        drawing.Finish();   // no further packet is needed
        freeReturned();
        CHECK(!TextureUses::Named(30));
        std::multiset<std::uint32_t> named;
        drawing.KeepZoom(4, [&](std::uint32_t id) { named.insert(id); });
        CHECK((named == std::multiset<std::uint32_t>{30, 32}));
        CHECK(drawing.Cell(1)->texture == 0 && drawing.Cell(1)->zoom == scene::GroundCell::kNoView && drawing.Cell(0)->texture == 30);
        drawing.Drop();
        freeReturned();
    }
    std::printf("%s\n", failures ? "FAILED" : "texture hold: all checks passed");
    return failures ? 1 : 0;
}
