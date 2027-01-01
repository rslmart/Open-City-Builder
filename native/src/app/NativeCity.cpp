#include "rz/LanguageManager.h"
#include "platform/CrashLog.h"
#include "gz/RZServices.h"
#include "sc4/SC4UI.h"
#include "sc4/Region.h"
#include "sc4/RegionalCity.h"
#include "sc4/SC4Utilities.h"
#include <filesystem>
// Loading a city file in the native application (see NativeCity.h). The factory and city host are the ones the city probe
// (src/tools/city_probe.cpp) proved against the retail files.
#include "app/NativeCheats.h"
#include "gz/CheatCodeManager.h"
#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "rz/cRZCmdLine.h"
#include "app/NativeMiniMap.h"
#include "app/NativeSimHosts.h"
#include "app/NativeCitySystems.h"
#include "app/NativeRuntimeWire.h"
#include "app/NativeCity.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/ResidentialSimulator.h"
#include "sc4/Simulator.h"
#include "app/NativeBuildingDevelopment.h"
#include "app/NativeTutorial.h"
#include "sc4/Exemplar.h"
#include "sc4/Submenus.h"
#include "app/NativeLotConstruction.h"
#include "app/NativeProps.h"
#include "app/NativeCityView.h"
#include "app/NativeBoot.h"
#include "app/NativeBudgetUi.h"
#include "app/NativeFlora.h"
#include "app/NativeLotSerial.h"
#include "app/NativeModelMaker.h"
#include "sc4/ModelMaker.h"
#include "sc4/Render3D.h"
#include "app/NativeUi.h"
#include "app/NativeBuildingDevelopment.h"
#include "app/NativeGrowthDevelopers.h"
#include "app/NativeRegionThumbnail.h"

#include <cmath>
#include <cstdio>
#include "app/NativeAutoSave.h"
#include <cstdlib>
#include <set>

#include "gz/GZCOM.h"
#include "sc4/App.h"
#include "sc4/Exemplar.h"
#include "sc4/ServiceLocator.h"
#include "sc4/AutoHelpers.h"
#include "sc4/FloraOccupant.h"
#include "sc4/FloraSimulator.h"
#include "sc4/OccupantManager.h"
#include "sc4/cSTETerrain.h"
#include "sc4/DBSegment.h"
#include "sc4/ISC4City.h"
#include "sc4/SaveGame.h"
#include "sc4/NeighborsSimulator.h"
#include "app/NativeDemolition.h"
#include <list>
#include "sc4/cSC4City.h"
#include "sc4/CitySituationManager.h"
#include "sc4/CommonIIDs.h"
#include "sc4/Simulator.h"
#include "app/NativeCityClasses.h"
#include "rz/cRZFile.h"
#include "rz/cRZMessage2Standard.h"
#include "platform/CityLock.h"

namespace native {
void SetTerrainHostCity(cISC4City* city);   // NativeTerrainHost.cpp
void ForgetTerrainHostCity(cISC4City* city);
void DropTerrainEdgeCheck();
cIGZSerializable* NativeCreateAircraftSerializable(std::uint32_t classId);   // NativeAircraft.cpp
cIGZSerializable* NativeCreateWatercraftSerializable(std::uint32_t classId);   // NativeWatercraft.cpp
static cISC4City* g_hostCity = nullptr;
static std::set<std::uint32_t>* g_missingClasses = nullptr;   // the factory's list of classes it could not make
static sc4::ISerializableFactory* g_serFactory = nullptr;      // the city the host creates (OnCityInitialized binds its services)
namespace {

// The city's host services. The game implements this with the framework, the message server and GZCOM; the probe only
// needs the serial number and the language, and everything optional stays a no-op so the load path itself runs.
sc4::cSTETerrain* CityTerrainComponent() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Terrain) : nullptr;
    void* raw = nullptr;
    if (!object || !object->QueryInterface(0xab953253, &raw) || !raw) return nullptr;
    auto* terrain = static_cast<sc4::cSTETerrain*>(static_cast<cIGZSerializable*>(raw));
    static_cast<cIGZSerializable*>(raw)->Release();   // the city keeps it
    return terrain;
}

// cSC4City::SaveObliterated's flora part: the flora simulator's slot 24 (flora.md 10.3).
void SaveObliteratedFlora(cIGZPersistDBSegment* segment) {
    if (sc4::cSC4FloraSimulator* flora = CityFloraSimulator(); flora && segment) flora->SaveObliterated(segment);
}

// cSC4City::Init subscribes the city to the save-started message 0x26c63343 (with its name/size/established commands); its
// DoMessage then writes the region view thumbnails into the new file (segment = void1, the final path = void3, data4 = the
// alternate flag). The port's city is no message target, so this one stands in for that case.
constexpr std::uint32_t kMessageSaveStarted = 0x26c63343;
class CitySaveTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != sc4::kGZIID_cIGZMessageTarget2 && iid != 1) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        if (!message || message->GetType() != kMessageSaveStarted) return true;
        FinishModelWalks();
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        auto* segment = static_cast<cIGZPersistDBSegment*>(standard->GetVoid1());
        auto* path = static_cast<cIGZString*>(standard->GetVoid3());
        if (std::getenv("SC4_DEBUG")) {
            std::printf("save: thumbnails for %s (city %p)\n", path ? path->ToChar() : "?", static_cast<void*>(HostCity()));
            PrintOccupantCensus(HostCity(), "save: occupants");
        }
        if (sc4::cSC4City* city = HostCity(); city && segment && path)
            city->WriteRegionViewThumbnail(*segment, *path, standard->GetData4() != 0, standard->GetData4() == static_cast<std::uint32_t>(sc4::SavePictures::AllOfFile));
        return true;
    }
} g_citySave;

