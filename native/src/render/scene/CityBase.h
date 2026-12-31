// The static view that stays on the card (built-in mod "modernbase", port), as the two farthest zooms draw it. The quadrants of the renderer's
// grid are taken together in blocks; what a block's things draw is written down as corners (render/gd/CityCards.h) and stays until one of them is
// another, comes, goes or moves, its picture arrives late, or the ground under it changes. All blocks together have one list, in today's order: by
// render pass, texture and depth. A block that is written down anew takes its things out of the list and puts the new ones in at their places.
//
// Everything is written down by one camera, that of the picture that began it all, so that what lies on each other in two blocks has the same depth
// to the last bit. A view that scrolls moves it as a whole. Another zoom, turn or tilt makes every block stale.
//
// The daylight is not in the corners (CardTape::day): another hour or month draws them again as they are. A house that lights its windows is a thing
// that changes: at nightfall the city switches a few of them every fifth of a second, for minutes in a big one.
//
// What no corner can carry has a place in the list too: there it is drawn as ever, by whoever drew it before.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>
#include <utility>
#include <vector>

#include "render/gd/CityCards.h"
#include "render/scene/BaseGround.h"
#include "render/scene/DrawOrder.h"
#include "render/scene/StaticDrawing.h"
#include "s3d/Camera.h"

namespace scene {

// Two cameras that are the same but for where they stand; then the way from a place in the one's picture to that in the other's. A camera that moves is
// worked out anew, so its axes and its place differ in their last bits: a thing far from it is a part of a point elsewhere then, and is drawn there too.
inline bool MoveOf(const s3d::cS3DCamera& before, const s3d::cS3DCamera& now, gd::CardMove& moved) {
    const cS3DTransform &to = now.ViewXform(), &from = before.ViewXform();
    const float *const screen = now.ProjectionMatrix(), *const was = before.ProjectionMatrix();
    if (to.scale != from.scale) return false;
    for (int i = 0; i < 16; ++i)
        if ((i >= 12 || i % 4 != 3) && (screen[i] != was[i] || (i < 12 && i % 5 != 0 && screen[i] != 0.0f))) return false;   // the others put the picture onto whole pixels: they change with each step
    for (int i = 0; i < 9; ++i)
        if (std::fabs(to.rotation[i / 3][i % 3] - from.rotation[i / 3][i % 3]) > 2e-6f) return false;
    for (int a = 0; a < 3; ++a) {
        double add = static_cast<double>(screen[a * 5]) * (static_cast<double>(to.translation[a]) - from.translation[a]) + (static_cast<double>(screen[a * 4 + 3]) - was[a * 4 + 3]);
        for (int b = 0; b < 3; ++b) {   // the turn from the old axes to the new ones, less none
            double turn = 0.0;
            for (int k = 0; k < 3; ++k) turn += (static_cast<double>(to.rotation[a][k]) - from.rotation[a][k]) * from.rotation[b][k];
            turn *= static_cast<double>(screen[a * 5]) / was[b * 5];
            moved.add[a][b] = static_cast<float>(turn);
            add -= turn * (static_cast<double>(was[b * 5]) * from.translation[b] + was[b * 4 + 3]);
        }
        moved.add[a][3] = static_cast<float>(add);
    }
    return true;
}

class CityBase final : public IStaticListener {
public:
    static constexpr int kSide = 4, kPasses = 12;   // quadrants of a block's side (32 units of the turned view each, not cells of the map); the renderer's passes
    enum : unsigned { kAgain = 1, kLate = 2 };      // what a thing says to its draw: it wants another pass; something of it was not there yet

    explicit CityBase(gd::ICityCards& cards) : cards_(cards), serial_(cards.Serial()) {}
    bool Has(const gd::ICityCards& cards) const { return &cards == &cards_ && cards.Serial() == serial_; }

