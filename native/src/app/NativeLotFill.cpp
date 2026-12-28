#include "app/NativeLotFill.h"

#include <cstdio>
#include <cstdlib>

#include "app/NativeAnimationTicks.h"
#include "app/NativeCity.h"
#include "app/NativeFlora.h"
#include "app/NativeModelMaker.h"
#include "app/NativeMods.h"
#include "gz/cIGZMessage2.h"
#include "sc4/AnimationTickManager.h"
#include "sc4/CameraControl.h"
#include "sc4/CellTextureModel.h"
#include "sc4/CommonIIDs.h"
#include "sc4/FloraOccupant.h"
#include "sc4/FloraSimulator.h"
#include "sc4/PropManager.h"
#include "sc4/ServiceLocator.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {
namespace {

using namespace sc4;

constexpr std::uint32_t kMsgCityInitDone = 0x26d31ec1, kMsgCityShutdown = 0x26d31ec2, kMsgViewFilterChanged = kMessagePropViewFilterChanged;
constexpr std::uint32_t kTickPriority = 0xc0;
constexpr std::uint32_t kHedge = 0x1f0b0000, kTree = 0x16600000, kLawn = 0x252b2000;   // the proof's, from the rule's sets
constexpr int kGrown = 2;   // a new tree is a sapling (0)

template <class T> T* Plain(CityComponent which, std::uint32_t iid) {   // the city keeps it
    cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(which) : nullptr;
    void* raw = nullptr;
    return object && object->QueryInterface(iid, &raw) ? static_cast<T*>(raw) : nullptr;
}
cSTETerrain* Terrain() {
    auto* serializable = Plain<cIGZSerializable>(CityComponent::Terrain, 0xab953253);
    if (serializable) serializable->Release();
    return static_cast<cSTETerrain*>(serializable);
}

// Not platform::MainSide: with the mod "simthread" its messages and its tick come on the simulation thread, with the city, and the
// models it makes in a step's tick are in that step's picture. So it needs no lock.
class LotFillTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        switch (message->GetType()) {
            case kAnimationTickMessage: Show(); break;
            case kMsgCityInitDone: Open(); break;
            case kMsgCityShutdown: Close(); break;   // sent before the city's managers go
            // Taken away at once, not in the tick: a save's region picture turns the view to the farthest zoom and draws with no tick between.
            case kMsgCameraZoomRotationChanged:
            case kMsgViewFilterChanged: pieces_.Hide(CityModelMaker()); break;
        }
        return true;
    }
    void Command(const std::string& word) {
        if (word == "off" || word == "on") off_ = word == "off";
        off_ ? pieces_.Hide(CityModelMaker()) : Show();
        std::printf("lotfill: %s, occupants %zu, lawns %zu, models %zu\n", off_ ? "off" : "on", pieces_.occupants.size(), pieces_.lawns.size(), pieces_.ModelCount());
    }

private:
    void Open() {
        Close();
        const char* proof = std::getenv("SC4_LOTFILL_PROOF");
        int x = 0, z = 0;
        cSC4City* city = HostCity();
        if (!proof || !city || !BuiltinModOn("lotfill") || std::sscanf(proof, "%d,%d", &x, &z) != 2) return;
        if (x < 0 || z < 0 || x >= city->CellCountX() || z >= city->CellCountZ()) { std::printf("lotfill: no cell %d,%d\n", x, z); return; }
        AddProp(kHedge, 16.0f * x + 8, 16.0f * z + 0.5f);
        AddTree(kTree, 16.0f * x + 8, 16.0f * z + 8);
        LotBaseTextureSpecification lawn;
        lawn.textureId = kLawn;
        lawn.cellX = static_cast<std::uint16_t>(x), lawn.cellZ = static_cast<std::uint16_t>(z);
        lawn.red = lawn.green = lawn.blue = 0xff;
        lawn.alpha = 179;           // 70 %
        lawn.combineMode = 0xff;    // as the lot developer lays a lot's textures
        lawn.frame = 0;
        pieces_.lawns.push_back(lawn);
        pieces_.ground = new cSC43DPlaceableObject();
        AnimationTickServerView()->AddNotification(this, kTickPriority);   // the city's own tick manager: gone with it
        ticking_ = true;
        std::printf("lotfill: proof at cell %d,%d, occupants %zu\n", x, z, pieces_.occupants.size());
    }
    void Close() {
        if (ticking_) AnimationTickServerView()->RemoveNotification(this, kTickPriority);
        ticking_ = off_ = false;
        pieces_.Clear(CityModelMaker());
    }
    void Show() {
        cSC4ModelMaker* maker = CityModelMaker();
        IModelMakerHost* host = ModelMakerHost();
        if (off_ || !maker || !host) return;
        pieces_.Show(*maker, host->ViewZoom(), host->ViewRotation(), [](const LotBaseTextureSpecification& lawn) {
            auto* model = new cSC4CellTextureModel();
            model->AddRef();
            model->Init(lawn);
            return model->ModelInstance();
        });
    }
    // The occupants are not told that they are in the city (Init, SetVisibility): both send messages that the simulators hear.
    void Add(cISC4Occupant* occupant, float x, float z) {
        cSTETerrain* terrain = Terrain();
        const float position[3] = {x, terrain ? terrain->GetAltitude(x, z) : 0.0f, z};
        occupant->SetPosition(position);
        occupant->SetFlag(kOccupantFlagVisible);
        pieces_.occupants.emplace_back(occupant);
    }
    void AddProp(std::uint32_t type, float x, float z) {   // CreateProp draws no random number and keeps no list
        auto* props = Plain<cSC4PropManager>(CityComponent::PropManager, kGZIID_PlainObject);
        cSC4PropOccupant* prop = nullptr;
        if (!props || !props->CreateProp(type, prop) || !prop) return;
        Add(prop, x, z);
        prop->Release();
    }
    void AddTree(std::uint32_t type, float x, float z) {   // made here: the flora simulator's call draws the turn from its generator
        cSC4FloraSimulator* flora = CityFloraSimulator();
        cSC4StaticFloraData* data = flora ? flora->GetStaticFloraData(type) : nullptr;
        if (!data) return;
        auto* tree = new cSC4FloraOccupant();
        tree->AddRef();
        tree->SetFloraType(type);
        tree->SetStaticFloraData(data);
        tree->SetState(kGrown);
        Add(tree->AsOccupant(), x, z);
        tree->Release();
    }

    LotFillPieces pieces_;
    bool ticking_ = false, off_ = false;
};
LotFillTarget& Target() {   // kept to the end: the process ends without the city's managers
    static auto* target = new LotFillTarget;
    return *target;
}

}  // namespace

void InstallLotFill() {
    if (!SL::spMS2) return;
    for (std::uint32_t type : {kMsgCityInitDone, kMsgCityShutdown, kMsgCameraZoomRotationChanged, kMsgViewFilterChanged})
        SL::spMS2->AddNotification(&Target(), type);
}

void LotFillCommand(const std::string& word) { Target().Command(word); }

}  // namespace native