// The city's cheat listener (Windows cSC4City::Init 0x0045bd20 adds the city itself for every code): a typed rename cheat
// hands its text to cSC4City::DoCheatCode.
class CityCheatTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != sc4::kGZIID_cIGZMessageTarget2 && iid != 1) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        if (!message || message->GetType() != kMessageCheatCodeTyped || !city) return true;
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        auto* text = static_cast<cIGZString*>(standard->GetVoid2());
        const std::uint32_t id = static_cast<std::uint32_t>(standard->GetData1());
        // Windows cSC4City::DoMessage (0x0045c1a0): the typed line split as a command line (cRZCmdLine), its second word
        // the new name; a code typed without one does nothing
        if (id != 0xea73fcc2 && id != 0xea73fcd8) return true;
        const cRZCmdLine line(text ? text->ToChar() : "");
        if (line.argc() <= 1) return true;
        city->DoCheatCode(id, line.argv(1));
        if (std::getenv("SC4_DEBUG")) {
            cRZString name, mayor;
            city->GetCityName(name);
            city->GetMayorName(mayor);
            std::printf("city cheat %08x \"%s\": city \"%s\" mayor \"%s\"\n", id, line.argv(1), name.ToChar(), mayor.ToChar());
        }
        return true;
    }
    sc4::cSC4City* city = nullptr;
};
CityCheatTarget g_cityCheats;

// The city's scripted commands (Windows cSC4City::Init 0x0045bd20 / DoMessage 0x0045c1a0): the city listens on message
// server 2 for the seven ids and registers their names; a command message carries the input set in data 1, the output in
// data 2.
struct CityCommandName {
    std::uint32_t id;
    const char* name;
};
constexpr CityCommandName kCityCommands[] = {
    {0xcbac4b3f, "GetCityName"}, {0x6bac4b40, "SetCityName"}, {0xebac4b41, "GetMayorName"},
    {0xebac4b42, "SetMayorName"}, {0xabac4a22, "GetCitySize"}, {0x8bb5eae9, "GetCityEstablished"},
    {0xabb5eaeb, "SetCityEstablished"},
};
class CityCommandTarget final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != sc4::kGZIID_cIGZMessageTarget2 && iid != 1) return false;
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 1; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        if (!message || !city) return true;
        auto* standard = static_cast<cIGZMessage2Standard*>(message);
        auto* in = static_cast<cIGZCommandParameterSet*>(standard->GetVoid1());
        auto* out = static_cast<cIGZCommandParameterSet*>(standard->GetVoid2());
        if (!in || !out) return true;
        return city->DoCommand(message->GetType(), in, out);
    }
    sc4::cSC4City* city = nullptr;
};
CityCommandTarget g_cityCommands;

