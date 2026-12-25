// The script word `motionlog` (built-in mod "simthread", port): which packets of the moving view the drawing took, and when, and for each
// picture where every automaton was that was really handed to the graphics card. For measuring how smoothly they move; nothing is drawn
// otherwise by it. All of it is the main thread's: cSC43DRender calls it where it takes a packet and where it draws from one.
// The file is read by motioncheck.py, the packet times alone (text) by scripts/tests/render_movingplaces_test.cpp.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "platform/PerfLog.h"
#include "render/scene/MoverDrawing.h"
#include "render/scene/MovingPlaces.h"

namespace sc4 {

class MotionLog {
public:
    // As they are in the file, which starts with "OCBMOTN1" and the number of each (three uint32, and one that is 1 when it ran full).
    struct Packet {
        double taken = 0.0, stamp = 0.0;   // ms: when the drawing took it (or left it out); when its last animation tick was
        std::uint32_t number = 0, ticks = 0, rows = 0;
        enum : std::uint32_t { kStep = 1, kLeftOut = 2 };   // without kStep: made for the view alone, no animation tick since the last one taken
        std::uint32_t kind = 0;
        float rowsMs = 0.0f, takeMs = 0.0f;   // the city's side writing the rows; the drawing's side taking them (MovingPlaces::Take)
    };
    struct Picture {
        double at = 0.0;
        std::uint32_t packet = 0;             // its place in the list of packets
        std::uint32_t first = 0, count = 0;   // its things
        std::uint32_t others = 0;             // models drawn that belong to no automaton
        float shiftMs = 0.0f;                 // the shifts of all rows (MovingPlaces::Shift)
        std::uint32_t spare = 0;
    };
    struct Thing {
        std::uint32_t number = 0, type = 0;
        float drawn[3] = {}, newest[3] = {}, heading[3] = {};
        std::uint8_t flags = 0, relocations = 0;   // MovingPlace's
        std::uint8_t kind = 0;                     // scene::Moving::Kind
        std::uint8_t handed = 0;                   // 1: `drawn` is what the graphics card got; 0: a sprite or written-down calls, the row's place
    };
    static_assert(sizeof(Packet) == 40 && sizeof(Picture) == 32 && sizeof(Thing) == 48);
    static constexpr std::size_t kPackets = 60000;   // half an hour of steps

    // All memory is taken and touched now. pictures 0: the packets' times alone.
    void Start(std::size_t pictures, std::size_t things) {
        *this = {};
        packets_.resize(kPackets);
        pictures_.resize(pictures);
        things_.resize(pictures == 0 ? 0 : things);
        places_ = std::make_unique<scene::MovingPlaces>();
        on_ = true;
    }
    void Stop() { *this = {}; }
    bool On() const { return on_; }
    std::size_t Packets() const { return packetCount_; }
    std::size_t Pictures() const { return pictureCount_; }
    std::size_t Things() const { return thingCount_; }
    bool Full() const { return full_; }

    void Taken(const scene::MoverPicture& packet) {
        if (on_) Add(packet, false);
    }
    void LeftOut(const scene::MoverPicture& packet) {
        if (on_) Add(packet, true);
    }
    // A picture is drawn from the packet that was taken last.
    void Draws() {
        if (!on_ || pictures_.empty()) return;
        draws_ = pictureCount_ < pictures_.size() && any_ && !full_;
        if (!draws_) return;
        Picture& picture = pictures_[pictureCount_++];
        picture.at = platform::PerfNowMs();
        picture.packet = taken_;
        picture.first = static_cast<std::uint32_t>(thingCount_);
        const float fraction = places_->Fraction(picture.at);
        float sum = 0.0f;
        for (std::size_t row = 0; row < packets_[taken_].rows; ++row) sum += places_->Shift(row, fraction).to[0];
        unused_ = sum;
        picture.shiftMs = static_cast<float>(platform::PerfNowMs() - picture.at);
    }
    // One of its models was handed to the graphics card: with this transform, or as calls of its own (null).
    void Drawn(const scene::MoverPicture& packet, const scene::Moving& moving, const cS3DTransform* transform) {
        if (!draws_) return;
        Picture& picture = pictures_[pictureCount_ - 1];
        if (moving.row == 0) {
            ++picture.others;
            return;
        }
        if (thingCount_ == things_.size()) {   // this picture is not whole
            full_ = true;
            draws_ = false;
            thingCount_ = picture.first;
            --pictureCount_;
            return;
        }
        const scene::MovingPlace& row = packet.places[moving.row - 1];
        Thing& thing = things_[thingCount_++];
        ++picture.count;
        thing.number = row.number;
        thing.type = row.type;
        thing.flags = row.flags;
        thing.relocations = row.relocations;
        thing.kind = static_cast<std::uint8_t>(moving.kind);
        thing.handed = transform != nullptr;
        std::copy(row.place, row.place + 3, thing.newest);
        std::copy(row.heading, row.heading + 3, thing.heading);
        std::copy_n(transform ? transform->translation : row.place, 3, thing.drawn);
    }

