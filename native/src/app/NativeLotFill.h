// NativeLotFill — the "lotfill" mod's layer in the city view (not game code; the rule itself is sc4/LotFill.h). Its pieces are the
// game's own props, flora and lot textures, kept out of the occupant manager; the model maker makes their models, as for the
// place-lot tool's preview (ShowPreviewOccupant): a save, the simulators and the query know nothing of them.
// When a city opens it is read and filled over the next ticks; what the city's messages tell of later is read again and laid out anew.
#pragma once
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "gz/cIGZMessage2.h"
#include "rz/cRZAutoRefCount.h"
#include "s3d/ModelInstance.h"
#include "sc4/CameraControl.h"
#include "sc4/CellTextureModel.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Lot.h"
#include "sc4/LotFill.h"
#include "sc4/ModelMaker.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkTool.h"
#include "sc4/PlaceableObject.h"
#include "sc4/PowerSimulator.h"
#include "sc4/PropManager.h"
#include "sc4/PropOccupantInterface.h"
#include "sc4/PropOccupantVisualEffectIds.h"
#include "sc4/ZoneDeveloper.h"

namespace native {

using LotFillCells = sc4::SC4RectT<int>;   // both ends included

// What stands on open land, into these cells of the map: by the box, with the inset of the occupant manager's query for city cells. A power pole,
// a wire over a cell and a network's pylon: the cell that `wire` tells (the power simulator's look-up, IPowerHost::WireCell).
template <class Wire>
void ReadOccupant(sc4::lotfill::Map& map, const LotFillCells& cells, sc4::cISC4Occupant& occupant, Wire wire) {
    using namespace sc4;
    using lotfill::Ground;
    if (int x = 0, z = 0; wire(&occupant, x, z) && x >= cells.x0 && z >= cells.z0 && x <= cells.x1 && z <= cells.z1) map.cells[std::size_t(z) * map.width + x].planted = true;
    Ground ground = Ground::Open;   // a plant or the like: the cell stays open, and empty
    bool turned = false;
    switch (occupant.GetType()) {
        case kModelOccupantTypeFlora:
        case kModelOccupantTypeLotBaseTexture: break;
        case kModelOccupantTypeBuilding: ground = Ground::Taken; break;
        case kModelOccupantTypeProp:
            // Smoke, dust, sparks: nothing stands there, and a building site's sparks move about untold (cSC4ConstructionOccupant::RepositionSparks).
            if (void* effect = nullptr; occupant.QueryInterface(kGZIID_cISC4PropOccupantVisualEffect, &effect)) return void(occupant.Release());
            if (const auto* prop = dynamic_cast<cISC4PropOccupant*>(&occupant)) turned = prop->GetOrientation() & 1;
            break;
        case kModelOccupantTypeNetwork: {
            constexpr auto bit = [](eNetworkType type) { return kFlagForNetworkType[type]; };
            const auto* piece = dynamic_cast<cSC4NetworkOccupant*>(&occupant);
            const std::uint32_t types = piece ? piece->GetNetworkFlag() & 0x1fff & ~(bit(kNetworkPipe) | bit(kNetworkSubway)) : 0;
            if (types == 0 || (piece->GetNetworkFlag() & 0x80000000u)) return;   // only what lies under the ground, or a tool's preview
            ground = types & (bit(kNetworkRail) | bit(kNetworkHighway) | bit(kNetworkGroundHighway)) ? Ground::Railway : Ground::Network;
            break;
        }
        default: return;
    }
    float low[3], high[3];
    occupant.GetBoundingBox(low, high);
    if (turned) {   // its box is not turned with it
        const float x = (low[0] + high[0]) / 2, z = (low[2] + high[2]) / 2, w = (high[0] - low[0]) / 2, d = (high[2] - low[2]) / 2;
        low[0] = x - d, high[0] = x + d, low[2] = z - w, high[2] = z + w;
    }
    const auto cell = [](float at) { return static_cast<int>(std::floor(at / 16.0f)); };
    const int x0 = cell(low[0] + 0.1f), z0 = cell(low[2] + 0.1f), x1 = std::max(x0, cell(high[0] - 0.1f)), z1 = std::max(z0, cell(high[2] - 0.1f));
    for (int z = std::max(z0, cells.z0); z <= std::min(z1, cells.z1); ++z)
        for (int x = std::max(x0, cells.x0); x <= std::min(x1, cells.x1); ++x) {
            lotfill::Cell& at = map.cells[std::size_t(z) * map.width + x];
            if (ground == Ground::Open) at.planted = true;
            else if (at.ground == Ground::Open || (ground != Ground::Taken && (at.ground == Ground::Network || at.ground == Ground::Water))) at.ground = ground;
        }
}

// What the layer shows, cell by cell. The models are made for one zoom and rotation, as all models are, and only around the view.
class LotFillPieces {
public:
    using Cells = LotFillCells;
    static constexpr int kNearestFarZoom = 1;   // at this zoom and farther out nothing is shown, so nothing is in the region's picture
    static constexpr int kAhead = 4, kBehind = 12;   // cells around the view: made this far, and taken away that much farther out