struct CityHost final : sc4::ICityHost {
    std::uint32_t CreateCitySerialNumber() override { return sc4::SC4CreateCitySerialNumber(); }
    // The cheat code manager's block of the city file (cSC4City::Write / Read: GetCheatCodeSaveData, its size first, and
    // SetCheatCodeSaveData 0x009214db).
    void SaveCheatCodeState(std::vector<char>& out) override {
        out.clear();
        cGZCheatCodeManager* cheats = native::GameCheatCodeManager();
        std::uint32_t size = 0;
        if (cheats) cheats->ClearCheatCodeHistory();   // the codes typed are not kept in the city (Windows 0x0045ca27)
        if (!cheats || !cheats->GetCheatCodeSaveData(nullptr, size) || size == 0) return;
        out.resize(size);
        cheats->GetCheatCodeSaveData(out.data(), size);
    }
    void LoadCheatCodeState(const void* data, std::uint32_t size) override {
        if (cGZCheatCodeManager* cheats = native::GameCheatCodeManager())
            cheats->SetCheatCodeSaveData(static_cast<const char*>(data), size);
    }
    // cSC4City::Read (Windows 0x0045cb10): the name and mayor string records (group 0x6aaee931 / 0x6aaee932) of the UI
    // language, RZ::LM() vslot 0x1c, whose SetCityName posts the name message the toolbar caption follows; and an
    // unestablished city's default name, SC4LoadString(0x6a231eaa, 0xaa738c4e)
    int GetUILanguage() override { cIGZLanguageManager* lm = RZ::LM(); return lm ? static_cast<int>(lm->GetCurrentLanguage()) : 1; }
    bool ReadStringRecord(cIGZPersistDBSegment* segment, std::uint32_t group, int language, cIGZString& out) override {
        return segment && sc4::SC4ReadStringRecord(segment, group, static_cast<std::uint32_t>(language), out);
    }
    void LoadDefaultCityName(cIGZString& name) override { native::LoadLocalizedString(0x6a231eaa, 0xaa738c4e, name); }
    // RZ::LM() GetCurrentLanguage / GetCurrentCountry: the language and country a new city records as its original ones
    void GetCurrentLanguageAndCountry(int& language, int& country) override {
        cIGZLanguageManager* lm = RZ::LM();
        language = lm ? static_cast<int>(lm->GetCurrentLanguage()) : 1;
        country = lm ? static_cast<int>(lm->GetCurrentCountry()) : 0x36;
    }
    // A component the city file did not carry: the class's GZCOM creator, asked for the interface the city keeps it as
    // (cSC4City::CreateCityComponents -> GZCOM()->CreateInstance(classId, iid)).
    cIGZUnknown* CreateComponent(std::uint32_t classId, std::uint32_t iid) override;
    // cSC4City::WriteRegionViewThumbnail: the pictures copied from the city's previous file, else rendered from the region view's
    // angle (SC4WriteCityRegionViewThumbnail), else the stock picture (SC4WriteDefaultCityRegionViewThumbnail)
    // (port: the simulation thread draws nothing; a save that it writes has the pictures of the city's file, else the stock picture)
    bool WriteRegionViewThumbnail(cIGZPersistDBSegment& segment) override { return !platform::OnSimThread() && native::WriteCityRegionViewThumbnail(segment); }
    void ListenToCheats(sc4::cSC4City* city) override {
        g_cityCheats.city = city;
        AddGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_cityCheats), 0);
        RegisterGameCheat(0xea73fcc2, "WhereRUFrom");
        RegisterGameCheat(0xea73fcd8, "HelloMyNameIs");
    }
    void StopListeningToCheats(sc4::cSC4City* city) override {
        if (g_cityCheats.city != city) return;
        RemoveGameCheatListener(static_cast<cIGZMessageTarget2*>(&g_cityCheats), 0);
        g_cityCheats.city = nullptr;
        UnregisterGameCheat(0xea73fcc2);
        UnregisterGameCheat(0xea73fcd8);
    }
    void RegisterCityCommands(sc4::cSC4City* city) override {
        g_cityCommands.city = city;
        if (SL::spMS2) {
            // First the save-started message (0x0045bd3f). The view's model maker subscribed to it before the city's Init, so at a
            // save it hears the message first and the pictures are drawn with the whole city's far-zoom models.
            SL::spMS2->AddNotification(&g_citySave, kMessageSaveStarted);
            for (const CityCommandName& command : kCityCommands) SL::spMS2->AddNotification(&g_cityCommands, command.id);
        }
        if (auto* server = static_cast<cIGZCommandServer*>(SL::spCommandServer))
            for (const CityCommandName& command : kCityCommands) server->RegisterCommand(command.id, command.name, nullptr);
    }
    void UnregisterCityCommands(sc4::cSC4City* city) override {
        if (g_cityCommands.city != city) return;
        if (SL::spMS2) {
            SL::spMS2->RemoveNotification(&g_citySave, kMessageSaveStarted);   // cSC4City::Shutdown 0x0045b96d
            for (const CityCommandName& command : kCityCommands) SL::spMS2->RemoveNotification(&g_cityCommands, command.id);
        }
        if (auto* server = static_cast<cIGZCommandServer*>(SL::spCommandServer))
            for (const CityCommandName& command : kCityCommands) server->UnregisterCommand(command.id);
        g_cityCommands.city = nullptr;
    }
    void WriteDefaultRegionViewThumbnail(cIGZPersistDBSegment& segment) override { native::WriteDefaultCityRegionViewThumbnail(segment); }
    cIGZPersistDBSegment* OpenSaveGame(const cIGZString& path) override { return sc4::SC4OpenSaveGame(path, false, true); }
    void CloseSaveGame(cIGZPersistDBSegment* segment) override { sc4::SC4CloseSaveGame(segment); }
    void PumpMessageServer2() override { if (cSC4App* app = BootApplication()) app->RunMessageServer2Pump(100, 500, 5000); }
    // cSC4City::SaveObliterated: the terrain (cSTETerrain::SaveObliterated) and then the flora simulator's slot 24 (flora.md
    // 10.3, save 0x006B2760)
    void SaveObliterated(cIGZPersistDBSegment* segment) override {
        if (sc4::cSTETerrain* terrain = CityTerrainComponent()) terrain->SaveObliterated(segment);
        SaveObliteratedFlora(segment);
    }
    bool FileExists(const cIGZString& path) override { return cRZFile::FileExists(path); }
    void PostMessage(cIGZMessage2* message) override { if (SL::spMS2) SL::spMS2->MessagePost(message, false); }   // SL::spMS2 slot 0x20
    void SendMessage(cIGZMessage2* message) override { if (SL::spMS2) SL::spMS2->MessageSend(message); }          // slot 0x18
    // slot 0x18 / 0x20 of each component (NativeCityComponents.cpp)
    void InitComponent(sc4::CityComponent component, cIGZUnknown* object) override { RunCityComponentLifecycle(component, object, true); }
    void ShutdownComponent(sc4::CityComponent component, cIGZUnknown* object) override { RunCityComponentLifecycle(component, object, false); }
    // A destroyed city is no longer the host's (a load that failed releases its half-read city; later teardown asks HostCity()).
    // cSC4City::CreateCityComponents (i386 0x0048a8.., after the occupant manager's CreateInstance): a newly made occupant
    // manager learns the city's size (vslot 0x14 SetCitySize(sizeX, sizeZ)); a loaded one read its own. Without it its cell
    // queries cover no cells (the model maker finds no occupants in a city built from nothing).
    void OnComponentCreated(sc4::CityComponent component, cIGZUnknown* object, float sizeX, float sizeZ) override {
        if (component != sc4::CityComponent::OccupantManager || !object) return;
        void* raw = nullptr;
        if (!object->QueryInterface(sc4::kGZIID_cISC4OccupantManager, &raw) || !raw) return;
        auto* manager = static_cast<sc4::cISC4OccupantManager*>(raw);
        manager->SetCitySize(sizeX, sizeZ);
        manager->Release();
    }
    // cSC4City::Shutdown begins with SL::OnCityShutdown (i386 0x0048a4ac: the city's services leave the locator) and the
    // destructor ends with SL::OnCityDestroy (SL::spCity goes).
    void OnCityShuttingDown() override { SL::OnCityShutdown(); }
    void OnCityComponentsShutDown() override {   // the host's objects of the closed city go with it
        ForgetLotSerializables();            // the lots' save adapters
        TractDevelopmentCityClosed();        // the growth developers' views
    }
    void OnCityDestroyed(cISC4City* city) override {
        SL::OnCityDestroy(city);
        if (g_hostCity == city) g_hostCity = nullptr;
        ForgetTerrainHostCity(city);
    }
    // cSC4City::Init has created and initialised the components: the locator's OnCityCreate / OnCityInit.
    void OnCityInitialized() override {
        BindCityServices(g_hostCity);
        ReportCityWiring();
        NativeChooseCityCapacities();
    }
    // SetEstablished: the simulator's SetCityEstablished (vslot 0x108) switches the agents of an established city on.
    void OnEstablishedChanged(bool established) override {
        if (sc4::cSC4Simulator* simulator = HostSimulator()) simulator->SetCityEstablished(established);
    }
    // cSC4City::Init (Windows 0x0045bd20), once the simulator (+0x158) and the history warehouse are up: +0x48 takes the
    // simulator's vslot 0x1c (its date, +0xe8) -> cIGZDate vslot 0x68 DayNumber.
    std::uint32_t GetSimulatorDate() override {
        sc4::cSC4Simulator* simulator = HostSimulator();
        return simulator ? simulator->GetSimDateNumber() : 0;
    }
    // cSC4City::Init: a city that was not read from a file clears the cheat code history (cheat manager vslot 0x28,
    // 0x00921310: erases the history vector at +0x40).
    void OnCityNotLoaded() override {
        if (cGZCheatCodeManager* cheats = native::GameCheatCodeManager()) cheats->ClearCheatCodeHistory();
    }
    // cSC4City::Init: SL::spSC4 vslot 0x9c GetNewCitySpecification(), +0x204 = the obliterated city's segment: a city made in
    // place of an obliterated one starts established.
    bool ShouldEstablishNewCity() override {
        cSC4App* app = BootApplication();
        return app && app->ObliterationSegment() != nullptr;
    }