    // ---- what makes a block stale ----
    void ThingChanged(std::uint32_t thing, Stale by = Stale::Record) override {
        if (thing < owner_.size() && owner_[thing] != 0) Mark(blocks_[owner_[thing] - 1], by);
    }
    // A list that only changed its order draws the same: what is kept is in an order of its own (OrderOf).
    void ListChanged(std::uint32_t quadrant, bool sameThings = false) override {
        if (sameThings) return void(reordered_ += counts_);
        if (side_ != 0) Mark(BlockAt(static_cast<int>(quadrant) / side_, static_cast<int>(quadrant) % side_), Stale::List);
    }
    void GroundChanged(int x, int z) {   // a point of it: up to four cells have it
        for (const int cellZ : {std::max(0, z - 1), z})
            for (const int cellX : {std::max(0, x - 1), x}) ground_[Square(gd::CitySquare(static_cast<std::uint32_t>(cellX), static_cast<std::uint32_t>(cellZ)))] = true;
        groundChanged_ = true;
    }
    void AllStale() {
        for (Block& block : blocks_) block = {}, Mark(block, Stale::All);
        std::ranges::fill(owner_, 0u);
        pieces_.clear(), fresh_.clear(), list_.clear(), runs_.clear(), olds_.clear(), free_.clear(), squares_.clear();
        end_ = loose_ = 0;
        cards_.BeginPictures();
        listed_ = false;
    }

    BaseGround ground;   // whoever compares it tells GroundChanged
    void Forget() {      // the city goes: nothing of it stays in the process either
        AllStale();
        GiveBack(blocks_, owner_, squares_, pieces_, next_, fresh_, runs_, list_, wait_, changed_);
        tape_ = {}, ground = {};
        side_ = 0;
        reach_ = {};
        perBlock_ = {};
    }
    bool AllWritten() const { return written != 0 && written == static_cast<std::size_t>(std::ranges::count(blocks_, true, &Block::written)); }   // by the last Update

    struct UpdateWork {
        std::size_t blocks = 0, things = 0, bytes = 0;
        double totalMs = 0.0, walkMs = 0.0, sortMs = 0.0, takeMs = 0.0, uploadMs = 0.0;
        std::array<std::uint32_t, static_cast<std::size_t>(Stale::Count)> stale{};   // of the blocks, by cause; one counts under each of its own
        std::uint32_t fresh = 0;       // ... with no cause: not looked at before
        std::uint32_t same = 0;        // ... whose hash of what they draw is the one they had
        std::uint32_t refused = 0;     // ... with a pass drawn as ever: none of them is among those, the tape has not its draw
        std::uint32_t reordered = 0;   // lists since the Update before that only changed their order, so no block went stale
        double hashMs = 0.0;           // for `same`: in none of the other times
        double listMs = 0.0;           // of uploadMs: the list of indices
    };
    UpdateWork TakeLongestUpdate() { return std::exchange(longestUpdate_, {}); }