    bool Write(const std::string& path) const {
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "wb"), &std::fclose);
        if (!file) return false;
        const std::uint32_t counts[4] = {static_cast<std::uint32_t>(packetCount_), static_cast<std::uint32_t>(pictureCount_), static_cast<std::uint32_t>(thingCount_), full_};
        const auto put = [&](const void* data, std::size_t size, std::size_t count) { return count == 0 || std::fwrite(data, size, count, file.get()) == count; };
        return put("OCBMOTN1", 1, 8) && put(counts, 4, 4) && put(packets_.data(), sizeof(Packet), packetCount_) &&
               put(pictures_.data(), sizeof(Picture), pictureCount_) && put(things_.data(), sizeof(Thing), thingCount_) && std::fflush(file.get()) == 0;
    }
    bool WriteTimes(const std::string& path) const {
        const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "w"), &std::fclose);
        if (!file) return false;
        std::fprintf(file.get(), "# taken_ms stamp_ms packet ticks kind(step|view|left) rows rows_ms take_ms\n");
        for (std::size_t i = 0; i < packetCount_; ++i) {
            const Packet& p = packets_[i];
            std::fprintf(file.get(), "%.3f %.3f %u %u %s %u %.4f %.4f\n", p.taken, p.stamp, p.number, p.ticks,
                         (p.kind & Packet::kLeftOut) != 0 ? "left" : (p.kind & Packet::kStep) != 0 ? "step" : "view", p.rows, static_cast<double>(p.rowsMs), static_cast<double>(p.takeMs));
        }
        return std::fflush(file.get()) == 0 && std::ferror(file.get()) == 0;
    }

private:
    void Add(const scene::MoverPicture& packet, bool leftOut) {
        if (packetCount_ == packets_.size()) {   // no picture without its packet
            full_ = true;
            draws_ = on_ = false;
            return;
        }
        Packet& out = packets_[packetCount_];
        out.taken = platform::PerfNowMs();
        out.stamp = packet.ticks.at;
        out.number = static_cast<std::uint32_t>(packet.number);
        out.ticks = packet.ticks.count;
        out.rows = static_cast<std::uint32_t>(packet.places.size());
        out.rowsMs = static_cast<float>(packet.rowsMs);
        out.kind = (!any_ || ticks_ != out.ticks ? Packet::kStep : 0u) | (leftOut ? Packet::kLeftOut : 0u);
        if (!leftOut) {
            any_ = true;
            ticks_ = out.ticks;
            taken_ = static_cast<std::uint32_t>(packetCount_);
            const double begin = platform::PerfNowMs();
            places_->Take(packet.places, out.taken, out.stamp, out.ticks);
            out.takeMs = static_cast<float>(platform::PerfNowMs() - begin);
        }
        ++packetCount_;
    }

    bool on_ = false, draws_ = false, full_ = false, any_ = false;
    std::uint32_t taken_ = 0, ticks_ = 0;
    std::size_t packetCount_ = 0, pictureCount_ = 0, thingCount_ = 0;
    std::vector<Packet> packets_;
    std::vector<Picture> pictures_;
    std::vector<Thing> things_;
    std::unique_ptr<scene::MovingPlaces> places_;
    volatile float unused_ = 0.0f;   // so that the timed shifts are worked out
};
inline MotionLog motionLog;

}  // namespace sc4