private:
    static sc4::cSC4Simulator* HostSimulator() {
        sc4::cSC4City* city = HostCity();
        cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::Simulator) : nullptr;
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        sc4::cSC4Simulator* simulator = serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4Simulator
                                            ? static_cast<sc4::cSC4Simulator*>(serializable) : nullptr;
        serializable->Release();   // the city keeps its own reference
        return simulator;
    }
};

// Every serialized object of a city file is created from its class id, as the game's serializer does through GZCOM
// (cSC4COMSerializer::OnGetGZSerializable -> GZCOM()->CreateInstance(classId, cIGZSerializable)). The probe goes
// through the generated GZCOM creator table (gz/GZCOM.h); classes whose creator is not linked or not recovered come
// back null and are listed, so the output names the next class LoadCity needs.
struct Factory final : sc4::ISerializableFactory {
    cIGZSerializable* CreateSerializable(std::uint32_t classId) override {
        if (classId == 0x8990c372) {                        // cSC4City: the probe's own host
            auto* city = new sc4::cSC4City(&host);
            city->AddRef();
            g_hostCity = city;
            SetTerrainHostCity(city);
            return city;
        }
        // Classes the decompilation kept as plain C++ (no cIGZUnknown base) have a GZCOM creator that returns a raw
        // object, which is not a COM pointer; the game's own creators (app/NativeCityClasses*.cpp) take priority.
        if (cIGZSerializable* object = CreateCityClass(classId)) return object;
        if (cIGZSerializable* aircraft = NativeCreateAircraftSerializable(classId)) return aircraft;   // the aircraft manager and its classes
        if (cIGZSerializable* boats = NativeCreateWatercraftSerializable(classId)) return boats;      // the watercraft manager and the boat
        const gzcom::ClassFactoryInfo* info = gzcom::FindClassFactory(classId);
        void* object = info && info->create ? info->create() : nullptr;
        cIGZSerializable* serializable = nullptr;
        if (object) {
            auto* unknown = static_cast<cIGZUnknown*>(object);   // the creators hand out the primary (cIGZUnknown) pointer
            unknown->AddRef();
            if (!unknown->QueryInterface(sc4::kGZIID_cIGZSerializable, reinterpret_cast<void**>(&serializable))) serializable = nullptr;
            unknown->Release();
        }
        if (!serializable && missing.insert(classId).second)
            std::printf("  class %08x %s: %s\n", classId, info ? info->className : "(not in the GZCOM table)",
                        !info ? "unknown id" : object ? "no cIGZSerializable" : "creator returns null");
        return serializable;
    }
    CityHost host;
    std::set<std::uint32_t> missing;
};

cIGZUnknown* CityHost::CreateComponent(std::uint32_t classId, std::uint32_t iid) {
    // The serialization factory knows every class the city can hold, including the wrappers for the classes that are plain C++.
    if (classId == 0 || !g_serFactory) return nullptr;
    cIGZSerializable* serializable = g_serFactory->CreateSerializable(classId);
    cIGZUnknown* result = nullptr;
    if (serializable) {
        void* raw = nullptr;
        if (serializable->QueryInterface(iid, &raw) && raw) {
            result = static_cast<cIGZUnknown*>(raw);   // one reference
        } else {
            // The classes the decompilation kept as plain C++ answer only their serializable view; the loaded components of the city are
            // held the same way (every user asks the component for iid 0xe4fda3d4 and checks the class id).
            serializable->AddRef();
            result = static_cast<cIGZUnknown*>(static_cast<cIGZSerializable*>(serializable));
        }
        serializable->Release();
    }
    if (!result) {   // not a serializable class: the raw GZCOM creator, which hands out the primary cIGZUnknown pointer
        const gzcom::ClassFactoryInfo* info = gzcom::FindClassFactory(classId);
        void* object = info && info->create ? info->create() : nullptr;
        if (object) {
            auto* unknown = static_cast<cIGZUnknown*>(object);
            unknown->AddRef();
            void* raw = nullptr;
            if (unknown->QueryInterface(iid, &raw) && raw) result = static_cast<cIGZUnknown*>(raw);
            unknown->Release();
        }
    }
    // A component the serialization factory could not wrap (its class answers only its own interface, as the original's do) but the raw
    // creator made is not missing.
    if (result && g_missingClasses) g_missingClasses->erase(classId);
    std::printf("city: create component class %08x iid %08x: %s\n", classId, iid, result ? "ok" : "no creator");
    return result;
}

}  // namespace

