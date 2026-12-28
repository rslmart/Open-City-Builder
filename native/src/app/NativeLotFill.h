// NativeLotFill — the "lotfill" mod's layer in the city view (not game code; the rule itself is sc4/LotFill.h). Its pieces are the
// game's own props, flora and lot textures, kept out of the occupant manager; the model maker makes their models, as for the
// place-lot tool's preview (ShowPreviewOccupant): a save, the simulators and the query know nothing of them.
// Proof (slice S2a): the game places nothing yet. With the mod on, SC4_LOTFILL_PROOF="X,Z" (lab) puts a hedge, a grown tree and a
// lawn at 70 % on that cell when a city opens.
#pragma once
#include <string>
#include <vector>

#include "rz/cRZAutoRefCount.h"
#include "s3d/ModelInstance.h"
#include "sc4/LotBaseTextureOccupant.h"
#include "sc4/ModelMaker.h"
#include "sc4/PlaceableObject.h"

namespace native {

// What the layer shows. The models are made for one zoom and rotation, as all models are: Hide when these change, then Show.
class LotFillPieces {
public:
    static constexpr int kNearestFarZoom = 1;   // at this zoom and farther out nothing is shown, so nothing is in the region's picture

    std::vector<cRZAutoRefCount<sc4::cISC4Occupant>> occupants;   // visible (flag), in no manager
    cRZAutoRefCount<sc4::cISC43DPlaceableObject> ground;          // the lawns' models are its own: they follow the zoom themselves
    std::vector<sc4::LotBaseTextureSpecification> lawns;

    // Every tick: an occupant outside the model maker's load rectangle gets its models once it is inside. `makeLawn` gives one reference.
    template <class MakeLawn>
    void Show(sc4::cSC4ModelMaker& maker, int zoom, int rotation, MakeLawn makeLawn) {
        if (zoom <= kNearestFarZoom) return;
        for (sc4::cISC4Occupant* occupant : occupants) {
            sc4::cISC43DPlaceableObject* models = occupant->GetPlaceableObject();
            if (models && models->GetZoomLevelsCreatedFor() != 0) continue;
            maker.LoadOccupantModelsForZoomAndRotation(occupant, zoom, rotation);
            for (sc4::cIS3DModelInstance* model : Models(occupant->GetPlaceableObject())) {
                auto* instance = reinterpret_cast<s3d::cIS3DModelInstance*>(model);
                instance->SetProperties(instance->GetProperties() | s3d::kModelNotPicked);
            }
        }
        if (!ground || ground->GetModelCount() != 0) return;
        for (const sc4::LotBaseTextureSpecification& lawn : lawns) {
            sc4::cIS3DModelInstance* model = makeLawn(lawn);
            ground->AddModel(model);
            reinterpret_cast<s3d::cIS3DModelInstance*>(model)->Release();
        }
        ground->SetVisibility(true);
    }
    void Hide(sc4::cSC4ModelMaker* maker) {
        for (sc4::cISC4Occupant* occupant : occupants)
            if (maker) maker->RemoveModels(occupant, occupant->GetType());
        if (ground) ground->RemoveAll();
    }
    void Clear(sc4::cSC4ModelMaker* maker) {
        Hide(maker);
        occupants.clear();
        lawns.clear();
        ground = nullptr;
    }
    std::size_t ModelCount() const {
        std::size_t count = ground ? std::size_t(ground->GetModelCount()) : 0;
        for (sc4::cISC4Occupant* occupant : occupants) count += Models(occupant->GetPlaceableObject()).size();
        return count;
    }

private:
    static std::vector<sc4::cIS3DModelInstance*> Models(sc4::cISC43DPlaceableObject* object) {
        std::vector<sc4::cIS3DModelInstance*> out(object ? std::size_t(object->GetModelCount()) : 0);
        std::uint32_t count = std::uint32_t(out.size());
        if (count) object->GetModels(out.data(), count);
        return out;
    }
};

void InstallLotFill();   // once the message server exists
// Script word `lotfill [on|off]`: shows the pieces or takes them away (as a zoom does), and prints how many there are.
void LotFillCommand(const std::string& word);

}  // namespace native