    // ---- a picture ----
    // Writes down what is stale of the blocks that the quadrants x0..x1, z0..z1 show. record(thing, pass) draws it as ever, while the driver writes; it
    // gives kAgain and kLate. sortValue(thing) is asked after that. False: the card has no room.
    template <class Record, class SortValue>
    bool Update(const StaticDrawing& drawing, int x0, int z0, int x1, int z1, const float projection[4], Record&& record, SortValue&& sortValue, double (*now)() = nullptr) {
        UpdateWork work;
        counts_ = now != nullptr;
        work.reordered = std::exchange(reordered_, 0);
        const double began = now ? now() : 0.0;
        const StaticPicture& sent = drawing.link.Current().body;
        written = 0;
        if (static_cast<int>(sent.dimension) != side_) {
            side_ = static_cast<int>(sent.dimension);
            across_ = (side_ + kSide - 1) / kSide;
            blocks_.assign(static_cast<std::size_t>(across_) * static_cast<std::size_t>(across_), {});
            AllStale();
        }
        const StaticReach& reach = sent.reach;
        if (reach.x0 != reach_.x0 || reach.z0 != reach_.z0 || reach.x1 != reach_.x1 || reach.z1 != reach_.z1)
            for (Block& block : blocks_)
                if (block.cut) Mark(block, Stale::Reach);   // more of it may be here now, or less
        reach_ = reach;
        if (std::exchange(groundChanged_, false)) {
            for (const auto& [square, block] : squares_)
                if (ground_[Square(square)]) Mark(blocks_[block], Stale::Ground);
            ground_.fill(false);
        }
        if (loose_ > end_ / 2 && loose_ > (1u << 18)) AllStale();   // more holes than corners
        for (int turn = 0; turn < 2; ++turn) {
            const bool anew = !listed_;   // no picture is there yet: who has no room has none at all
            Want(drawing, x0, z0, x1, z1);
            if (wanted_.empty() && !leaves_ && listed_) return true;
            tape_.Clear();
            Reserve();
            tape_.takeMs = now ? &work.takeMs : nullptr;
            cards_.Record(&tape_);
            for (const std::uint32_t at : wanted_) {
                if (now) Tally(blocks_[at].why, work);
                Write(drawing, at, projection, record, sortValue);
                if (now) ++work.blocks, work.things += blocks_[at].things;
            }
            cards_.Record(nullptr);
            tape_.takeMs = nullptr;
            written = wanted_.size();
            if (written >= kManyBlocks) perBlock_ = {tape_.corners.size() / written + 1, tape_.indices.size() / written + 1, fresh_.size() / written + 1};
            if (!cards_.Full() || anew) break;
            AllStale();   // the pictures of all that has gone since are among them
        }
        const double layAt = now ? now() : 0.0;
        const bool room = Lay(now, work);
        if (now) {
            const double end = now();
            work.totalMs = end - began - work.hashMs;
            work.walkMs = layAt - began - work.takeMs;
            work.sortMs = end - layAt - work.uploadMs - work.hashMs;
            if (work.totalMs > longestUpdate_.totalMs) longestUpdate_ = work;
        }
        return room;
    }
    // moved, day: ICityCards::Look. old(thing, pass) draws what has no corners, as ever.
    template <class Old>
    void Draw(const gd::CardMove& moved, const float (&day)[3], Old&& old) {
        cards_.Look(moved, day);
        std::size_t from = 0;
        for (const Old_& one : olds_) {
            if (one.at > from) cards_.Draw(runs_.data() + from, one.at - from, tape_.states);
            from = one.at;
            old(one.thing, one.pass);
        }
        if (from < runs_.size()) cards_.Draw(runs_.data() + from, runs_.size() - from, tape_.states);
    }
    void SetDay(const float (&day)[3]) { std::copy_n(day, 3, tape_.day); }   // that the draws of the next Update have in their colours