namespace {
CityScreenCallbacks g_screens;
}

void SetCityScreenCallbacks(CityScreenCallbacks callbacks) { g_screens = std::move(callbacks); }

// Exemplars (type 0x6534284a) and cohorts: the resource manager needs the recovered factories to build them from the packages.
// The game registers them at start-up; the region screen's dialogs read tuning exemplars before any city exists. Once only.
void RegisterExemplarFactories() {
    static bool registered = false;
    if (registered || !SL::spRM) return;
    registered = true;
    static sc4::cSCResExemplarFactory exemplarFactory;
    static sc4::cSCResExemplarCohortFactory cohortFactory;
    exemplarFactory.AddRef();
    cohortFactory.AddRef();
    SL::spRM->RegisterObjectFactory(0x453429b3, sc4::kResourceTypeExemplar, &exemplarFactory);
    SL::spRM->RegisterObjectFactory(0x053429c8, sc4::kResourceTypeCohort, &cohortFactory);
}

CityHost g_cityHostObject;
Factory g_factoryObject;

// The city hooks, the serializer factory and the city's hosts, once, before the first city is loaded or made.
void InstallCityServices(cSC4App& app) {
    static bool installed = false;
    if (installed) return;
    installed = true;
    sc4::SetSerializableFactory(&g_factoryObject);
    g_serFactory = &g_factoryObject;
    g_missingClasses = &g_factoryObject.missing;
    auto& hooks = app.CityHooks();
    hooks.createCity = []() -> cISC4City* { auto* city = new sc4::cSC4City(&g_cityHostObject); city->AddRef(); g_hostCity = city; SetTerrainHostCity(city); return city; };
    hooks.cityLeaves = &DropTerrainEdgeCheck;
    hooks.createCitySegment = []() -> cIGZPersistDBSegment* {
        auto* segment = new sc4::cSC4DBSegment();
        segment->AddRef();
        return segment->AsIGZPersistDBSegment();
    };
    hooks.readLoadSaveVersion = [](cIGZPersistDBSegment* segment) { return sc4::SC4ReadAppLoadSaveVersion(segment); };
    sc4::g_packLargeCities = LoadAutoSaveSettings().smallerSaves;   // from here on Play Options sets it
    hooks.writeLoadSaveVersion = [](cIGZPersistDBSegment* segment) { return sc4::SC4WriteAppLoadSaveVersion(segment); };
    hooks.writeOwnRecords = [](cIGZPersistDBSegment* segment) { return NativeWriteDemandCounted(segment); };
    hooks.readOwnRecords = [](cIGZPersistDBSegment* segment) { NativeReadDemandCounted(segment); };
    hooks.writeRegionalCity = [](cIGZPersistDBSegment* segment, cISC4RegionalCity* city) { return sc4::SC4WriteRegionalCity(segment, city); };
    // SaveCity's last step (i386 SaveCity: SL::spNeighborsSim vslot 0x50 GetAdjacentCities(list, true), then each city's
    // SC4WriteRegionalCity(path, city)): the neighbors' records, with the connection changes queued for them, go into their files.
    hooks.connectedCities = [](std::vector<cISC4RegionalCity*>& out) {
        out.clear();
        sc4::cSC4NeighborsSimulator* neighbors = native::CityNeighborsSimulator();
        if (!neighbors) return;
        std::list<cRZAutoRefCount<cISC4RegionalCity>> cities;
        neighbors->GetAdjacentCities(cities, true);
        for (auto& city : cities) if (city.get()) out.push_back(city.get());   // the region keeps them alive
    };
    hooks.writeRegionalCityFile = [](const cRZString& path, cISC4RegionalCity* city) {
        const bool ok = sc4::SC4WriteRegionalCity(path, city);
        // the city itself is saved: a neighbor's failed write is reported, not answered as a failed save
        if (!ok) std::fprintf(stderr, "save: the record of neighbor city %s could not be written\n", path.ToChar());
        else if (std::getenv("SC4_DEBUG")) std::printf("save: neighbor record %s written\n", path.ToChar());
        return ok;
    };
    hooks.readRegionalCity = [](cIGZPersistDBSegment* segment, cRZAutoRefCount<cISC4RegionalCity>& out) { return sc4::SC4ReadRegionalCity(segment, out); };
    // SC4CreateSavePathForCity (0x1001e98a4 -> 0x1001e9aa9): "City - <name>.sc4", sanitised, resolved in the current region's
    // directory (natively the directory the open city was read from), " (n)" appended while another city's file holds the name.
    hooks.createSavePathForCity = [](const cRZString& cityName, std::uint32_t, cRZString& out) {
        out = cRZString("");
        cRZString current;
        if (g_hostCity) g_hostCity->GetCitySaveFilePath(current);
        const std::string currentPath = current.ToChar();
        const std::size_t slash = currentPath.rfind('/');
        if (slash == std::string::npos) { out = current; return; }   // no directory known: the file it came from
        const std::string directory = currentPath.substr(0, slash + 1);
        // The city's own file already carries its name ("City - <name>.sc4" or "City - <name> (n).sc4"): it is kept.
        // Only a renamed city moves to a new file.
        cRZString ownName;
        sc4::SC4SanitizeFileName(cRZString((std::string("City - ") + cityName.ToChar()).c_str()), ownName);
        const std::string stem = ownName.ToChar(), file = currentPath.substr(slash + 1);
        if (file.size() > stem.size() + 4 && file.compare(0, stem.size(), stem) == 0 && file.compare(file.size() - 4, 4, ".sc4") == 0) {
            const std::string rest = file.substr(stem.size(), file.size() - 4 - stem.size());
            const bool numbered = rest.size() > 3 && rest.compare(0, 2, " (") == 0 && rest.back() == ')' &&
                                  rest.find_first_not_of("0123456789", 2) == rest.size() - 1;
            if (rest.empty() || numbered) { out = current; return; }
        }
        for (unsigned copy = 1;; ++copy) {
            std::string name = std::string("City - ") + cityName.ToChar();
            if (copy > 1) name += " (" + std::to_string(copy) + ")";
            name += ".sc4";
            cRZString sanitized;
            sc4::SC4SanitizeFileName(cRZString(name.c_str()), sanitized);
            const std::string candidate = directory + sanitized.ToChar();
            std::error_code error;   // no exception out of a save
            const bool taken = candidate != currentPath && std::filesystem::exists(candidate, error);
            if (error) { out = current; return; }   // not known whether another city has that name: it stays in its own file
            if (!taken) { out = cRZString(candidate.c_str()); return; }
        }
    };
    // cSC4App's load and save messages (load failed, save failed, saving disabled, city saved): the original shows each in
    // nSC4UI::GenericNotificationDialog (RequestLoadCity 0x00456910, RequestSaveCity 0x00455ae0)
    hooks.notify = [](const std::string& title, const std::string& text) {
        std::printf("notify: %s - %s\n", title.c_str(), text.c_str());
        nSC4UI::GenericNotificationDialog(cRZString(title.c_str()), cRZString(text.c_str()));
    };
    hooks.loadText = [](std::uint32_t group, std::uint32_t instance) {
        cRZString text;
        return LoadLocalizedString(group, instance, text) ? std::string(text.ToChar()) : std::string();
    };
    // RequestCloseCity(true) (a city opened while one is open): nSC4UI::GenericConfirmationDialog(title, text, null, null)
    hooks.confirm = [](const std::string& title, const std::string& text) {
        return nSC4UI::GenericConfirmationDialog(cRZString(title.c_str()), cRZString(text.c_str()), nullptr, nullptr);
    };
    hooks.busy = [](bool) {};
    hooks.flushGraphics = [] {};
    hooks.destroyCurrentScreen = [] { if (g_screens.destroyCurrentScreen) g_screens.destroyCurrentScreen(); };
    // Port (built-in mod "simthread"): a tutorial city runs without the thread. Said before the view is made, which asks whether there
    // is one; the loaded city's saved flag is read by now.
    hooks.createCityScreen = [] {
        platform::CityHideWorker(NativeTutorialRunning());
        if (g_screens.createCityScreen) g_screens.createCityScreen();
    };
    hooks.createRegionScreen = [] {
        platform::CityHideWorker(false);
        if (g_screens.createRegionScreen) g_screens.createRegionScreen();
    };
    RegisterExemplarFactories();
    InstallStubHosts();
    InstallAdvisorHosts();              // the advisor system, advisors, advices and the scripts' advice API
    InstallNativeSimHosts();            // every simulator host the GZCOM creators hand out (gzcom::GetSimHosts) and the dispatch host
    InstallLotConstructionHosts();      // the lot developer's terrain host and construction services
    InstallPropHosts();                 // the prop catalogue and the props' occupant manager
    InstallBuildingDevelopmentHost();   // the real hosts replace the generated stubs before the components Init
    InstallGrowthDeveloperHost();
    InstallTractDeveloperHost();
    InstallDemandSimulatorHost();
    InstallLotConfigurationHosts();
    InstallMiniMapHost();               // the corner minimap's terrain, zones, networks and camera
}

