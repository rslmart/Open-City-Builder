// The script word `motionlog` (built-in mod "simthread", port): which packets of the moving view the drawing took, and when, and for each
// picture where every automaton was that was really handed to the graphics card. For measuring how smoothly they move; nothing is drawn
// otherwise by it. All of it is the main thread's: cSC43DRender calls it where it takes a packet and where it draws from one.
// The file is read by motioncheck.py, and by scripts/tests/render_movingplaces_test.cpp, which compares the timing rules with it.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "platform/PerfLog.h"
#include "render/scene/MoverDrawing.h"

namespace sc4 {

class MotionLog {
public:
    // As they are in the file, which starts with "OCBMOTN2" and the number of each (three uint32, and one that is 1 when it ran full).
    struct Packet {
        double taken = 0.0, stamp = 0.0;   // ms: the time of the picture that took it, or when it was left out; when its last animation tick was
        std::uint32_t number = 0, ticks = 0, rows = 0;
        enum : std::uint32_t { kStep = 1, kLeftOut = 2 };   // without kStep: made for the view alone, no animation tick since the last one taken
        std::uint32_t kind = 0;
        float rowsMs = 0.0f;               // the city's side writing the rows
        std::uint32_t spare = 0;
    };
    struct Picture {
        double at = 0.0;                      // the time it is drawn for (MoverDrawing::Walk), not when its drawing came to the models: that may be long after
        std::uint32_t packet = 0;             // its place in the list of packets
        std::uint32_t first = 0, count = 0;   // its things
        std::uint32_t others = 0;             // models drawn that belong to no automaton
        float fraction = 0.0f, delay = 0.0f;  // how much of the way is drawn (render/scene/MovingPlaces.h), and MovingTime's delay, ms
    };
    struct Thing {   // a model of an automaton
        std::uint32_t number = 0, type = 0;
        float drawn[3] = {};                       // where the graphics card got it, a sprite the middle of its corners; not a number: unknown
                                                   // (calls written down on the city's side: with whatever place they were written)
        float newest[3] = {}, heading[3] = {};     // the automaton's row
        std::uint8_t flags = 0, relocations = 0;   // MovingPlace's
        std::uint8_t kind = 0;                     // scene::Moving::Kind
        enum : std::uint8_t { kCopy = 1, kHighlight = 2, kRider = 4, kView = 8 };   // its see-through copy; drawn once more, highlighted; an effect or an
                                                   // icon of it: `drawn` and `packet` are its anchor's, `newest` where the automaton was with that;
                                                   // the view (number kTheView, first of its picture): `drawn` and `newest` are its target,
                                                   // `heading` and `packet` the points right and down on the screen of a metre along x, y, z
        std::uint8_t extra = 0;
        float packet[3] = {};                      // as `drawn`, but where the packet has it: the difference is what the drawing moved it by
    };
    static_assert(sizeof(Packet) == 40 && sizeof(Picture) == 32 && sizeof(Thing) == 60);
    static constexpr std::size_t kPackets = 60000;   // half an hour of steps

    // All memory is taken and touched now.
    void Start(std::size_t pictures, std::size_t things) {
        *this = {};
        packets_.resize(kPackets);
        pictures_.resize(pictures);
        things_.resize(things);
        scene::movingMeasured = true;
    }
    void Stop() {
        scene::movingMeasured = false;
        *this = {};
    }
    static bool On() { return scene::movingMeasured.load(std::memory_order_relaxed); }
    std::size_t Packets() const { return packetCount_; }
    std::size_t Pictures() const { return pictureCount_; }
    std::size_t Things() const { return thingCount_; }
    bool Full() const { return full_; }