    // ---- for the log and the lab ----
    bool Holds(std::uint32_t quadrant) const {   // things, written down
        const Block& block = blocks_[Number(static_cast<int>(quadrant) / side_, static_cast<int>(quadrant) % side_)];
        return block.written && block.things != 0;
    }
    void ListAnew() { anew_ = true; }   // the next Update makes the list as if a block had other pieces
    std::size_t written = 0;   // blocks, by the last Update
    struct Counts {
        std::size_t blocks = 0, things = 0, olds = 0, corners = 0, indices = 0, runs = 0, processBytes = 0;
        gd::CardBytes card;
    };
    Counts Count() const {
        Counts counts;
        for (const Block& block : blocks_) counts.blocks += block.written, counts.things += block.things, counts.corners += block.corners;
        counts.olds = olds_.size(), counts.runs = runs_.size();
        for (const gd::CardRun& run : runs_) counts.indices += run.count;
        counts.processBytes += blocks_.capacity() * sizeof(Block) + owner_.capacity() * sizeof owner_[0] + (pieces_.capacity() + next_.capacity() + fresh_.capacity()) * sizeof(Piece) +
                               (list_.capacity() + wait_.capacity()) * sizeof list_[0] + tape_.corners.capacity() * sizeof(gd::CardCorner) + tape_.indices.capacity() * sizeof(std::uint32_t) +
                               squares_.capacity() * sizeof squares_[0];
        counts.card = cards_.Bytes();
        return counts;
    }

private:
    struct Block {
        bool stale = true, written = false;
        bool cut = false;             // not all of it is sent: it is not empty there, and is written down again once it is
        bool renewed = false;         // by the Update under way
        std::uint32_t place = 0, room = 0, corners = 0, things = 0;   // on the card
        std::uint32_t from = 0;       // on the tape, its first corner
        std::uint32_t why = 0;        // it is stale: a bit of each Stale
        std::size_t hash = 0;         // of what it drew, the last time that was timed
    };
    struct Piece {   // what a thing draws in one pass with one state
        std::uint64_t order = 0;      // OrderOf
        std::uint32_t block = 0, first = 0, count = 0;    // indices: of the list, or of the tape until they are in it; count 0: as ever, and first is the thing
        std::uint32_t state = 0;
    };
    struct Old_ {
        std::size_t at = 0;           // before the run with this number
        std::uint32_t thing = 0;
        int pass = 0;
    };
    static constexpr int kThingBits = 22, kDepthBits = 22;
    static constexpr std::size_t kManyBlocks = 64;   // Reserve: fewer grow in the room that stays
    // Of the list, in indices: room for kGap (both in threes) behind every kEvery; changes closer than kJoin go up as one.
    static constexpr std::size_t kEvery = 768, kGap = 96, kJoin = 64, kFar = 64 * kEvery;
    static constexpr std::uint32_t kThings = (1u << kThingBits) - 1;
    // Smaller is earlier: the pass, then DepthKey from the greatest on, of a depth that may leave its 16 bits while the view scrolls, then the number.
    static std::uint64_t OrderOf(int pass, std::uint32_t sortValue, std::uint32_t depth, std::uint32_t thing) {
        if (contentNumbers) sortValue = ContentSortValue(sortValue);
        const std::uint32_t texture = ((sortValue >> 16) + sortValue + 1) & 0xffff;   // (every depth on the screen is over 65535)
        const auto deep = static_cast<std::uint32_t>(std::clamp(static_cast<std::int32_t>(depth) + (1 << (kDepthBits - 2)), 0, (1 << kDepthBits) - 1));
        return static_cast<std::uint64_t>(pass) << 60 | static_cast<std::uint64_t>(0xffff - texture) << (kDepthBits + kThingBits) |
               static_cast<std::uint64_t>((1u << kDepthBits) - 1 - deep) << kThingBits | std::min(thing, kThings);
    }
    std::size_t Number(int x, int z) const { return static_cast<std::size_t>(x / kSide) * static_cast<std::size_t>(across_) + static_cast<std::size_t>(z / kSide); }
    Block& BlockAt(int x, int z) { return blocks_[Number(x, z)]; }
    void Mark(Block& block, Stale by) const { block.stale = true, block.why |= std::uint32_t{counts_} << static_cast<int>(by); }
    static void Tally(std::uint32_t why, UpdateWork& work) {
        work.fresh += why == 0;
        for (std::size_t i = 0; i < work.stale.size(); ++i) work.stale[i] += why >> i & 1;
    }
    // For the log: a hash match, of each block just written, of its pieces in the order drawn (fresh_, sorted) with the one it had.
    void Compare(UpdateWork& work) {
        const auto mix = [](std::size_t& hash, std::uint64_t value) { hash = (hash ^ static_cast<std::size_t>(value)) * static_cast<std::size_t>(1099511628211ull); };
        std::vector<std::size_t> hash(blocks_.size(), 1);   // 0: a pass of it is drawn as ever
        for (const Piece& piece : fresh_) {
            std::size_t& of = hash[piece.block];
            if (piece.count == 0) of = 0;
            if (of == 0) continue;
            mix(of, piece.order), mix(of, piece.state), mix(of, piece.count);
            for (std::uint32_t i = 0; i < piece.count; ++i)
                mix(of, std::hash<std::string_view>{}({reinterpret_cast<const char*>(&tape_.corners[tape_.indices[piece.first + i]]), sizeof(gd::CardCorner)}));
        }
        for (const std::uint32_t at : wanted_) {
            work.refused += hash[at] == 0;
            work.same += hash[at] != 0 && hash[at] == blocks_[at].hash;
            blocks_[at].hash = hash[at];
        }
    }