bool LoadCityFile(cSC4App& app, const std::string& path, cRZAutoRefCount<cISC4RegionalCity>* holder) {
    const platform::CityExclusive whole("load");   // the simulation thread does not tick until it ends (the round-trip save included)
    InstallCityServices(app);
    ForgetLotSerializables();
    platform::LogStep("city: opening %s", platform::LeafName(path.c_str()));
    const bool loaded = app.LoadCity(cRZString(path.c_str()), holder);
    platform::LogStep("city: %s", loaded ? "opened" : "could not be opened");
    // the weather simulator's catch-up ran on the city's "init done" message (0x26d31ec1) during the load: report it
    if (loaded) WeatherPostCityInit();
    if (loaded) ProtectionPostCityInit();
    if (loaded) ModsPostCityInit();
    // memo.submenus.dll's PostCityInit: the submenu buttons, items and buildings of the Plugins
    if (loaded && sc4::submenus::On()) {
        sc4::submenus::BeginCityInit(NativeTutorialRunning());
        std::vector<std::uint32_t> types;
        NativeAllBuildingTypes(types);
        cIGZPersistResourceManager* manager = SL::RM();
        for (std::uint32_t type : types) {
            cGZPersistResourceKey key{};
            sc4::cISCResExemplar* exemplar = nullptr;
            if (!manager || !NativeBuildingKeyFromType(type, key) ||
                !manager->GetResource(key, sc4::kGZIID_cISCResExemplar, reinterpret_cast<void**>(&exemplar), 0, nullptr) || !exemplar)
                continue;
            sc4::submenus::NoteBuilding(exemplar->AsISCPropertyHolder());
            exemplar->Release();
        }
        sc4::submenus::FinishCityInit();
    }
    // SC4_ROUNDTRIP=1 (dev switch, sandboxed tests only): the first city opened is saved over its own file at once and the
    // saved file is opened again, so one headless run shows whether every class reads back what it wrote.
    static bool roundTripDone = false;
    if (loaded && !roundTripDone && std::getenv("SC4_ROUNDTRIP")) {
        roundTripDone = true;
        const bool saved = app.SaveCity(false);
        cRZString savedPath;
        if (sc4::cSC4City* city = HostCity()) city->GetCitySaveFilePath(savedPath);
        std::printf("roundtrip: save %s -> %s\n", saved ? "ok" : "FAILED", savedPath.ToChar());
        std::fflush(stdout);
        if (saved) {
            // The region step between two cities: the old city closes and its queued messages (the occupant removals of the
            // teardown) drain before the next city subscribes, as the region screen's frames drain them in play.
            // CloseCity re-reads the closed city's region record (cSC4App::CloseCity, Windows 0x00455330), which replaces its
            // region holder, so the reload takes the holder at the city's cell again, as the region screen does.
            int cellX = 0, cellZ = 0;
            const bool hadCity = holder && holder->get();
            if (hadCity) static_cast<cSC4RegionalCity*>(holder->get())->GetPosition(cellX, cellZ);
            app.CloseCity();
            if (SL::spMS2)
                for (int i = 0; i < 16 && SL::spMS2->GetMessageQueueSize() != 0; ++i) SL::spMS2->OnTick(0);
            if (hadCity) holder = app.GetRegion() ? app.GetRegion()->GetCity(cellX, cellZ) : nullptr;
            const bool reloaded = LoadCityFile(app, savedPath.ToChar(), holder);
            std::printf("roundtrip: reload %s\n", reloaded ? "ok" : "FAILED");
            return reloaded;
        }
    }
    std::printf("city: %s %s (%zu classes missing)\n", path.c_str(), loaded ? "loaded" : "FAILED", g_factoryObject.missing.size());
    return loaded;
}