    struct Place {
        sc4::lotfill::FillCell plan;
        std::size_t done = 0;   // of its lawn and then its objects
        cRZAutoRefCount<sc4::cISC43DPlaceableObject> lawn{};
        std::vector<cRZAutoRefCount<sc4::cISC4Occupant>> occupants{};   // visible (flag), in no manager
    };
    std::map<std::pair<int, int>, Place> places;   // by z and x
    std::size_t Waiting() const { return queue_.size(); }

    // What is planned for a cell now. As before: what is shown stays. Else it goes at once, and the new comes with the next Show.
    void Plan(sc4::lotfill::FillCell&& cell, sc4::cSC4ModelMaker* maker) {
        const bool empty = !cell.lawn && cell.objects.empty();
        const auto at = places.find({cell.z, cell.x});
        if (at == places.end() ? empty : at->second.plan == cell) return;
        planned_ = true;
        queue_.clear();   // it points to places
        if (at != places.end()) TakeAway(at->second, maker), places.erase(at);
        if (!empty) places[{cell.z, cell.x}].plan = std::move(cell);
    }

    // Every tick; `view`: the cells in view. An object at a time, the middle of the view first, until `timeIsUp`. `make` gives an
    // object's occupant (one reference), or null.
    template <class Make, class TimeIsUp>
    void Show(sc4::cSC4ModelMaker& maker, int zoom, int rotation, const Cells& view, Make make, TimeIsUp timeIsUp) {
        if (zoom <= kNearestFarZoom) return;
        const Cells &load = maker.LoadRect(), near = Grown(view, kAhead);   // no model is made outside the load rectangle
        const Cells made{std::max(near.x0, load.x0), std::max(near.z0, load.z0), std::min(near.x1, load.x1), std::min(near.z1, load.z1)};
        if (std::exchange(planned_, false) || made.x0 != made_.x0 || made.z0 != made_.z0 || made.x1 != made_.x1 || made.z1 != made_.z1) {
            made_ = made;
            Queue();
        }
        while (!queue_.empty()) {
            Place& place = *queue_.back().second;
            if (!Within(made_, place)) TakeAway(place, &maker);
            else MakeNext(place, maker, zoom, rotation, make);
            if (place.done == 0 || place.done > place.plan.objects.size()) queue_.pop_back();
            if (timeIsUp()) return;
        }
        shown_ = Grown(made_, kBehind);
    }
    // City Detail (the preferences' byte 0xf16, app/NativeCityDetail.cpp) on Low takes all of it away; back on High it is made again.
    bool Allowed(const std::uint8_t* preferences, sc4::cSC4ModelMaker* maker) {
        if (!preferences || preferences[0xf16] != 1) return true;
        Hide(maker);
        return false;
    }
    void Hide(sc4::cSC4ModelMaker* maker) {
        if (made_.x0 == kNone.x0) return;   // nothing was made
        for (auto& [at, place] : places) TakeAway(place, maker);
        queue_.clear();
        made_ = shown_ = kNone;
    }
    // Taken away at once, not in the tick: a save's region picture turns the view to the farthest zoom and draws with no tick between.
    void Heard(std::uint32_t message, sc4::cSC4ModelMaker* maker) {
        if (message == sc4::kMsgCameraZoomRotationChanged || message == sc4::kMessagePropViewFilterChanged) Hide(maker);
    }
    void Clear(sc4::cSC4ModelMaker* maker) {
        Hide(maker);
        places.clear();
    }
    struct Counts { std::size_t occupants = 0, lawns = 0, models = 0; };
    Counts Count() const {
        Counts out;
        for (const auto& [at, place] : places) {
            out.occupants += place.occupants.size();
            if (place.lawn) ++out.lawns, ++out.models;
            for (sc4::cISC4Occupant* occupant : place.occupants) out.models += Models(occupant).size();
        }
        return out;
    }

private:
    static constexpr Cells kNone{INT_MAX, INT_MAX, INT_MIN, INT_MIN};
    static Cells Grown(const Cells& cells, int by) { return {cells.x0 - by, cells.z0 - by, cells.x1 + by, cells.z1 + by}; }
    static bool Within(const Cells& cells, const Place& place) {
        return place.plan.x >= cells.x0 && place.plan.x <= cells.x1 && place.plan.z >= cells.z0 && place.plan.z <= cells.z1;
    }
    void Queue() {   // the last is the first to be done
        queue_.clear();
        const Cells kept = Grown(made_, kBehind);
        shown_ = {std::min(shown_.x0, made_.x0), std::min(shown_.z0, made_.z0), std::max(shown_.x1, made_.x1), std::max(shown_.z1, made_.z1)};
        for (int z = shown_.z0; z <= shown_.z1; ++z)
            for (auto at = places.lower_bound({z, shown_.x0}); at != places.end() && at->first <= std::pair(z, shown_.x1); ++at) {
                Place& place = at->second;
                if (!Within(made_, place)) {
                    if (place.done != 0 && !Within(kept, place)) queue_.emplace_back(INT_MAX, &place);
                } else if (place.done <= place.plan.objects.size()) {
                    queue_.emplace_back(std::abs(2 * place.plan.x - made_.x0 - made_.x1) + std::abs(2 * place.plan.z - made_.z0 - made_.z1), &place);
                }
            }
        std::stable_sort(queue_.begin(), queue_.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    }
    template <class Make>
    static void MakeNext(Place& place, sc4::cSC4ModelMaker& maker, int zoom, int rotation, Make& make) {
        const std::size_t step = place.done++;
        if (step == 0) return MakeLawn(place);
        sc4::cISC4Occupant* occupant = make(place.plan.objects[step - 1], place.plan.x, place.plan.z);
        if (!occupant) return;
        // An animated one (its exemplar's model classes by state, sc4/AnimationCoordinator.cpp) stays out: the coordinator would keep a reference.
        const sc4::cISCPropertyHolder* exemplar = occupant->AsPropertyHolder();
        if (!exemplar || !exemplar->HasProperty(0xea123cef)) {
            maker.LoadOccupantModelsForZoomAndRotation(occupant, zoom, rotation);
            for (s3d::cIS3DModelInstance* model : Models(occupant)) model->SetProperties(model->GetProperties() | s3d::kModelNotPicked);
            place.occupants.emplace_back(occupant);
        }
        occupant->Release();
    }
    static void MakeLawn(Place& place) {   // follows zoom and rotation itself
        if (!place.plan.lawn) return;
        sc4::LotBaseTextureSpecification look;
        look.textureId = place.plan.lawn;
        look.cellX = static_cast<std::uint16_t>(place.plan.x), look.cellZ = static_cast<std::uint16_t>(place.plan.z);
        look.red = look.green = look.blue = 0xff;
        look.alpha = place.plan.alpha;
        look.combineMode = 0xff;   // as the lot developer lays a lot's textures
        look.frame = 0;
        auto* model = new sc4::cSC4CellTextureModel();
        model->AddRef();
        model->Init(look);
        place.lawn = new sc4::cSC43DPlaceableObject();
        place.lawn->AddModel(model->ModelInstance());
        place.lawn->SetVisibility(true);
        model->Release();
    }
    static void TakeAway(Place& place, sc4::cSC4ModelMaker* maker) {
        for (sc4::cISC4Occupant* occupant : place.occupants)
            if (maker) maker->RemoveModels(occupant, occupant->GetType());
        place.occupants.clear();
        if (place.lawn) place.lawn->RemoveAll();
        place.lawn = nullptr;
        place.done = 0;
    }
    static std::vector<s3d::cIS3DModelInstance*> Models(sc4::cISC4Occupant* occupant) {
        sc4::cISC43DPlaceableObject* object = occupant->GetPlaceableObject();
        std::vector<s3d::cIS3DModelInstance*> out(object ? std::size_t(object->GetModelCount()) : 0);
        std::uint32_t count = std::uint32_t(out.size());
        if (count) object->GetModels(reinterpret_cast<sc4::cIS3DModelInstance**>(out.data()), count);
        return out;
    }

    Cells made_ = kNone;                              // the cells to be filled
    Cells shown_ = kNone;                             // nothing is shown outside of them
    std::vector<std::pair<int, Place*>> queue_;   // the places with something to do, the farthest from the view's middle first
    bool planned_ = false;                            // since the queue was made
};

// Keeps the plan as a whole new one of the city would be. Its messages only mark blocks of cells; a tick reads those again, and the rule
// (Filling) does again what a changed cell can reach. So many changes in one place, or in one tick, are one piece of work.
class LotFillFollower {
public:
    static constexpr int kBlock = 4;   // city cells: a cell of the occupant manager (64 m)
    static constexpr std::uint32_t kZonesChanged = 0x07699455, kHeightsChanged = 0x278e6003, kWaterChanged = 0x678e6e3a, kSeaLevelChanged = 0x89171496;
    static constexpr std::uint32_t kMessages[] = {sc4::kMessageOccupantInserted, sc4::kMessageOccupantRemovedFromManager, sc4::kMessageLotStateChanged,
                                                  kZonesChanged, kHeightsChanged, kWaterChanged, kSeaLevelChanged};

