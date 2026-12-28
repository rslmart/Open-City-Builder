// NativeLotFill — the "lotfill" mod's layer in the city view (not game code; the rule itself is sc4/LotFill.h). Its pieces are the
// game's own props, flora and lot textures, kept out of the occupant manager; the model maker makes their models, as for the
// place-lot tool's preview (ShowPreviewOccupant): a save, the simulators and the query know nothing of them.
// When a city opens it is read and filled over the next ticks. What changes in it later is not followed yet (slice S3).
#pragma once
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "rz/cRZAutoRefCount.h"
#include "s3d/ModelInstance.h"
#include "sc4/CameraControl.h"
#include "sc4/CellTextureModel.h"
#include "sc4/LotFill.h"
#include "sc4/ModelMaker.h"
#include "sc4/NetworkOccupant.h"
#include "sc4/NetworkTool.h"
#include "sc4/PlaceableObject.h"
#include "sc4/PropManager.h"
#include "sc4/PropOccupantInterface.h"

namespace native {

// What stands on open land, into the map's cells: by the box, with the inset of the occupant manager's query for city cells. A power pole,
// a wire over a cell and a network's pylon: the cell that `wire` tells (the power simulator's look-up, IPowerHost::WireCell).
template <class Wire>
void ReadOccupant(sc4::lotfill::Map& map, sc4::cISC4Occupant& occupant, Wire wire) {
    using namespace sc4;
    using lotfill::Ground;
    if (int x = 0, z = 0; wire(&occupant, x, z) && x >= 0 && z >= 0 && x < map.width && z < map.depth) map.cells[std::size_t(z) * map.width + x].planted = true;
    float low[3], high[3];
    occupant.GetBoundingBox(low, high);
    Ground ground = Ground::Open;   // a plant or the like: the cell stays open, and empty
    switch (occupant.GetType()) {
        case kModelOccupantTypeFlora:
        case kModelOccupantTypeLotBaseTexture: break;
        case kModelOccupantTypeBuilding: ground = Ground::Taken; break;
        case kModelOccupantTypeProp:
            if (const auto* prop = dynamic_cast<cISC4PropOccupant*>(&occupant); prop && (prop->GetOrientation() & 1)) {   // its box is not turned with it
                const float x = (low[0] + high[0]) / 2, z = (low[2] + high[2]) / 2, w = (high[0] - low[0]) / 2, d = (high[2] - low[2]) / 2;
                low[0] = x - d, high[0] = x + d, low[2] = z - w, high[2] = z + w;
            }
            break;
        case kModelOccupantTypeNetwork: {
            constexpr auto bit = [](eNetworkType type) { return kFlagForNetworkType[type]; };
            const auto* piece = dynamic_cast<cSC4NetworkOccupant*>(&occupant);
            const std::uint32_t types = piece ? piece->GetNetworkFlag() & 0x1fff & ~(bit(kNetworkPipe) | bit(kNetworkSubway)) : 0;
            if (types == 0) return;   // nothing, or only what lies under the ground
            ground = types & (bit(kNetworkRail) | bit(kNetworkHighway) | bit(kNetworkGroundHighway)) ? Ground::Railway : Ground::Network;
            break;
        }
        default: return;
    }
    const auto cell = [](float at) { return static_cast<int>(std::floor(at / 16.0f)); };
    const int x0 = cell(low[0] + 0.1f), z0 = cell(low[2] + 0.1f), x1 = std::max(x0, cell(high[0] - 0.1f)), z1 = std::max(z0, cell(high[2] - 0.1f));
    for (int z = std::max(z0, 0); z <= std::min(z1, map.depth - 1); ++z)
        for (int x = std::max(x0, 0); x <= std::min(x1, map.width - 1); ++x) {
            lotfill::Cell& at = map.cells[std::size_t(z) * map.width + x];
            if (ground == Ground::Open) at.planted = true;
            else if (at.ground == Ground::Open || (ground != Ground::Taken && (at.ground == Ground::Network || at.ground == Ground::Water))) at.ground = ground;
        }
}

// What the layer shows, cell by cell. The models are made for one zoom and rotation, as all models are, and only around the view.
class LotFillPieces {
public:
    using Cells = sc4::SC4RectT<int>;
    static constexpr int kNearestFarZoom = 1;   // at this zoom and farther out nothing is shown, so nothing is in the region's picture
    static constexpr int kAhead = 4, kBehind = 12;   // cells around the view: made this far, and taken away that much farther out

    struct Place {
        sc4::lotfill::FillCell plan;
        std::size_t done = 0;   // of its lawn and then its objects
        cRZAutoRefCount<sc4::cISC43DPlaceableObject> lawn{};
        std::vector<cRZAutoRefCount<sc4::cISC4Occupant>> occupants{};   // visible (flag), in no manager
    };
    std::vector<Place> places;
    std::size_t Waiting() const { return queue_.size(); }

    // Every tick; `view`: the cells in view. An object at a time, the middle of the view first, until `timeIsUp`. `make` gives an
    // object's occupant (one reference), or null.
    template <class Make, class TimeIsUp>
    void Show(sc4::cSC4ModelMaker& maker, int zoom, int rotation, const Cells& view, Make make, TimeIsUp timeIsUp) {
        if (zoom <= kNearestFarZoom) return;
        const Cells &load = maker.LoadRect(), near = Grown(view, kAhead);   // no model is made outside the load rectangle
        const Cells made{std::max(near.x0, load.x0), std::max(near.z0, load.z0), std::min(near.x1, load.x1), std::min(near.z1, load.z1)};
        if (made.x0 != made_.x0 || made.z0 != made_.z0 || made.x1 != made_.x1 || made.z1 != made_.z1) {
            made_ = made;
            Queue();
        }
        while (!queue_.empty()) {
            Place& place = places[queue_.back().second];
            if (!Within(made_, place)) TakeAway(place, &maker);
            else MakeNext(place, maker, zoom, rotation, make);
            if (place.done == 0 || place.done > place.plan.objects.size()) queue_.pop_back();
            if (timeIsUp()) return;
        }
    }
    // City Detail (the preferences' byte 0xf16, app/NativeCityDetail.cpp) on Low takes all of it away; back on High it is made again.
    bool Allowed(const std::uint8_t* preferences, sc4::cSC4ModelMaker* maker) {
        if (!preferences || preferences[0xf16] != 1) return true;
        Hide(maker);
        return false;
    }
    void Hide(sc4::cSC4ModelMaker* maker) {
        if (made_.x0 == kNone.x0) return;   // nothing was made
        for (Place& place : places) TakeAway(place, maker);
        queue_.clear();
        made_ = kNone;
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
        for (const Place& place : places) {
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
        for (std::size_t i = 0; i < places.size(); ++i) {
            const Place& place = places[i];
            if (!Within(made_, place)) {
                if (place.done != 0 && !Within(kept, place)) queue_.emplace_back(INT_MAX, i);
            } else if (place.done <= place.plan.objects.size()) {
                queue_.emplace_back(std::abs(2 * place.plan.x - made_.x0 - made_.x1) + std::abs(2 * place.plan.z - made_.z0 - made_.z1), i);
            }
        }
        std::sort(queue_.rbegin(), queue_.rend());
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
    std::vector<std::pair<int, std::size_t>> queue_;   // the places with something to do, the farthest from the view's middle first
};

void InstallLotFill();   // once the message server exists
// Script word `lotfill [on|off]`: shows the pieces or takes them away (as a zoom does), and prints what there is.
void LotFillCommand(const std::string& word);

}  // namespace native