// The city being loaded or played (the one cSC4City::Init runs on, before the application publishes it).
// cSC4WinRegionScreen::MakeWholeRegion's per-city step (i386 0x001a4467..0x001a4592): the picture goes into the new city
// specification, the app makes the city for the regional city (RequestNewCity, vslot 0x18), the picture is let go, the city is
// saved to its own file (GetCity vslot 0x94 -> GetCitySaveFilePath, SaveCity vslot 0x40) and closed (CloseCity vslot 0x38).
bool NewRegionCityFromHeightField(cSC4App& app, cRZAutoRefCount<cISC4RegionalCity>* holder, cIGZBuffer* heights) {
    const platform::CityExclusive whole("load");
    InstallCityServices(app);
    ForgetLotSerializables();
    app.SetNewCityHeightImage(heights);
    const bool made = app.RequestNewCity(holder);
    app.SetNewCityHeightImage(nullptr);
    bool saved = false;
    if (cISC4City* city = app.GetCity()) {
        cRZString path;
        city->GetCitySaveFilePath(path);
        saved = app.SaveCity(path, false);
        app.CloseCity();
        if (std::getenv("SC4_DEBUG")) std::printf("region: whole region city %s made %d saved %d\n", path.ToChar(), made ? 1 : 0, saved ? 1 : 0);
    }
    return made && saved;
}

bool NewRegionCity(cSC4App& app, cRZAutoRefCount<cISC4RegionalCity>* holder) {
    InstallCityServices(app);
    ForgetLotSerializables();
    app.SetNewCityHeightImage(nullptr);
    const bool made = app.RequestNewCity(holder);
    platform::LogStep("city: new city on a tile without a file %s", made ? "made" : "FAILED");
    return made;
}

sc4::cSC4City* HostCity() { return static_cast<sc4::cSC4City*>(g_hostCity); }   // the game's only cISC4City class; asked very often
sc4::cSC4CitySituationManager* HostCitySituations() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::CitySituationManager) : nullptr;
    if (!object) return nullptr;
    if (auto* manager = dynamic_cast<sc4::cSC4CitySituationManager*>(object)) return manager;
    void* raw = nullptr;
    if (!object->QueryInterface(sc4::kGZIID_PlainObject, &raw) || !raw) return nullptr;
    return static_cast<sc4::cSC4CitySituationManager*>(raw);
}

// A new object of a city class (the serializer's factory: GZCOM creators plus the wrappers of the plain classes); one reference.
cIGZSerializable* NativeCreateSerializable(std::uint32_t classId) { return g_serFactory && classId ? g_serFactory->CreateSerializable(classId) : nullptr; }