    // A thing belongs to the block of its first quadrant, or the first one that is sent.
    bool Leads(std::uint32_t entry, int x, int z) const { return ((entry & 1) != 0 || x == reach_.x0) && ((entry & 2) != 0 || z == reach_.z0); }
    void Want(const StaticDrawing& drawing, int x0, int z0, int x1, int z1) {
        wanted_.clear();
        const auto want = [this](int x, int z) {
            Block& block = BlockAt(x, z);
            if (block.stale && !std::exchange(block.renewed, true)) wanted_.push_back(static_cast<std::uint32_t>(Number(x, z)));
        };
        if (x0 <= x1 && z0 <= z1) {
            for (int x = x0 / kSide * kSide; x <= x1; x += kSide)
                for (int z = z0 / kSide * kSide; z <= z1; z += kSide) want(x, z);
            const auto lead = [&](int x, int z) {   // of what reaches in from another block
                const StaticQuadrant* const here = drawing.Quadrant(At(x, z));
                if (!here) return;
                for (std::uint32_t entry : here->things) {
                    int atX = x, atZ = z;
                    while (!Leads(entry, atX, atZ)) {
                        const bool left = (entry & 1) == 0 && atX != reach_.x0;
                        const StaticQuadrant* const next = drawing.Quadrant(At(atX - left, atZ - !left));
                        if (!next) break;
                        const auto same = std::ranges::find_if(next->things, [entry](std::uint32_t other) { return other >> 2 == entry >> 2; });
                        if (same == next->things.end()) break;
                        entry = *same, atX -= left, atZ -= !left;
                    }
                    want(atX, atZ);
                }
            };
            for (int z = z0; z <= z1; ++z) lead(x0, z);
            for (int x = x0 + 1; x <= x1; ++x) lead(x, z0);
        }
        leaves_ = false;
        for (Block& block : blocks_) leaves_ |= block.stale && block.written && !block.renewed;   // it is not looked at, and no longer right
    }
    static constexpr std::uint32_t kGroundSide = 1024 / gd::kCitySquareCells;
    static std::size_t Square(std::uint32_t square) {
        constexpr std::uint32_t mask = kGroundSide - 1;
        return (square >> 16 & mask) * kGroundSide + (square & mask);
    }
    std::size_t At(int x, int z) const { return static_cast<std::size_t>(x) * static_cast<std::size_t>(side_) + static_cast<std::size_t>(z); }

    template <class Record, class SortValue>
    void Write(const StaticDrawing& drawing, std::uint32_t at, const float projection[4], Record&& record, SortValue&& sortValue) {
        Block& block = blocks_[at];
        const int left = static_cast<int>(at) / across_ * kSide, top = static_cast<int>(at) % across_ * kSide;
        const int right = std::min(left + kSide, side_) - 1, bottom = std::min(top + kSide, side_) - 1;
        const std::size_t firstCorner = tape_.corners.size();
        bool late = false;
        tape_.squares.clear();
        block.things = 0;
        for (int x = std::max(left, reach_.x0); x <= std::min(right, reach_.x1); ++x)
            for (int z = std::max(top, reach_.z0); z <= std::min(bottom, reach_.z1); ++z) {
                const StaticQuadrant* const quadrant = drawing.Quadrant(At(x, z));
                if (!quadrant) continue;
                for (const std::uint32_t entry : quadrant->things) {
                    if (!Leads(entry, x, z)) continue;
                    const std::uint32_t thing = entry >> 2;
                    if (thing >= owner_.size()) owner_.resize(thing + 1 + thing / 2);
                    owner_[thing] = at + 1;
                    ++block.things;
                    const std::size_t begin = fresh_.size();
                    for (int pass = 0; pass < kPasses; ++pass) {
                        const std::size_t corners = tape_.corners.size(), indices = tape_.indices.size(), runs = tape_.runs.size();
                        const unsigned refused = std::exchange(tape_.refused, 0), says = record(thing, pass);
                        if (tape_.refused != 0) {   // all of this pass as ever, or its own order would be lost
                            tape_.corners.resize(corners), tape_.indices.resize(indices), tape_.runs.resize(runs);
                            fresh_.push_back({static_cast<std::uint64_t>(pass), at, thing, 0, 0});
                        }
                        tape_.refused += refused;
                        for (std::size_t i = runs; i < tape_.runs.size(); ++i)
                            fresh_.push_back({static_cast<std::uint64_t>(pass), at, tape_.runs[i].first, tape_.runs[i].count, tape_.runs[i].state});
                        late |= (says & kLate) != 0;
                        if ((says & kAgain) == 0) break;
                    }
                    if (fresh_.size() == begin) continue;
                    const std::uint32_t sort = sortValue(thing), depth = DepthOf(drawing.Box(thing), projection);
                    for (std::size_t i = begin; i < fresh_.size(); ++i) fresh_[i].order = OrderOf(static_cast<int>(fresh_[i].order), sort, depth, thing);
                }
            }
        block.from = static_cast<std::uint32_t>(firstCorner);
        block.corners = static_cast<std::uint32_t>(tape_.corners.size() - firstCorner);
        block.cut = left < reach_.x0 || top < reach_.z0 || right > reach_.x1 || bottom > reach_.z1 || (reach_.x0 > 0 && left == reach_.x0) || (reach_.z0 > 0 && top == reach_.z0);
        block.stale = false, block.why = 0;
        if (late) Mark(block, Stale::Late);
        block.written = true;
        for (const std::uint32_t square : tape_.squares) squares_.push_back({square, at});
        if (squares_.size() > 2 * squaresOnce_ + 4096) {   // a block written again names its squares again: that does no harm, but it adds up
            std::ranges::sort(squares_);
            squares_.erase(std::unique(squares_.begin(), squares_.end()), squares_.end());
            squaresOnce_ = squares_.size();
        }
    }