    LotFillFollower(int width, int depth)
        : filling_(OpenLand(width, depth)), wide_((width + kBlock - 1) / kBlock), deep_((depth + kBlock - 1) / kBlock), marked_(std::size_t(wide_) * deep_, 0) {
        Mark(0, 0, width - 1, depth - 1);
    }
    const sc4::lotfill::Map& Map() const { return filling_.map; }
    bool Busy() const { return laying_ || !blocks_.empty(); }

    void Hear(const cIGZMessage2Standard& message) {
        switch (message.GetType()) {
            case sc4::kMessageOccupantInserted:
            case sc4::kMessageOccupantRemovedFromManager:
                switch (std::uint32_t(message.GetData3())) {   // those that ReadOccupant knows: cars and the like come and go all the time
                    case sc4::kModelOccupantTypeFlora: case sc4::kModelOccupantTypeLotBaseTexture: case sc4::kModelOccupantTypeBuilding: case sc4::kModelOccupantTypeProp:
                    case sc4::kPowerOccupantPole: case sc4::kPowerOccupantNetwork: case sc4::kPowerOccupantPylon:
                        const auto* occupant = static_cast<const sc4::cISC4Occupant*>(message.GetVoid1());
                        if (std::uint16_t at[4]; occupant && occupant->GetOccupantManagerBBox(at)) {   // the manager's cells, the city's from 0x40 on
                            const auto cell = [&](int i) { return (at[i] - 0x40) * kBlock; };
                            Mark(cell(0), cell(1), cell(2), cell(3));
                        }
                }
                break;
            case sc4::kMessageLotStateChanged: {
                void* lot = nullptr;
                std::int32_t at[4];
                cIGZUnknown* object = const_cast<cIGZMessage2Standard&>(message).GetIGZUnknown();
                if (!object || !object->QueryInterface(sc4::kGZIID_PlainObject, &lot)) break;   // borrowed
                static_cast<sc4::cSC4Lot*>(lot)->GetBoundingRect(at);
                Mark(at[0], at[1], at[2], at[3]);
                break;
            }
            case kZonesChanged: {   // painted or taken away
                const auto& at = static_cast<const sc4::SC4CellRegion<int>*>(message.GetVoid2())->bounds;
                Mark(at.x0, at.z0, at.x1, at.z1);
                break;
            }
            case kHeightsChanged:
            case kWaterChanged: {   // corners, as two pairs of 16 bits; erosion sets the water one corner farther out than it tells
                const auto x = std::uint32_t(message.GetData1()), z = std::uint32_t(message.GetData2());
                Mark(int(x >> 16) - 2, int(z >> 16) - 2, int(x & 0xffff) + 1, int(z & 0xffff) + 1);
                break;
            }
            case kSeaLevelChanged: Mark(0, 0, Map().width - 1, Map().depth - 1); break;
        }
    }
    // Every tick. `read`: these cells of the city and their corners, into the map; the cells are open land before. True: all is done.
    template <class Read, class TimeIsUp>
    bool Step(LotFillPieces& pieces, sc4::cSC4ModelMaker* maker, Read read, TimeIsUp timeIsUp) {
        for (sc4::lotfill::Piece piece; !timeIsUp();) {
            if (!laying_ && !blocks_.empty()) {
                ReadBlock(read);
                continue;
            }
            laying_ = filling_.Next(piece);
            if (!laying_ && blocks_.empty()) return true;
            for (sc4::lotfill::FillCell& cell : piece.cells) pieces.Plan(std::move(cell), maker);
        }
        return false;
    }

private:
    static sc4::lotfill::Map OpenLand(int width, int depth) {
        sc4::lotfill::Map map;
        map.width = width, map.depth = depth;
        map.cells.resize(std::size_t(width) * depth);
        map.heights.resize(std::size_t(width + 1) * (depth + 1));
        return map;
    }
    void Mark(int x0, int z0, int x1, int z1) {   // cells
        for (int z = std::max(z0, 0) / kBlock; z <= std::min(z1 / kBlock, deep_ - 1); ++z)
            for (int x = std::max(x0, 0) / kBlock; x <= std::min(x1 / kBlock, wide_ - 1); ++x)
                if (const int block = z * wide_ + x; !std::exchange(marked_[block], 1)) blocks_.push_back(block);
    }
    template <class Read>
    void ReadBlock(Read& read) {
        sc4::lotfill::Map& map = filling_.map;
        const int block = blocks_.back(), x0 = block % wide_ * kBlock, z0 = block / wide_ * kBlock;
        blocks_.pop_back();
        marked_[block] = 0;
        const LotFillCells cells{x0, z0, std::min(x0 + kBlock, map.width) - 1, std::min(z0 + kBlock, map.depth) - 1};
        const auto each = [&](int more, auto&& call) {   // the cells, or with 1 more their corners
            int i = 0;
            for (int z = cells.z0; z <= cells.z1 + more; ++z)
                for (int x = cells.x0; x <= cells.x1 + more; ++x) call(x, z, std::size_t(z) * (map.width + more) + x, i++);
        };
        sc4::lotfill::Cell before[kBlock * kBlock];
        float heights[(kBlock + 1) * (kBlock + 1)];
        const float sea = map.seaLevel;
        each(0, [&](int, int, std::size_t at, int i) { before[i] = std::exchange(map.cells[at], {}); });
        each(1, [&](int, int, std::size_t at, int i) { heights[i] = map.heights[at]; });
        read(map, cells);
        each(0, [&](int x, int z, std::size_t at, int i) {
            if (map.cells[at].ground != sc4::lotfill::Ground::Open) map.cells[at].planted = false;   // nobody asks
            if (map.cells[at] != before[i]) filling_.Changed(x, z, x, z);
        });
        each(1, [&](int x, int z, std::size_t at, int i) {
            if (map.heights[at] != heights[i]) filling_.Changed(x - 1, z - 1, x, z);
        });
        if (map.seaLevel != sea) filling_.Changed(0, 0, map.width - 1, map.depth - 1);   // its beaches
    }

    sc4::lotfill::Filling filling_;
    int wide_, deep_;            // blocks
    std::vector<char> marked_;   // blocks
    std::vector<int> blocks_;    // to be read
    bool laying_ = false;        // the rule is at work: the map stays as it is
};

void OpenLotFill();   // with the mod on, when a city is up: fills it until it closes
// Script word `lotfill [on|off|dump FILE]`: shows the pieces or takes them away (as a zoom does), or writes the plan, a line for each cell with
// something in it; and prints what there is.
void LotFillCommand(const std::string& word, const std::string& file);

}  // namespace native