    void Taken(const scene::MoverPicture& packet, double now, bool leftOut = false) {
        if (!On() || full_) return;
        if (packetCount_ == packets_.size()) {   // no picture without its packet
            full_ = true;
            return;
        }
        Packet& out = packets_[packetCount_];
        out = {now, packet.ticks.at, static_cast<std::uint32_t>(packet.number), packet.ticks.count, static_cast<std::uint32_t>(packet.places.size()),
               (!any_ || ticks_ != packet.ticks.count ? Packet::kStep : 0u) | (leftOut ? Packet::kLeftOut : 0u), packet.rowsMs};
        if (!leftOut) {
            any_ = true;
            ticks_ = out.ticks;
            taken_ = static_cast<std::uint32_t>(packetCount_);
        }
        ++packetCount_;
    }
    // A picture is drawn from the packet that was taken last. Whether its models are to be told of (Drawn).
    bool Draws(double now, float fraction = 1.0f, double delay = 0.0) {
        if (!On() || full_ || !any_ || pictureCount_ == pictures_.size()) return false;
        pictures_[pictureCount_++] = {now, taken_, static_cast<std::uint32_t>(thingCount_), 0, 0, fraction, static_cast<float>(delay)};
        return true;
    }
    // One of them was handed to the graphics card, with something to draw; at: there; from: where the packet has it (null, both: unknown).
    void Drawn(const scene::MoverPicture& packet, const scene::Moving& moving, const float* at = nullptr, const float* from = nullptr, bool highlight = false) {
        if (full_) return;
        Picture& picture = pictures_[pictureCount_ - 1];
        if (moving.row == 0) {
            ++picture.others;
            return;
        }
        if (thingCount_ == things_.size()) {   // this picture is not whole
            full_ = true;
            thingCount_ = picture.first;
            --pictureCount_;
            return;
        }
        const scene::MovingPlace& row = packet.places[moving.row - 1];
        Thing& thing = things_[thingCount_++];
        ++picture.count;
        thing.number = row.number;
        thing.type = row.type;
        std::copy_n(row.place, 3, thing.newest);
        std::copy_n(row.heading, 3, thing.heading);
        thing.flags = row.flags;
        thing.relocations = row.relocations;
        thing.kind = static_cast<std::uint8_t>(moving.kind);
        thing.extra = static_cast<std::uint8_t>((moving.copy ? Thing::kCopy : 0) | (highlight ? Thing::kHighlight : 0));
        for (int i = 0; i < 3; ++i) {
            thing.drawn[i] = at ? at[i] : std::numeric_limits<float>::quiet_NaN();
            thing.packet[i] = from ? from[i] : std::numeric_limits<float>::quiet_NaN();
        }
    }
    void View(const scene::MovingPlace& row, const cS3DVector3& target, const float (&right)[3], const float (&down)[3]) {
        if (full_ || thingCount_ == things_.size()) return;
        Thing& thing = things_[thingCount_++];
        ++pictures_[pictureCount_ - 1].count;
        thing = {row.number, 0, {target.x, target.y, target.z}, {row.place[0], row.place[1], row.place[2]}, {right[0], right[1], right[2]},
                 row.flags, row.relocations, 0, Thing::kView, {down[0], down[1], down[2]}};
    }
    void Rides(const scene::MovingRide& ride, const scene::MovingShift& by) {
        if (full_ || thingCount_ == things_.size()) return;
        Thing& thing = things_[thingCount_++];
        ++pictures_[pictureCount_ - 1].count;
        thing = {};
        thing.number = ride.number;
        thing.extra = Thing::kRider;
        std::copy_n(ride.place, 3, thing.newest);
        std::copy_n(ride.heading, 3, thing.heading);
        std::copy_n(ride.anchor, 3, thing.packet);
        std::copy_n(ride.anchor, 3, thing.drawn);
        if (by.moves) by.Apply(ride.anchor, thing.drawn);
    }
    void Drawn(const scene::MoverPicture& packet, const scene::Moving& moving, const scene::Sprite& handed) {
        float at[3], from[3];
        Middle(handed, at);
        Middle(packet.sprites[moving.at], from);
        Drawn(packet, moving, at, from);
    }

    bool Write(const std::string& path) const {
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "wb"), &std::fclose);
        if (!file) return false;
        const std::uint32_t counts[4] = {static_cast<std::uint32_t>(packetCount_), static_cast<std::uint32_t>(pictureCount_), static_cast<std::uint32_t>(thingCount_), full_};
        const auto put = [&](const void* data, std::size_t size, std::size_t count) { return count == 0 || std::fwrite(data, size, count, file.get()) == count; };
        return put("OCBMOTN2", 1, 8) && put(counts, 4, 4) && put(packets_.data(), sizeof(Packet), packetCount_) &&
               put(pictures_.data(), sizeof(Picture), pictureCount_) && put(things_.data(), sizeof(Thing), thingCount_) && std::fflush(file.get()) == 0;
    }

private:
    static void Middle(const scene::Sprite& sprite, float (&out)[3]) {
        const auto& v = sprite.vertices;
        out[0] = (v[0].x + v[1].x + v[2].x + v[3].x) / 4.0f;
        out[1] = (v[0].y + v[1].y + v[2].y + v[3].y) / 4.0f;
        out[2] = (v[0].z + v[1].z + v[2].z + v[3].z) / 4.0f;
    }

    bool full_ = false, any_ = false;
    std::uint32_t taken_ = 0, ticks_ = 0;
    std::size_t packetCount_ = 0, pictureCount_ = 0, thingCount_ = 0;
    std::vector<Packet> packets_;
    std::vector<Picture> pictures_;
    std::vector<Thing> things_;
};
inline MotionLog motionLog;

}  // namespace sc4