    void Free(Block& block) {
        if (block.room != 0) free_.push_back({block.place, block.room}), loose_ += block.room;
        block.place = block.room = 0;
    }
    void Place(Block& block) {
        if (block.corners <= block.room) return;
        Free(block);
        for (auto& [place, room] : free_) {
            if (room < block.corners) continue;
            block.place = place, block.room = block.corners;
            place += block.corners, room -= block.corners, loose_ -= block.corners;
            return;
        }
        block.place = end_, block.room = block.corners;
        end_ += block.corners;
    }
    // A whole city's writing is given back once it is on the card (Lay), and the next one grows from nothing: copied again at every doubling. It gets
    // the room at once that the last one needed for as many blocks.
    void Reserve() {
        const std::size_t blocks = wanted_.size();
        if (blocks < kManyBlocks) return;
        const auto room = [blocks](auto& list, std::size_t each) { list.reserve(blocks * (each + each / 8)); };
        room(tape_.corners, perBlock_[0]), room(tape_.indices, perBlock_[1]), room(fresh_, perBlock_[2]);
    }

    // What was written down goes onto the card, and into the list.
    bool Lay(double (*now)(), UpdateWork& work) {
        for (Block& block : blocks_) {   // what is stale and not looked at goes: its things may be elsewhere by now
            if (!block.stale || !block.written || block.renewed) continue;
            Free(block);
            block = {};
            block.renewed = true;
        }
        bool room = true;
        std::size_t from = 0, corner = 0;   // of the tape: what waits to be put, and up to where
        std::uint32_t place = 0;
        const auto put = [&] {
            if (corner > from) {
                const double began = now ? now() : 0.0;
                room = cards_.Put(place, tape_.corners.data() + from, corner - from) && room;
                if (now) {
                    work.uploadMs += now() - began;
                    work.bytes += (corner - from) * sizeof(gd::CardCorner);
                }
            }
            from = corner;
        };
        for (const std::uint32_t at : wanted_) {
            Block& block = blocks_[at];
            Place(block);
            if (block.corners == 0) continue;
            if (place + (corner - from) != block.place) put(), place = block.place;
            corner += block.corners;
        }
        put();
        std::stable_sort(fresh_.begin(), fresh_.end(), Before);
        if (now) {
            const double began = now();
            Compare(work);
            work.hashMs = now() - began;
        }
        std::erase_if(free_, [](const auto& hole) { return hole.second == 0; });
        const bool anew = std::exchange(anew_, false);
        const bool stays = !anew && listed_ && Stays();
        if (stays) fresh_.clear();
        else Merge(anew);
        for (Block& block : blocks_) block.renewed = false;
        if (tape_.corners.capacity() > (1u << 20) && tape_.corners.size() * 4 > tape_.corners.capacity()) GiveBack(tape_.corners, tape_.indices, fresh_);   // all of a city: once
        listed_ = true;
        if (!room || stays || changed_.empty() || list_.empty()) return room;
        const double began = now ? now() : 0.0;
        const std::size_t sent = cards_.List(list_, changed_);
        if (now) {
            work.listMs = now() - began;
            work.uploadMs += work.listMs;
            work.bytes += sent;
        }
        return sent != 0;
    }
    // The blocks under way have the pieces that they had, at their places: a house that lit its windows has other corners and no other list.
    bool Stays() {
        auto one = fresh_.cbegin();
        for (const Piece& piece : pieces_) {
            const Block& block = blocks_[piece.block];
            if (!block.renewed) continue;
            if (one == fresh_.cend() || one->order != piece.order || one->block != piece.block || one->count != piece.count || one->state != piece.state) return false;
            if (piece.count == 0 && one->first != piece.first) return false;
            for (std::uint32_t i = 0; i < piece.count; ++i)
                if (list_[piece.first + i] != tape_.indices[one->first + i] + (block.place - block.from)) return false;
            ++one;
        }
        return one == fresh_.cend();
    }
    // The pieces that stay and the fresh ones, in their order, and the list. The list is as the card has it: what stays keeps its place there, and
    // between pieces is room (indices 0, 0, 0 are no triangle, so the runs draw what they would without it). A fresh piece goes where its order has
    // it and pushes what follows, as far as the next room takes that up. anew: what is laid counts as changed, whatever was there.
    void Merge(bool anew) {
        const bool all = pieces_.empty();
        runs_.clear(), olds_.clear(), changed_.clear(), wait_.clear();
        Fit(next_, pieces_.size() + fresh_.size());
        const std::size_t length = list_.size();
        Piece* to = next_.data();
        std::size_t at = 0, indices = 0, furthest = 0;   // where wait_ goes; of all pieces; the most that had to wait
        bool left = false;                               // a piece went since the last that stayed
        const auto lay = [&](std::size_t upto) {         // what waits goes to its place, and from its end to `upto` is room
            const std::size_t end = at + wait_.size();
            furthest = std::max(furthest, wait_.size());
            const bool same = !anew && upto <= list_.size() && std::equal(wait_.begin(), wait_.end(), list_.begin() + static_cast<std::ptrdiff_t>(at)) &&
                              std::all_of(list_.begin() + static_cast<std::ptrdiff_t>(end), list_.begin() + static_cast<std::ptrdiff_t>(upto), [](std::uint32_t i) { return i == 0; });
            if (!same) {
                if (upto > list_.size()) list_.resize(upto);
                std::ranges::copy(wait_, list_.begin() + static_cast<std::ptrdiff_t>(at));
                std::fill(list_.begin() + static_cast<std::ptrdiff_t>(end), list_.begin() + static_cast<std::ptrdiff_t>(upto), 0u);
                if (!changed_.empty() && at <= changed_.back().second + kJoin) changed_.back().second = upto;
                else changed_.push_back({at, upto});
            }
            wait_.clear();
        };
        const auto put = [&](const Piece& piece, std::size_t first) {
            *to = piece;
            if (piece.count != 0) to->first = static_cast<std::uint32_t>(first), indices += piece.count;
            Note(*to++);
        };
        const Piece* now = pieces_.data();
        const Piece* const end = now + pieces_.size();
        auto one = fresh_.cbegin();
        while (now != end || one != fresh_.cend()) {
            for (; one != fresh_.cend() && (now == end || Before(*one, *now)); ++one) {
                const std::uint32_t shift = blocks_[one->block].place - blocks_[one->block].from;
                put(*one, at + wait_.size());
                for (std::uint32_t i = 0; i < one->count; ++i) wait_.push_back(tape_.indices[one->first + i] + shift);
            }
            for (; now != end && blocks_[now->block].renewed; ++now) left = true;
            for (; now != end && !blocks_[now->block].renewed && !(one != fresh_.cend() && Before(*one, *now)); ++now) {
                if (now->count == 0) {
                    put(*now, 0);
                } else if (now->first >= at + wait_.size()) {   // it stays where it is
                    if (left || !wait_.empty()) lay(now->first), left = false;
                    at = now->first + now->count;
                    put(*now, now->first);
                } else {   // pushed: read before anything is laid over it
                    const auto from = list_.begin() + static_cast<std::ptrdiff_t>(now->first);
                    put(*now, at + wait_.size());
                    wait_.insert(wait_.end(), from, from + now->count);
                }
            }
        }
        if (!wait_.empty()) lay(at + wait_.size());
        next_.resize(static_cast<std::size_t>(to - next_.data()));
        // The room has run out (at the end, or here: far was pushed), or too much of the list is room: it is spread anew.
        if (list_.size() != length || furthest > kFar || list_.size() > indices + indices * 3 / 10) Spread(indices);
        pieces_.swap(next_);
        if (all) Fit(next_, pieces_.size());   // or the first edit would wait for it
        if (wait_.capacity() > (1u << 20)) GiveBack(wait_);
        fresh_.clear();
    }
    void Note(const Piece& piece) {   // in the runs, or in what is drawn as ever between them
        if (piece.count == 0) return void(olds_.push_back({runs_.size(), piece.first, static_cast<int>(piece.order >> 60)}));
        const bool joins = !runs_.empty() && runs_.back().state == piece.state && (olds_.empty() || olds_.back().at < runs_.size());
        if (!joins) runs_.push_back({piece.state, piece.first, 0});
        runs_.back().count = piece.first + piece.count - runs_.back().first;
    }
    // All of the list anew, with room behind every kEvery indices and at the end.
    void Spread(std::size_t indices) {
        std::vector<std::uint32_t> list;
        list.reserve(indices + indices / kEvery * kGap + indices / 8);
        std::size_t since = 0;
        runs_.clear(), olds_.clear();
        for (Piece& piece : next_) {
            if (piece.count != 0) {
                if (since >= kEvery) list.resize(list.size() + kGap), since = 0;
                const auto from = list_.begin() + static_cast<std::ptrdiff_t>(piece.first);
                piece.first = static_cast<std::uint32_t>(list.size()), since += piece.count;
                list.insert(list.end(), from, from + piece.count);
            }
            Note(piece);
        }
        list.resize(list.size() + list.size() / 16);
        list_.swap(list);
        changed_.assign(1, {0, list_.size()});
    }
    // Room for that many, and for what the next edits add: a new place for megabytes costs more than all the rest of an edit.
    template <class T>
    static void Fit(std::vector<T>& list, std::size_t count) {
        if (list.capacity() < count) list = {}, list.reserve(count + count / 8);
        list.resize(count);
    }
    template <class... List>
    static void GiveBack(List&... lists) { (List().swap(lists), ...); }
    static bool Before(const Piece& a, const Piece& b) { return a.order < b.order; }