// The scenario verb citystate: the city's date, funds and residential population on one line (the autosave kits compare a
// reloaded city with the moment it was saved).
void CityStateReport(const std::string& tag) {
    sc4::cSC4Simulator* simulator = CitySimulatorObject();
    sc4::cSC4City* city = HostCity();
    if (!simulator || !city) { std::printf("citystate %s: no city\n", tag.c_str()); return; }
    const auto component = [&](sc4::CityComponent which, std::uint32_t clsid) -> cIGZSerializable* {
        cIGZUnknown* object = city->GetComponent(which);
        void* raw = nullptr;
        if (!object || !object->QueryInterface(0xe4fda3d4, &raw) || !raw) return nullptr;
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        cIGZSerializable* out = serializable->GetGZCLSID() == clsid ? serializable : nullptr;
        serializable->Release();
        return out;
    };
    auto* budget = static_cast<sc4::cSC4BudgetSimulator*>(component(sc4::CityComponent::BudgetSimulator, sc4::kGZCLSID_cSC4BudgetSimulator));
    auto* residential = static_cast<sc4::cSC4ResidentialSimulator*>(component(sc4::CityComponent::ResidentialSimulator, sc4::kGZCLSID_cSC4ResidentialSimulator));
    int year = 0, month = 0, day = 0, dayOfYear = 0, weekDay = 0;
    simulator->GetSimDate(&year, &month, &day, &dayOfYear, &weekDay);
    std::printf("citystate %s: date %04d-%02d-%02d day %u funds %lld population %d\n", tag.c_str(), year, month, day,
                simulator->GetSimDateNumber(), budget ? static_cast<long long>(budget->GetTotalFunds()) : -1LL,
                residential ? residential->GetPopulation() : -1);
}

// The bench verb funding: every department of the budget simulator with its funding percentage, its maximum and its locally
// funded buildings' range; with setMaximum each department goes to its maximum through cSC4DepartmentBudget::FundAtMaximum
// (the slider's SetFundingPercentage, then any building below it raised; buildings placed later take the department's).
static sc4::cSC4BudgetSimulator* HostBudget() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::BudgetSimulator) : nullptr;
    void* raw = nullptr;
    sc4::cSC4BudgetSimulator* budget = nullptr;
    if (object && object->QueryInterface(0xe4fda3d4, &raw) && raw) {
        auto* serializable = static_cast<cIGZSerializable*>(raw);
        if (serializable->GetGZCLSID() == sc4::kGZCLSID_cSC4BudgetSimulator) budget = static_cast<sc4::cSC4BudgetSimulator*>(serializable);
        serializable->Release();   // the city holds it
    }
    return budget;
}

void FundingReport(bool setMaximum) {
    const char* verb = setMaximum ? "funding max" : "funding report";
    sc4::cSC4BudgetSimulator* budget = HostBudget();
    if (!budget) { std::printf("%s: no budget simulator\n", verb); return; }
    int count = 0, changed = 0, belowMax = 0;
    for (const auto& [id, department] : budget->DepartmentsForTest()) {
        if (!department) continue;
        ++count;
        cRZString name;
        department->GetDepartmentName(name);
        const float before = department->GetFundingPercentage();
        const float maximum = department->GetMaxAllowedFundingPercentage();
        float lowBefore = 0, highBefore = 0;
        department->LocalFundingRange(lowBefore, highBefore);
        const int raised = setMaximum ? department->FundAtMaximum() : 0;
        const float after = department->GetFundingPercentage();
        float low = 0, high = 0;
        const int buildings = department->LocalFundingRange(low, high);
        if (after != before || (buildings && low != lowBefore)) ++changed;
        if (after < maximum - 0.005f || (buildings && low < maximum - 0.005f)) ++belowMax;
        std::printf("%s: department %08x \"%s\" group %x funding %.1f%% -> %.1f%% max %.1f%% buildings %d local %.1f-%.1f%% -> %.1f-%.1f%%"
                    " raised %d%s\n", verb, id, name.ToChar(), department->GetBudgetGroup(), before * 100.0, after * 100.0, maximum * 100.0,
                    buildings, lowBefore * 100.0, highBefore * 100.0, low * 100.0, high * 100.0, raised,
                    department->GetIsFixedFunding() ? " fixed" : "");
    }
    std::printf("%s: %d departments, %d changed, %d below their maximum\n", verb, count, changed, belowMax);
}

// The bench verb taxes: the budget simulator's twelve tax types (index = the budget window's slot and the tax history series
// 0xaabaaa9f + index), each with the rate it stores in percent (9.0 = 9%, as the window's spinner value / 10). family "report"
// only prints; "R" (types 0-2), "C" (3-7), "I" (8-11) or "all" sets the rates, as the budget window's spinner does: SetTaxRate
// and nothing else (no message; the budget simulator's idle tick records the rates into the tax history, whose 90-day maximum
// the demand simulator's monthly modifier reads).
void TaxesCommand(const std::string& family, float rate) {
    static const char* const kNames[12] = {"R$", "R$$", "R$$$", "CS$", "CS$$", "CS$$$", "CO$$", "CO$$$", "I-ag", "I-dirty", "I-mfg", "I-HT"};
    const bool report = family == "report";
    const int first = family == "R" ? 0 : family == "C" ? 3 : family == "I" ? 8 : 0;
    const int last = family == "R" ? 2 : family == "C" ? 7 : family == "I" ? 11 : 11;
    sc4::cSC4BudgetSimulator* budget = HostBudget();
    if (!budget) { std::printf("taxes %s: no budget simulator\n", family.c_str()); return; }
    if (!report && family != "all" && family != "R" && family != "C" && family != "I") {
        std::printf("taxes: usage taxes report | taxes R|C|I|all RATE (percent)\n");
        return;
    }
    for (int type = 0; type < 12; ++type) {
        const float before = budget->GetTaxRate(type);
        const bool set = !report && type >= first && type <= last;
        if (set) budget->SetTaxRate(type, std::nearbyint(rate * 10.0f) / 10.0f);   // tenths, as the window's spinner (value / 10)
        if (set) std::printf("taxes %s: type %d %s %.1f%% -> %.1f%%\n", family.c_str(), type, kNames[type], before, budget->GetTaxRate(type));
        else if (report) {
            const int limit = HighestAcceptedTax(type);
            std::printf("taxes report: type %d %s %.1f%% accepts %.1f%%\n", type, kNames[type], before, limit / 10.0);   // -0.1: no rate
        }
    }
}

}  // namespace native
