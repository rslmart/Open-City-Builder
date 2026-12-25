// When a cached texture of the models, networks and lots is deleted (app/TextureHold.h), and what the drawing's records name
// (render/scene/TextureUses.h): tapes, their copies and moves, and the ground textures.
#include <chrono>
#include <cstdio>
#include <map>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "app/TextureHold.h"
#include "render/scene/StaticDrawing.h"

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++failures; } } while (0)

int main() {
    using native::TextureHold;
    {   // a model's: gone when two passes in a row find no use of it, and nobody looked it up in between
        TextureHold hold;
        CHECK(!hold.Gone(false, 3) && hold.Gone(false, 3));   // just looked up
        hold.used = true, hold.uses = 1;
        CHECK(!hold.Gone(false, 3) && !hold.Gone(false, 3) && !hold.Gone(false, 3));
        hold.uses = 0;   // let go since the last pass: a picture used it since then
        CHECK(!hold.Gone(false, 3));
        hold.used = true;   // looked up
        CHECK(!hold.Gone(false, 3) && hold.Gone(false, 3));
        CHECK(!hold.Gone(true, 3) && !hold.Gone(false, 3) && hold.Gone(false, 3));   // a record of the drawing still names it
        hold.pinned = true;
        CHECK(!hold.Gone(false, 3) && !hold.Gone(false, 3));
    }
    {   // models come on the simulation thread while others go on the main thread
        TextureHold hold;
        hold.uses = 1000;
        std::thread city([&] { for (int i = 0; i < 1000; ++i) ++hold.uses; });
        for (int i = 0; i < 1000; ++i) hold.uses += -1;
        city.join();
        CHECK(hold.uses == 1000);
    }
    {   // a network's: while the view has the zoom it was last looked up at
        TextureHold hold;
        hold.zoom = 3;
        CHECK(!hold.Gone(false, 3) && !hold.Gone(false, 3) && !hold.Gone(false, 4));
        CHECK(!hold.Gone(false, 3) && !hold.Gone(false, 4));   // there and back
        CHECK(hold.Gone(false, 4) && hold.Gone(false, -1));    // another zoom; the city is closed
    }
    {   // a pass in pieces: the counter or the clock ends one, the next goes on from there, and each takes at least one entry
        using native::TexturePiece;
        std::map<int, std::unique_ptr<int>> cache;
        for (int i = 1; i <= 5; ++i) cache[i] = std::make_unique<int>(i);
        std::vector<int> seen;
        int at = 0;
        const auto sweep = [&](double ms, std::size_t textures) {
            TexturePiece piece(ms, textures);
            return native::SweepTextures(cache, at, piece, [&](int key, int& value) {
                seen.push_back(key);
                if (value % 2 == 0) return false;
                piece.Took(1);
                return true;
            });
        };
        CHECK(!sweep(1e9, 2) && (seen == std::vector<int>{1, 2, 3}) && at == 4);   // two textures went
        CHECK(sweep(1e9, 2) && (seen == std::vector<int>{1, 2, 3, 4, 5}) && at == 0 && cache.size() == 2);
        CHECK(!sweep(0.0, 100) && (seen.size() == 6) && at == 4);   // no time: one entry
        CHECK(sweep(0.0, 100) && seen.size() == 7 && at == 0);
    }
    {   // a pass: one part after the other, and the longest piece of each
        using Pass = native::TexturePass;
        Pass pass;
        int calls = 0;
        const auto turn = [&](double ms, bool cellsDone) {
            const native::TexturePiece piece;
            for (const Pass::Part part : {Pass::kRecords, Pass::kModels, Pass::kCells, Pass::kLots})
                pass.Go(part, piece, [&] {
                    ++calls;
                    if (part == Pass::kCells) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(ms));
                    return part != Pass::kCells || cellsDone;
                });
        };
        turn(0.0, true);
        CHECK(calls == 0 && pass.part == Pass::kParts);   // none is under way
        pass.part = Pass::kRecords;
        turn(20.0, false);
        CHECK(calls == 3 && pass.part == Pass::kCells);
        turn(0.0, true);
        CHECK(calls == 5 && pass.part == Pass::kParts);
        CHECK(pass.longest[Pass::kCells] >= 20.0 && pass.longest[Pass::kRecords] < 20.0 && pass.longest[Pass::kModels] < 20.0 && pass.longest[Pass::kLots] < 20.0);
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
    static_assert(sizeof(scene::GroundCell) == 64);   // a large city has a million
    {   // the ground textures: named on their way, then by the drawing; those of another zoom are forgotten
        scene::StaticDrawing drawing;
        drawing.link.BeginEpoch(1);
        auto* cells = new scene::StaticCells;
        for (std::uint32_t thing = 0; thing < 3; ++thing) {
            scene::GroundCell cell;
            cell.present = true;
            cell.zoom = static_cast<std::uint8_t>(thing == 1 ? 2 : 4);
            cell.texture = 30 + thing;
            cell.ready.zoom = static_cast<std::uint8_t>(thing == 0 ? 4 : 2);
            cell.ready.texture = 40 + thing;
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
        const auto named = [&] {
            std::vector<std::uint32_t> ids;
            for (std::uint32_t id = 0; id < 100; ++id)
                if (drawing.Names(id)) ids.push_back(id);
            return ids;
        };
        using Ids = std::vector<std::uint32_t>;
        CHECK((named() == Ids{30, 31, 32, 40, 41, 42}) && !drawing.Names(1u << 20));
        std::size_t at = 0;
        CHECK(!drawing.KeepZoom(4, at, [] { return false; }) && at == 0 && named().size() == 6);   // no time
        CHECK(drawing.KeepZoom(4, at, [] { return true; }) && at == 0);
        CHECK((named() == Ids{30, 32, 40}));   // the one a step made ready for this zoom too
        CHECK(drawing.Cell(0)->ready.texture == 40 && drawing.Cell(1)->ready.texture == 0 && drawing.Cell(1)->ready.zoom == scene::GroundCell::kNoView);
        CHECK(drawing.Cell(1)->texture == 0 && drawing.Cell(1)->zoom == scene::GroundCell::kNoView && drawing.Cell(0)->texture == 30);
        const auto draw = [&](std::uint32_t texture) {   // a draw at another zoom takes another one
            return drawing.DrawCell(2, [&](scene::GroundCell& cell) { return cell.texture = texture; });
        };
        CHECK(draw(50) == 50 && (named() == Ids{30, 40, 50}));
        CHECK(draw(30) == 30 && (named() == Ids{30, 40}));   // two have it
        CHECK(draw(32) == 32 && (named() == Ids{30, 32, 40}));
        auto* news = new scene::StaticRedraws;
        news->gone = {0};   // bulldozed: nothing at this zoom names its textures
        drawing.link.Remove(drawing.link.Insert(news, 1));
        drawing.link.Publish();
        CHECK(drawing.Acquire());
        CHECK(!drawing.Cell(0) && named() == Ids{32});
        drawing.Finish();
        const auto send = [&](std::uint32_t from, std::uint32_t to, std::uint32_t texture, bool keeps) {
            auto* next = new scene::StaticCells;
            for (std::uint32_t thing = from; thing < to; ++thing) {
                scene::GroundCell cell;
                cell.present = true;
                cell.zoom = 4;
                cell.texture = texture;
                cell.keeps = cell.keepsTexture = keeps;
                next->cells.emplace_back(thing, cell);
            }
            drawing.link.Remove(drawing.link.Insert(next, 1));
            drawing.link.Publish();
            CHECK(drawing.Acquire());
            drawing.Finish();
        };
        send(2, 3, 60, true);   // only its place changed: it keeps the one it was drawn with
        CHECK(named() == Ids{32});
        send(2, 3, 61, false);
        CHECK(named() == Ids{61});
        // The walk goes on where it stopped, and what comes behind it meanwhile stays named.
        constexpr std::uint32_t kPart = scene::StaticDrawing::kCellsAtOnce;
        send(0, 3 * kPart, 70, false);
        int most = 1;
        const auto more = [&] { return most-- > 0; };
        CHECK(!drawing.KeepZoom(3, at, more) && at == kPart && !drawing.Cell(kPart - 1)->texture && drawing.Cell(kPart)->texture == 70);
        send(1, 2, 71, false);
        most = 2;
        CHECK(drawing.KeepZoom(3, at, more) && at == 0 && named() == Ids{71});
        drawing.Drop();
        CHECK(named().empty());
        drawing.link.FreeReturned([](scene::StaticResource* r) {
            if (r->kind == scene::StaticResource::Kind::Redraws) delete static_cast<scene::StaticRedraws*>(r);
            else delete static_cast<scene::StaticCells*>(r);
        });
    }
    std::printf("%s\n", failures ? "FAILED" : "texture hold: all checks passed");
    return failures ? 1 : 0;
}