    gd::ICityCards& cards_;
    const std::uint64_t serial_;
    gd::CardTape tape_;
    UpdateWork longestUpdate_;
    int side_ = 0, across_ = 0;   // the grid's, in quadrants and in blocks
    StaticReach reach_;
    std::array<std::size_t, 3> perBlock_{};   // corners, indices, pieces: by the last writing of many blocks
    std::vector<Block> blocks_;
    std::vector<std::uint32_t> owner_;   // by thing: its block, plus one
    std::vector<std::pair<std::uint32_t, std::uint32_t>> squares_;   // of the ground, and a block that lies on it; some twice
    std::size_t squaresOnce_ = 0;   // how many they were without those, when last looked at
    std::vector<std::uint32_t> wanted_, list_, wait_;   // list_: as the card has it; wait_: Merge's, to be laid
    gd::CardRanges changed_;                              // of list_
    std::vector<Piece> pieces_, next_, fresh_;   // in their order; those of the blocks under way
    std::vector<gd::CardRun> runs_;
    std::vector<Old_> olds_;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> free_;   // places on the card, and their rooms
    std::uint32_t end_ = 0, loose_ = 0;
    std::uint32_t reordered_ = 0;   // since the last Update
    bool counts_ = false;           // the last Update was timed: for the log, the causes are kept
    bool listed_ = false, leaves_ = false, groundChanged_ = false, anew_ = false;
    std::array<bool, kGroundSide * kGroundSide> ground_{};   // the squares of it that changed
};

}  // namespace scene
