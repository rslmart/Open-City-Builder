// cSC4App: the city life cycle — new / load / close / save requests, quit, the application record of a city file, the
// application's message handlers and the city message helper (0x100011a14..0x100011f14, 0x100044510..0x1000475cc).
//
// Everything the original reaches through unrecovered neighbours (dialogs, the region screens, the regional city records,
// the city file segment, the busy cursor) goes through cityHooks_. Quirks kept:
//  * DoLoadCityUI fetches the application directory and then overwrites it: the default load path is "SavedCity.sc4".
//  * RequestQuit / RequestGoToRegionView show a different dialog when saving is disabled, and only the "OK" answer
//    (0xea57da59) of that dialog goes on.
//  * Port: a save that fails ends them. The original ignores the result, and the city goes with all since the last save.
//  * Quit and the "go to region" request flush the graphics system twice before the city is closed.
//  * PartialCloseCity pauses the game (all but graphics) and never resumes it itself.
#include "platform/CityLock.h"
#include "platform/CrashLog.h"
#include "platform/PerfLog.h"
#include "platform/ToolEvents.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "gz/RZServices.h"
#include "gz/cGZPersistResourceKeyList.h"
#include "platform/Unwired.h"
#include "gz/WinInterfaces.h"
#include "rz/cRZFile.h"
#include "rz/cRZIniFile.h"
#include "rz/cRZKeyboard.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZVersion.h"
#include "rz/cRZVariant.h"
#include <cstdio>
#include <cstdlib>

#include "sc4/App.h"
#include "sc4/AutoHelpers.h"
#include "sc4/CellKey.h"
#include "sc4/DBSegment.h"
#include "sc4/Region.h"
#include "sc4/RegionViewThumbnail.h"
#include "sc4/RegionalCity.h"
#include "sc4/SaveGame.h"
#include "sc4/ServiceLocator.h"

bool cSC4App::sMacQuitDialogIsShowing_ = false;

namespace {
constexpr std::uint32_t kUITextGroup = 0x6a231eaa;
constexpr std::uint32_t kKeyMenu = 0x12;                                // VK_MENU (Alt)
constexpr std::uint32_t kDialogNo = 0x8a921f65, kDialogYes = 0x8a921f5b, kDialogQuitRegionNo = 0x8a921f70, kDialogOk = 0xea57da59;
constexpr std::uint32_t kMessageQuit = 0x29a89b05;
constexpr std::uint32_t kCityRecordIid = 0x66ba4db5;

// cSLString(group, instance) through the hook
std::string Text(sc4::AppCityHooks& hooks, std::uint32_t instance) { return hooks.loadText ? hooks.loadText(kUITextGroup, instance) : std::string(); }

void Notify(sc4::AppCityHooks& hooks, std::uint32_t titleInstance, std::uint32_t textInstance, const std::string& suffix = std::string()) {
    if (hooks.notify) hooks.notify(Text(hooks, titleInstance), Text(hooks, textInstance) + suffix);
}

struct BusyScope {
    sc4::AppCityHooks& hooks;
    explicit BusyScope(sc4::AppCityHooks& h) : hooks(h) { if (hooks.busy) hooks.busy(true); }
    ~BusyScope() { if (hooks.busy) hooks.busy(false); }
};

void SendMessage(cIGZMessage2& message) { if (SL::spMS2) SL::spMS2->MessageSend(&message); }
// A city without a file has nothing a save could have written it to: RequestSaveCity answers false, and nothing failed.
bool HasSaveFile(const cISC4City* city) {
    cRZString path;
    if (city) city->GetCitySaveFilePath(path);
    return path.Strlen() != 0;
}
}  // namespace

// ---- messages ---------------------------------------------------------------------------------------------------

void cSC4App::PostCityMessage(cISC4City* city, std::uint32_t type, std::uint32_t data2, std::uint32_t data3, bool post) {
    if (!SL::spMS2) return;
    cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
    message->SetType(type);
    message->SetVoid1(city);
    message->SetIGZUnknown(city);
    message->SetData2(data2);
    message->SetData3(data3);
    if (post) SL::spMS2->MessagePost(message.get(), false);
    else SL::spMS2->MessageSend(message.get());
}

// File change notices re-scan the plugin folders; the cheat-code message handles the pause-on-focus-loss cheat and the
// "next stage" cheat; unknown cheats are not handled.
bool cSC4App::DoMessage(cGZMessage& message) {
    if (message.type == 0x87163754) {
        const void* source = reinterpret_cast<const void*>(message.param1);
        if (source == &pluginWatcher_ || source == &dataWatcher_) {
            cRZString directory;
            static_cast<const FileChangeNotification*>(source)->GetWatchedDirectory(directory);
            if (AddCodePlugins(directory) != 0 && SL::spMS2) {
                cRZAutoRefCount<cRZMessage2Standard> reply(new cRZMessage2Standard());
                reply->SetType(0xa42396c6);
                SL::spMS2->MessagePost(reply.get(), false);
            }
        }
    } else if (message.type == 0x230e27ac) {
        if (message.param1 == 0x8b6d4f8d) {
            if (SL::spMS2) {
                cRZAutoRefCount<cRZMessage2Standard> reply(new cRZMessage2Standard());
                reply->SetType(0xba44eb51);
                reply->SetData1(0x3c);
                SL::spMS2->MessagePost(reply.get(), false);
            }
        } else if (message.param1 == 0x2ab5c431) {
            const cIGZString* text = reinterpret_cast<const cIGZString*>(message.param2);
            cRZCmdLine line(text->ToChar());
            bool enable = !pauseOnFocusLoss_;
            if (line.argc() > 1) {
                cRZString option(line[1].ToChar());
                option.MakeLower();
                if (option.IsEqualToChars("on", 2, true)) enable = true;
                else if (option.IsEqualToChars("off", 3, true)) enable = false;
            }
            if (enable != pauseOnFocusLoss_) EnableFullGamePauseOnAppFocusLoss(enable);
        } else if (message.param1 != 0x2b60e45b) {
            return false;
        }
    } else if (message.type == 0xc7aa61c6) {
        RequestQuit(false, false);
    }
    return true;
}

bool cSC4App::DoMessage(cIGZMessage2* message) {
    switch (message->GetType()) {
        case 0xea65224e: DoCityObliteration(); break;
        case 0xea8ae29a: appState_ = 2; break;
        case 0xcbb5bb45: appState_ = 1; break;
        case 0x8bb5bb46:
        case 0x26d31ec2: appState_ = 0; break;
        case 0xfa0c6390:
        case 0x7a104750: timer428_.Restart(); break;
        case 0xba44eb51:
            if (SL::spRM) SL::spRM->ForceGarbageCollection();
            if (startupHooks_.releaseUnusedTextures) startupHooks_.releaseUnusedTextures();
            break;
        case 0x0b627ad3:
        case 0x49a780b2: LaunchExceptionReportUploader(); break;
        case 0x231bbf91: DoPreferencesChanged(false); break;
        case kMessageQuit: Quit(); break;
        default: break;
    }
    return true;
}

// ---- the application record --------------------------------------------------------------------------------------

// Record version 2: the city object, then (through the regional city holder) the regional city records.
bool cSC4App::Write(cIGZOStream& stream, cIGZPersistDBSegment* segment) const {
    stream.SetUint16(2);
    if (!sc4::SC4WriteGZSerializable(stream, city_)) return false;
    if (std::getenv("SC4_DEBUG")) std::printf("save: regional city %p\n", regionalCity_ ? static_cast<void*>(regionalCity_->get()) : nullptr);
    if (regionalCity_ && regionalCity_->get()) return cityHooks_.writeRegionalCity && cityHooks_.writeRegionalCity(segment, regionalCity_->get());
    return true;
}

bool cSC4App::Read(cIGZIStream& stream, cIGZPersistDBSegment* segment) {
    std::uint16_t version = 0;
    stream.GetUint16(version);
    if (version != 2) return false;
    void* city = nullptr;
    if (!sc4::SC4ReadGZSerializable(stream, kCityRecordIid, &city, false)) return false;
    city_ = static_cast<cISC4City*>(city);
    cRZAutoRefCount<cISC4RegionalCity> loaded;
    if (cityHooks_.readRegionalCity && cityHooks_.readRegionalCity(segment, loaded) && regionalCity_) {
        if (regionalCity_->get()) regionalCity_->get()->Shutdown();
        *regionalCity_ = loaded;
    }
    return true;
}

// ---- life cycle -----------------------------------------------------------------------------------------------

// The city's lifecycle sites have the whole city with the simulation thread stopped (built-in mod "simthread",
// platform/CityLock.h CityExclusive): it does not tick until they end.
bool cSC4App::RequestNewCity(cRZAutoRefCount<cISC4RegionalCity>* holder) {
    const platform::CityExclusive whole("load");
    if (city_) {
        RequestCloseCity(true);
        if (city_) return false;
    }
    regionalCity_ = holder;
    return NewCity();
}

bool cSC4App::DoLoadCityUI(cRZString& path) {
    RZ::ADir(path);
    path.AssignFromCString("SavedCity");
    path.AppendChars(".sc4", 4);
    return true;
}

bool cSC4App::RequestLoadCity() {
    const platform::CityExclusive whole("load");
    if (city_) {
        RequestCloseCity(true);
        if (city_) return false;
    }
    cRZString path;
    DoLoadCityUI(path);
    const bool loaded = LoadCity(path, nullptr);
    if (!loaded) Notify(cityHooks_, 0xca56ce8c, 0x4a56cea6);
    return loaded;
}

bool cSC4App::RequestCloseCity(bool confirmFirst) {
    const platform::CityExclusive whole("leave");
    sc4::cSC4AutoGamePause pause(false, true, true, true);
    if (!city_) return false;
    if (confirmFirst) {
        const bool answeredYes = cityHooks_.confirm && cityHooks_.confirm(Text(cityHooks_, 0x2a56cda8), Text(cityHooks_, 0x2a56cd9b));
        if (answeredYes) {
            const bool saved = RequestSaveCity(true, cRZKeyboard::IsKeyDownNowStatic(kKeyMenu));
            return saved ? CloseCity() : false;
        }
    }
    return CloseCity();
}

bool cSC4App::RequestSaveCity(bool announce, bool alternate) {
    const platform::CityExclusive whole("save");
    sc4::cSC4AutoGamePause pause(false, true, true, true);
    if (!city_) return false;
    if (city_->IsSaveDisabled()) {
        Notify(cityHooks_, 0xaa666afd, 0xca666b15);
        return false;
    }
    if (cityHooks_.playersSave && cityHooks_.playersSave(false)) announce = true;   // first: it may give the city's file another name
    cRZString path;
    city_->GetCitySaveFilePath(path);
    if (path.Strlen() == 0) return false;
    const bool saved = SaveCity(path, alternate);
    if (!saved || announce) TellSaved(saved);
    return saved;
}

void cSC4App::TellSaved(bool saved) {
    if (!city_) return;
    cRZString path, name;
    city_->GetCitySaveFilePath(path);
    cRZFile::GetPathName(path, name, true);
    Notify(cityHooks_, 0x2a56cda8, saved ? 0x2a56ce36 : 0x4a56ce71, std::string(" (") + name.ToChar() + ")");
}

bool cSC4App::SaveCity(bool alternate) {
    if (!city_) return false;
    cRZString path;
    city_->GetCitySaveFilePath(path);
    if (path.Strlen() == 0) return false;
    return SaveCity(path, alternate);
}

// The dialogs of RequestQuit and RequestGoToRegionView. Returns true when the request goes on.
bool cSC4App::RequestQuit(bool askPlayer, bool saveFirst) {
    const platform::CityExclusive whole("quit");
    sc4::cSC4AutoGamePause pause(false, true, true, true);
    auto scripted = [&](std::uint32_t script, std::uint32_t window) { return cityHooks_.scriptedModal ? cityHooks_.scriptedModal(script, window) : 0; };
    if (!city_ || !city_->IsSaveDisabled()) {
        std::uint32_t answer;
        if (askPlayer) answer = static_cast<std::uint32_t>(scripted(0x0a55161d, 0xaa921f4f));
        else answer = saveFirst ? kDialogYes : kDialogNo;
        if (answer != kDialogNo) {
            if (answer != kDialogYes) return false;
            RunMessageServerPump(100, 500, 5000);
            RunMessageServer2Pump(100, 500, 5000);
            if (!RequestSaveCity(false, cRZKeyboard::IsKeyDownNowStatic(kKeyMenu)) && HasSaveFile(city_)) return false;   // port (Windows 0x0045476a)
        }
    } else if (askPlayer) {
        if (static_cast<std::uint32_t>(scripted(0x4a89b3f2, 0x2a96ed21)) != kDialogOk) return false;
    }
    if (!SL::spMS2) return true;
    cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
    message->SetType(kMessageQuit);
    SL::spMS2->GeneralMessagePostToTarget(message.get(), static_cast<cIGZMessageTarget2*>(this));
    return true;
}

bool cSC4App::RequestQuitFromRegion(bool askPlayer) {
    if (askPlayer) {
        if (sMacQuitDialogIsShowing_) return false;
        sMacQuitDialogIsShowing_ = true;
        std::uint32_t answer;
        {
            sc4::cSC4AutoGamePause pause(false, true, true, true);
            answer = static_cast<std::uint32_t>(cityHooks_.scriptedModal ? cityHooks_.scriptedModal(0x4a551b4c, 0xaa921f4f) : 0);
        }
        sMacQuitDialogIsShowing_ = false;
        if (answer == kDialogQuitRegionNo) return false;
    }
    if (SL::spMS2) {
        cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
        message->SetType(kMessageQuit);
        SL::spMS2->GeneralMessagePostToTarget(message.get(), static_cast<cIGZMessageTarget2*>(this));
    }
    return true;
}

bool cSC4App::RequestGoToRegionView(bool askPlayer) {
    const platform::CityExclusive whole("leave");
    if (askPlayer) {
        sc4::cSC4AutoGamePause pause(false, true, true, true);
        auto scripted = [&](std::uint32_t script, std::uint32_t window) { return static_cast<std::uint32_t>(cityHooks_.scriptedModal ? cityHooks_.scriptedModal(script, window) : 0); };
        if (!city_ || !city_->IsSaveDisabled()) {
            const std::uint32_t answer = scripted(0x6a553aa4, 0xaa921f4f);
            if (answer != kDialogNo) {
                if (answer != kDialogYes) return false;
                RunMessageServerPump(100, 500, 5000);
                RunMessageServer2Pump(100, 500, 5000);
                if (!RequestSaveCity(false, cRZKeyboard::IsKeyDownNowStatic(kKeyMenu)) && HasSaveFile(city_)) return false;   // port (Windows 0x0045445e)
            }
        } else if (scripted(0x4a89b3f2, 0x2a96ed21) != kDialogOk) {
            return false;
        }
    }
    if (cityHooks_.flushGraphics) { cityHooks_.flushGraphics(); cityHooks_.flushGraphics(); }
    CloseCity();
    if (!city_) {
        if (cityHooks_.destroyCurrentScreen) cityHooks_.destroyCurrentScreen();
        if (cityHooks_.createRegionScreen) cityHooks_.createRegionScreen();
    }
    return true;
}

bool cSC4App::Quit() {
    const platform::CityExclusive whole("quit");
    const bool alreadyQuitting = field7c_;
    if (!alreadyQuitting) {
        field7c_ = true;
        if (cityHooks_.flushGraphics) { cityHooks_.flushGraphics(); cityHooks_.flushGraphics(); }
        CloseCity();
        if (cityHooks_.destroyCurrentScreen) cityHooks_.destroyCurrentScreen();
        if (cityHooks_.quitFramework) cityHooks_.quitFramework();
    }
    return !alreadyQuitting;
}

bool cSC4App::NewCity() {
    const platform::CityExclusive whole("load");
    if (city_) return false;
    BusyScope busy(cityHooks_);
    sc4::cSC4AutoFlushInputMessageQueue flush(1000);
    if (cityHooks_.destroyCurrentScreen) cityHooks_.destroyCurrentScreen();
    if (cityHooks_.createCityScreen) cityHooks_.createCityScreen();
    city_ = cityHooks_.createCity ? cityHooks_.createCity() : nullptr;
    if (!city_) return false;
    if (regionalCity_ && regionalCity_->get()) regionalCity_->get()->SetupCity(city_);
    if (std::getenv("SC4_DEBUG"))
        std::printf("app: new city, regional city %s\n", regionalCity_ && regionalCity_->get() ? "set up" : "MISSING");
    PostCityMessage(city_, 0x26d31ec0, 1, 0, false);
    city_->Init();
    PostCityMessage(city_, 0x2b96b3ea, 0, 0, true);
    PostCityMessage(city_, 0x26d31ec1, 1, 0, true);
    PostCityMessage(city_, 0xab96b05f, 0, 0, true);
    PostCityMessage(city_, 0xea8ae29a, 0, 0, true);
    AddRef();
    RunMessageServerPump(100, 500, 5000);
    RunMessageServer2Pump(100, 500, 5000);
    Release();
    if (SL::spRM) SL::spRM->ForceGarbageCollection();
    platform::SetCityUp(true);
    return true;
}

// Opens the city file as a database segment, registers it with the resource manager, reads the application record (which
// creates the city) and brings the city up; the "city loading" / "city loaded" messages carry the segment and the path.
bool cSC4App::LoadCity(const cRZString& path, cRZAutoRefCount<cISC4RegionalCity>* holder) {
    const platform::CityExclusive whole("load");
    struct Lap {   // SC4_PERFLOG: the whole load, start to end
        double start = platform::PerfNowMs();
        ~Lap() { platform::PerfNote("city: LoadCity took %.1f ms", platform::PerfNowMs() - start); }
    } lap;
    platform::PerfNote("city: LoadCity begins");
    if (city_) CloseCity();
    regionalCity_ = holder;
    BusyScope busy(cityHooks_);
    sc4::cSC4AutoFlushInputMessageQueue flush(1000);
    sc4::SetCityLoadRefused(false);   // (set by a record that cannot belong to a city of the save's size: CellKey.h, OccupantManager, cSC4City)
    bool result = false;
    cIGZPersistDBSegment* segment = cityHooks_.createCitySegment ? cityHooks_.createCitySegment() : nullptr;
    if (!segment) return false;
    if (segment->Init()) {
        segment->SetPath(path);
        if (segment->Open(true, false)) {
            const std::uint32_t version = cityHooks_.readLoadSaveVersion ? cityHooks_.readLoadSaveVersion(segment) : 0;
            if (version >= sc4::kLoadSaveVersionOldest && version <= sc4::kLoadSaveVersionNewest) {   // SaveGame.h
                // port (phase 14): every record of the file is read with the cell width its version names, from the first
                // class object on (the city's own record, which holds the size, comes later)
                sc4::SetCellsForSaveVersion(version);
                cRZAutoRefCount<cRZString> pathCopy(new cRZString(path.ToChar()));
                {
                    cRZAutoRefCount<cRZMessage2Standard> loading(new cRZMessage2Standard());
                    loading->SetType(0x26c63340);
                    loading->SetVoid1(segment);
                    loading->SetVoid2(pathCopy.get());
                    SendMessage(*loading);
                }
                citySegment_ = segment;
                segment->AddRef();
                if (SL::spRM) SL::spRM->RegisterDBSegmentBack(*segment);
                // 0x1000457c8: the segment's vslot 0x38 is cSC4DBSegment::LoadClassObjects(version) - the class table
                // and every serialized object of the file, created through the serializer's factory. Only then is the
                // application record read: the stream {0x49dd6f4c, 0x49dd6f4e, 1} must have record version 1, and the
                // file's save version is handed to it as user data (stream vslot 0x98) so the serializer reads object ids
                // 32-bit below save version 0x42 (the Mac 64-bit build's). The hooks stand in for both steps in tests.
                const auto loadClassObjects = [&]() -> bool {
                    if (cityHooks_.loadClassObjects) return cityHooks_.loadClassObjects(segment, version);
                    sc4::cISC4DBSegment* isc4 = nullptr;
                    if (!segment->QueryInterface(sc4::kGZIID_cISC4DBSegment, reinterpret_cast<void**>(&isc4)) || !isc4) return false;
                    const bool loaded = isc4->LoadClassObjects(version);
                    isc4->Release();
                    return loaded;
                };
                const auto readAppRecord = [&]() -> bool {
                    auto reader = [&](cIGZIStream& stream) { return Read(stream, segment); };
                    if (cityHooks_.readAppRecord) return cityHooks_.readAppRecord(segment, version, reader);
                    sc4::cSC4AutoLoadStream record(segment, 0x49dd6f4c, 0x49dd6f4e, 1);
                    cRZAutoRefCount<cRZVariant> versionValue(new cRZVariant(version));
                    sc4::cISC4DBSegmentIStream* stream = record.GetStream();
                    if (!record.IsOpen() || !stream || record.GetVersion() != 1) return false;
                    stream->SetUserData(versionValue.get());
                    return reader(*stream);
                };
                bool classesLoaded;
                {
                    platform::PerfScope lapObjects("city: load: class objects");
                    classesLoaded = loadClassObjects();
                }
                if (std::getenv("SC4_DEBUG")) std::fprintf(stderr, "LoadCity: class objects %s\n", classesLoaded ? "loaded" : "FAILED");
                bool appRecordRead;
                {
                    platform::PerfScope lapApp("city: load: app record");
                    appRecordRead = classesLoaded && !sc4::CityLoadRefused() && readAppRecord();
                }
                if (std::getenv("SC4_DEBUG") && classesLoaded) std::fprintf(stderr, "LoadCity: app record %s\n", appRecordRead ? "read" : (sc4::CityLoadRefused() ? "not read: load refused" : "FAILED"));
                if (classesLoaded && appRecordRead && !sc4::CityLoadRefused()) {
                    // The original dereferences the caller's regional city unconditionally; tools that load a bare city file (the
                    // probe) pass none, so the serial number stays 0 then.
                    city_->SetCitySerialNumber(regionalCity_ && regionalCity_->get() ? regionalCity_->get()->GetCitySerialNumber() : 0);
                    city_->SetCitySaveFilePath(path);
                    city_->SetCityNameChanged(false);
                    {
                        platform::PerfScope lapScreen("city: load: city screen");
                        if (cityHooks_.destroyCurrentScreen) cityHooks_.destroyCurrentScreen();
                        if (cityHooks_.createCityScreen) cityHooks_.createCityScreen();
                    }
                    cRZVariant versionValue(static_cast<std::uint32_t>(version));
                    {
                        cRZAutoRefCount<cRZMessage2Standard> loaded(new cRZMessage2Standard());
                        loaded->SetType(0x26c63341);
                        loaded->SetVoid1(segment);
                        loaded->SetVoid2(pathCopy.get());
                        loaded->SetVoid3(&versionValue);
                        SendMessage(*loaded);
                    }
                    {
                        cRZAutoRefCount<cRZMessage2Standard> finished(new cRZMessage2Standard());
                        finished->SetType(0x26c63342);
                        finished->SetVoid1(segment);
                        finished->SetVoid2(pathCopy.get());
                        SendMessage(*finished);
                    }
                    PostCityMessage(city_, 0x26d31ec0, 0, 0, false);
                    {
                        platform::PerfScope lapInit("city: load: city init");
                        city_->Init();
                    }
                    if (cityHooks_.readOwnRecords) {
                        platform::PerfScope lapOwn("city: load: own records");
                        cityHooks_.readOwnRecords(segment);
                    }
                    PostCityMessage(city_, 0x2b96b3ea, 0, 0, true);
                    PostCityMessage(city_, 0x26d31ec1, 0, 0, true);
                    PostCityMessage(city_, 0xab96b05f, 0, 0, true);
                    PostCityMessage(city_, 0xea8ae29a, 0, 0, true);
                    result = true;
                }
                if (!result && sc4::SaveVersionPacksLists(version)) {
                    sc4::SetCityLoadFault("its records cannot be read");
                    std::fprintf(stderr, "city: %s was not loaded: %s\n", path.ToChar(), sc4::CityLoadFault().c_str());
                }
                if (!result && city_) {
                    city_->Release();
                    city_ = nullptr;
                }
            }
        } else sc4::SetCityLoadFault("the file cannot be opened");   // cut short, or no package
    }
    if (!result) UnregisterCityDBSegment();
    segment->Release();
    AddRef();
    {
        platform::PerfScope lapPumps("city: load: posted messages");
        RunMessageServerPump(100, 500, 5000);
        RunMessageServer2Pump(100, 500, 5000);
    }
    Release();
    {
        platform::PerfScope lapCollect("city: load: resource garbage collection");
        if (SL::spRM) SL::spRM->ForceGarbageCollection();
    }
    if (result) platform::SetCityUp(true);
    return result;
}

void cSC4App::UnregisterCityDBSegment() {
    if (!citySegment_) return;
    if (SL::spRM) SL::spRM->UnregisterDBSegment(*citySegment_);
    citySegment_->Close();
    citySegment_->Shutdown();
    citySegment_->Release();
    citySegment_ = nullptr;
}

bool cSC4App::PartialCloseCity() {
    const platform::CityExclusive whole("leave");
    bool result = false;
    if (city_) {
        sc4::SC4GamePause(true, false, true, true, true);
        if (cityHooks_.cityLeaves) cityHooks_.cityLeaves();   // before the pumps hand on what waits
        RunMessageServerPump(100, 500, 5000);
        RunMessageServer2Pump(100, 500, 5000);
        platform::ToolEventQueue().Drop();   // port (simulation thread): what still waits was for this city; a save has it already
        PostCityMessage(city_, 0x26d31ec2, 0, 0, false);
        city_->Shutdown();
        PostCityMessage(city_, 0x26d31ec3, 0, 0, true);
        city_->Release();
        city_ = nullptr;
        platform::SetCityUp(false);
        UnregisterCityDBSegment();
        picturesOld_ = false;
        result = true;
    }
    if (SL::spRM) SL::spRM->ForceGarbageCollection();
    return result;
}

// Windows 0x00455330 (Mac i386 cSC4App::CloseCity): after the partial close, a city never saved (no save path) leaves the
// region (RemoveCity); otherwise the region reloads the closed city and every city whose rectangle touches it (edges
// included), so their pictures and statistics come from the saves again (GetAllCities, GetPosition / GetCitySize,
// ReloadCity of the holder, of GetCity(x, z) for the others).
bool cSC4App::CloseCity() {
    bool ok = false;
    if (city_ && cityHooks_.cityCloses) cityHooks_.cityCloses();
    if (city_ && cityHooks_.playersSave) cityHooks_.playersSave(true);
    if (city_ && picturesOld_) DrawOldPictures();
    if (PartialCloseCity()) {
        cISC4RegionalCity* regional = regionalCity_ ? regionalCity_->get() : nullptr;
        cISC4Region* region = regional ? GetRegion() : nullptr;
        if (regional && region) {
            cRZString path;
            regional->GetCitySaveFilePath(path);
            // port: a city that never got its file (left unsaved, or its first save failed) has only the name it was going to
            // take. Its tile is empty again, as in the original.
            if (path.Strlen() == 0 || !cRZFile::FileExists(path)) {
                region->RemoveCity(regionalCity_);
                regionalCity_ = nullptr;   // freed with the record
            } else {
                RegionCityList cities;
                region->GetAllCities(cities);
                int cx = 0, cz = 0, cw = 0, ch = 0;
                static_cast<cSC4RegionalCity*>(regional)->GetPosition(cx, cz);
                static_cast<cSC4RegionalCity*>(regional)->GetCitySize(cw, ch);
                for (const auto& entry : cities) {
                    auto* city = static_cast<cSC4RegionalCity*>(entry.get());
                    if (!city) continue;
                    int x = 0, z = 0, w = 0, h = 0;
                    city->GetPosition(x, z);
                    city->GetCitySize(w, h);
                    if (static_cast<unsigned>(x + w - cx) <= static_cast<unsigned>(w + cw) &&
                        static_cast<unsigned>(z + h - cz) <= static_cast<unsigned>(h + ch)) {
                        if (regionalCity_ && entry.get() == regionalCity_->get()) {
                            region->ReloadCity(regionalCity_);
                        } else {
                            cRZAutoRefCount<cISC4RegionalCity>* slot = region->GetCity(x, z);
                            region->ReloadCity(slot);
                        }
                    }
                }
            }
        }
        ok = true;
    }
    if (SL::spRM) SL::spRM->ForceGarbageCollection();
    return ok;
}

// ---- the height-field dialog (window message filter) ---------------------------------------------------------------

// The app is the message filter of the "establish city" window (0x27df05be): its height-field button (0x30) opens the
// load-height-field dialog with the folder remembered under [Settings]/"Terrain Load/Save Location" in the app's .ini and
// copies the chosen path into the new city specification (a 0x200-byte buffer); the other command (0x20) closes the
// window with code 0xf. Every message of another window or sender is not handled.
bool cSC4App::DoMessage(cIGZWin* window, cGZMessage& message) {
    if (!window || window->GetID() != 0x27df05be || message.type != kGZMsgCommand || message.param1 != 0x287259f6) return false;
    cIGZWinMgr* manager = RZ::WM();
    if (message.param2 == 0x20) {
        if (manager) manager->EndDialog(0xf, window, 0x20);
        return true;
    }
    if (message.param2 != 0x30 || !cityHooks_.createLoadHeightFieldDialog) return true;

    const cRZString section("Settings"), key("Terrain Load/Save Location");
    cRZIniFile ini;
    cRZString iniPath;
    GetAppIniFilePath(iniPath);
    ini.SetPath(iniPath);
    cRZString directory;
    ini.ReadEntry(section, key, directory);

    sc4::ILoadHeightFieldDialog* dialog = cityHooks_.createLoadHeightFieldDialog();
    if (!dialog) return true;
    dialog->AddRef();
    dialog->SetFlag(0x10000, true);     // kWinPrivateBuffer
    dialog->SetFlag(0x100, true);       // kWinFlag100
    dialog->SetInitialDirectory(directory);
    dialog->Init();
    if (manager) {
        if (cIGZWin* main = manager->GetMainWindow()) dialog->GZWinMoveTo((main->GetW() - dialog->GetW()) / 2, (main->GetH() - dialog->GetH()) / 2);
    }
    cIGZWin* dialogWindow = dialog->AsWindow();
    if (dialogWindow && cityHooks_.restoreDialogLocation) cityHooks_.restoreDialogLocation(dialogWindow);

    bool picked = false;
    cRZString selected;
    if (manager && manager->RunPopup(dialogWindow) != 0) {
        cRZString current;
        dialog->GetInitialDirectory(current);
        ini.WriteEntry(section, key, current);
        picked = dialog->GetSelection(selected);
    }
    if (dialogWindow && cityHooks_.saveDialogLocation) cityHooks_.saveDialogLocation(dialogWindow);
    if (manager && dialogWindow) manager->DestroyWindow(dialogWindow);
    dialog->Release();
    if (picked) {
        std::string path = selected.ToChar();
        if (path.size() > 0x1ff) path.resize(0x1ff);
        std::strcpy(reinterpret_cast<char*>(newCitySpecification_), path.c_str());
    }
    return true;
}

// ---- saving --------------------------------------------------------------------------------------------------------

namespace {
constexpr std::uint32_t kSaveVersionStream[] = {0xb7d45e0, 0xb7d45e1, 0xb7d45e2};   // version record, stream version 3
constexpr std::uint32_t kAppRecordStream[] = {0x49dd6f4c, 0x49dd6f4e, 1};            // the application record, version 1
// the save progress messages: segment + temporary path + final path + (data4 = the alternate flag)
constexpr std::uint32_t kSaveStartedMessage = 0x26c63343, kSaveDataWrittenMessage = 0x26c63346,
                        kSaveAppRecordMessage = 0x26c63344, kSaveFinishedMessage = 0x26c63345;
}

// Writes the city file. The canonical path is rebuilt from the city name and serial number; the file is written to a
// temporary segment, then the old file is renamed aside, the temporary file takes its place and the backup is dropped.
// The canonical path comes from SC4CreateSavePathForCity (0x1001e98a4) through the createSavePathForCity hook (set by
// app/NativeCity.cpp). PARTIAL: the neighbor sweep that rewrites the connected regional cities goes through two more hooks
// (connectedCities = SL::spNeighborsSim vslot 0xa0, writeRegionalCityFile = SC4WriteRegionalCity(path, city) @ 0x1001e9799)
// that nothing sets yet.
bool cSC4App::SaveCity(const cRZString& path, bool alternate) { return SaveCityTo(path, alternate ? sc4::SavePictures::Alternate : sc4::SavePictures::Drawn, nullptr); }

// Port (autosave): the same save into another file. The city's own file keeps the player's last save.
bool cSC4App::SaveCityCopy(const cRZString& destination, sc4::SavePictures pictures, std::function<bool()>& rest) {
    if (!city_ || destination.Strlen() == 0) return false;
    cRZString path;
    city_->GetCitySaveFilePath(path);
    if (path.Strlen() == 0) return false;
    const bool saved = SaveCityTo(path, pictures, &destination, nullptr, &rest);
    if (platform::OnSimThread()) LetLoadedObjectsGo();   // (the main thread's copy mounts the city's file anew instead)
    return saved;
}

// What the city's file holds since it was loaded: its table of every object it had (670,000 in a big city, 82 MB, and the only reference to those
// demolished since), over 100 ms to let go; after the first time there is nothing. By whoever has the city, and not when the main thread closes the
// file (PutCityInPlace). That thread mounts the file and closes it with the city only, and its reads of records do not come to the table: only the
// loading asks for objects, and a file that is mounted after a save has none.
void cSC4App::LetLoadedObjectsGo() {
    sc4::cISC4DBSegment* loaded = nullptr;
    if (!citySegment_ || !citySegment_->QueryInterface(sc4::kGZIID_cISC4DBSegment, reinterpret_cast<void**>(&loaded))) return;
    if (sc4::cISC4COMSerializer* const objects = loaded->GetCOMSerializer()) objects->Close();
    loaded->Release();
}

bool cSC4App::CityFileHasPictures() const { return citySegment_ && citySegment_->TestForRecord({0x8a2482b9, 0x4a2482bb, 0}); }

namespace {
void SendSaveMessage(std::uint32_t type, cIGZPersistDBSegment* segment, cRZString* tempPath, cRZString* path, sc4::SavePictures pictures) {
    if (!SL::spMS2) return;
    cRZAutoRefCount<cRZMessage2Standard> message(new cRZMessage2Standard());
    message->SetType(type);
    message->SetVoid1(segment);
    message->SetVoid2(tempPath);
    message->SetVoid3(path);
    message->SetData4(static_cast<std::uint32_t>(pictures));
    SL::spMS2->MessageSend(message.get());
}
// The next file's name until it is complete: not a .sc4, so that what a crash leaves is never read as a city. No other save writes it.
cRZString AsideName(const cRZString& path) {
    cRZString name(path);
    name.AppendChars(".new", 4);
    return name;
}
// A save beside the city's file ends: its temporary file goes into `file`'s folder and is safe on the disk. Then the player's (aside) waits
// there for PutCityInPlace, and a copy becomes `file` in one step. If anything failed nothing of it stays, and an older `file` is as it was.
bool PutBeside(bool whole, const cRZString& temp, const cRZString& file, sc4::CityAside* aside, bool oldPictures) {
    const cRZString next = AsideName(file);
    bool moved = false;   // from then on the temporary name is free, and a save that begins meanwhile may have it: its file is not removed here
    if (whole) {
        if (cRZFile::FileExists(next)) cRZFile::Remove(next);
        moved = cRZFile::Rename(temp, next);
        whole = moved && cRZFile::FlushToDisk(next.ToChar()) && (aside || cRZFile::RenameReplacing(next, file));
        if (!whole) cRZFile::Remove(next);
    }
    if (!moved && temp.Strlen() != 0 && cRZFile::FileExists(temp)) cRZFile::Remove(temp);
    if (whole && aside) {
        aside->file = file;
        aside->written = next;
        aside->oldPictures = oldPictures;
    }
    if (std::getenv("SC4_DEBUG")) std::printf(aside ? "save: %s beside the city's file %s\n" : "save: copy %s %s\n", file.ToChar(), whole ? "done" : "FAILED");
    return whole;
}
}  // namespace

sc4::CityAside::~CityAside() {
    if (written.Strlen() != 0) cRZFile::Remove(written);
}

bool cSC4App::WriteCityAside(sc4::SavePictures pictures, sc4::CityAside& out, std::function<bool()>& rest) {
    if (!city_) return false;
    cRZString path;
    city_->GetCitySaveFilePath(path);
    if (path.Strlen() == 0 || !SaveCityTo(path, pictures, nullptr, &out, &rest)) return false;
    LetLoadedObjectsGo();
    return true;
}

bool cSC4App::SaveCityTo(const cRZString& path, sc4::SavePictures pictures, const cRZString* copyTo, sc4::CityAside* aside, std::function<bool()>* rest, bool hold,
                         std::optional<bool> pack) {
    struct Lap {   // SC4_PERFLOG: the whole save, start to end; without its `rest`
        double start = platform::PerfNowMs();
        ~Lap() { platform::PerfNote("city: SaveCity took %.1f ms", platform::PerfNowMs() - start); }
    } lap;
    platform::PerfNote("city: SaveCity begins");
    // Port (simulation thread): a save that this thread writes in its own turn (app/SaveBeside.h). It has the city as it is; all that was
    // asked before has been made. The windows go on meanwhile: their animation is not paused, and no click made in that time is dropped.
    const bool beside = (copyTo || aside) && platform::OnSimThread();
    hold = hold && beside && rest;
    std::optional<platform::CityExclusive> whole;
    if (!beside) {
        whole.emplace(platform::CityName("save"));
        platform::FinishCityCalls();   // port (simulation thread): what the player changed in a panel is in the city that is written
    }
    const struct Inside {
        int& depth;
        explicit Inside(int& d) : depth(d) { ++depth; }
        ~Inside() { --depth; }
    } inside(saving_);
    // Port (simulation thread): what the tools posted has not reached the city yet, as it has when a frame pumps
    if (platform::CityRunsAlone() && saving_ == 1) RunMessageServer2Pump(0, 64, 4);
    sc4::cSC4AutoGamePause pause(false, !beside, true, true);
    std::optional<sc4::cSC4AutoFlushInputMessageQueue> flush;
    if (!beside) flush.emplace(1000);
    sc4::cSC4AutoDisableAppSwitching switchBlock;
    (void)switchBlock;
    BusyScope busy(cityHooks_);
    if (!city_) return false;
    static const bool twice = std::getenv("SC4_SAVETWICE") != nullptr;
    if (twice && hold && saving_ == 1) SaveTwice(path, pictures);

    cRZString cityName;
    city_->GetCityName(cityName);
    const std::uint32_t serial = city_->GetCitySerialNumber();
    cRZString savePath;
    if (cityHooks_.createSavePathForCity) cityHooks_.createSavePathForCity(cityName, serial, savePath);
    const bool pathDiffers = savePath.Strlen() == 0 || std::strcmp(savePath.ToChar(), path.ToChar()) != 0;

    cRZString previousSavePath;
    city_->GetCitySaveFilePath(previousSavePath);
    if (copyTo && pictures != sc4::SavePictures::Drawn) savePath = previousSavePath;   // the pictures are there, also when the city has another name since
    if (!copyTo) city_->SetCitySaveFilePath(savePath);   // a copy leaves the city, and the region's record of it, on the city's own file
    // The city's record on the region map takes the new name when the save starts (message 0x26c63343). After a failed save, and
    // while one waits beside the city's file, it is put back: CloseCity reads the city from that path and drops it from the map when
    // no file is there. (The original has this fault after a failed save.)
    cISC4RegionalCity* regional = regionalCity_ ? regionalCity_->get() : nullptr;
    cRZString regionalPath;
    if (regional) regional->GetCitySaveFilePath(regionalPath);

    bool success = false;
    struct Report {   // (port) the session log's line for this save, on every way out
        const bool& success;
        const char* what;
        const char* city;
        ~Report() { platform::LogStep("city: %s of %s %s", what, city, success ? "written" : "FAILED"); }
    } report{success, copyTo ? "autosave" : "save", cityName.ToChar()};
    cRZString tempPath;
    if (cRZFile::MakeTempPathName(tempPath, nullptr)) {
        cRZAutoRefCount<cRZString> tempCopy(new cRZString(tempPath.ToChar()));
        cRZAutoRefCount<cRZString> saveCopy(new cRZString((aside ? previousSavePath : savePath).ToChar()));   // aside: the pictures are there
        auto* rawSegment = new sc4::cSC4DBSegment();
        cIGZPersistDBSegment* segment = rawSegment->AsIGZPersistDBSegment();
        segment->AddRef();
        auto sendProgress = [&](std::uint32_t type) { SendSaveMessage(type, segment, tempCopy.get(), saveCopy.get(), pictures); };

        const bool debug = std::getenv("SC4_DEBUG") != nullptr;
        if (debug) std::printf("save: %s -> temp %s\n", savePath.ToChar(), tempPath.ToChar());
        rawSegment->SetFileBuffering(0x200, 0x10000);   // port: records arrive whole or in 16 KB pieces (the original keeps 512 bytes)
        if (segment->Init() && segment->SetPath(*tempCopy) && segment->Open(false, true)) {
            if (hold) rawSegment->HoldWrites();
            sendProgress(kSaveStartedMessage);
            sendProgress(kSaveDataWrittenMessage);
            const bool versioned = !cityHooks_.writeLoadSaveVersion || cityHooks_.writeLoadSaveVersion(segment);   // port: without it the file would pass for another kind
            bool ownWritten = true;
            if (cityHooks_.writeOwnRecords) {
                platform::PerfScope lapOwn("city: save: own records");
                ownWritten = cityHooks_.writeOwnRecords(segment);
            }
            if (pack) rawSegment->PackLists(*pack);
            {
                sc4::cSC4AutoSaveStream record(segment, kSaveVersionStream[0], kSaveVersionStream[1], kSaveVersionStream[2], 3);
                if (sc4::cISC4DBSegmentOStream* stream = record.GetStream()) {
                    // the four module version words (cRZVersion::GetModuleVersion always answers 0xffffffff)
                    cRZVersion version;
                    for (std::uint32_t module = 0; module < 4; ++module) stream->SetUint32(version.GetModuleVersion(module));
                }
            }
            {
                sc4::cSC4AutoSaveStream appRecord(segment, kAppRecordStream[0], kAppRecordStream[1], kAppRecordStream[2], 1);
                if (sc4::cISC4DBSegmentOStream* stream = appRecord.GetStream()) {
                    bool written;
                    {
                        platform::PerfScope lapApp("city: save: app record");
                        written = Write(*stream, segment);
                    }
                    if (written && versioned && ownWritten) {
                        sendProgress(kSaveAppRecordMessage);
                        sendProgress(kSaveFinishedMessage);
                        success = true;
                    }
                }
            }
            if (!success) sendProgress(kSaveFinishedMessage);   // a failed save is over too: the model maker waits for this
            if (debug) std::printf("save: app record %s\n", success ? "written" : "FAILED");
            if (success) {
                platform::PerfScope lapObjects("city: save: class objects");
                success = rawSegment->SaveClassObjects();
            }
            if (debug) std::printf("save: class objects %s\n", success ? "written" : "FAILED");
            if (hold && success && rawSegment->LetGo()) {   // the bytes are there: the city's part is over
                if (aside) {
                    city_->SetCitySaveFilePath(previousSavePath);
                    if (regional) regional->SetCitySaveFilePath(regionalPath);   // here, with the city: `rest` may not touch it
                }
                *rest = [own = cRZAutoRefCount<sc4::cSC4DBSegment>(rawSegment), tempPath, file = copyTo ? *copyTo : savePath, aside,
                         oldPictures = pictures == sc4::SavePictures::AllOfFile]() mutable {
                    const double start = platform::PerfNowMs();
                    bool whole = own->WriteHeld();
                    const double packed = platform::PerfNowMs();
                    whole = own->Close() && whole;
                    own->Shutdown();
                    own = nullptr;   // the last one
                    whole = PutBeside(whole, tempPath, file, aside, oldPictures);
                    platform::PerfNote("city: save: beside the city: packed %.1f ms, closed %.1f ms", packed - start, platform::PerfNowMs() - packed);
                    return whole;
                };
                segment->Release();
                return true;
            }
            platform::PerfScope lapClose("city: save: segment close");
            if (!segment->Close()) success = false;   // the original ignores this: a failed write would replace the city
            if (debug) std::printf("save: segment close %s\n", success ? "done" : "FAILED");
            segment->Shutdown();
        } else {
            if (debug) std::printf("save: temp segment could not be opened\n");
            segment->Shutdown();
        }
        segment->Release();
    }

    if (aside) {   // complete, and in the city's folder: what is left is one rename (PutCityInPlace)
        city_->SetCitySaveFilePath(previousSavePath);
        if (regional) regional->SetCitySaveFilePath(regionalPath);   // until then the present file is the city's
        return PutBeside(success, tempPath, savePath, aside, pictures == sc4::SavePictures::AllOfFile);
    }
    if (!beside) UnregisterCityDBSegment();   // (a copy does nothing to the city's own file; the main thread may be reading it)
    if (copyTo) {   // the copy: the temporary file becomes it; the city's own file, path and records stay as they were
        success = PutBeside(success, tempPath, *copyTo, nullptr, false);
        if (!beside) RegisterCityDBSegment(previousSavePath);
        return success;
    }
    cRZString backupPath;
    if (success) {
        city_->SetCityNameChanged(false);
        if (cRZFile::FileExists(savePath)) {
            backupPath = savePath.ToChar();
            backupPath.AppendChars("_", 1);
            if (cRZFile::FileExists(backupPath)) success = cRZFile::Remove(backupPath);
            if (success) success = cRZFile::Rename(savePath, backupPath);
        }
    }
    if (success) {
        if (cRZFile::Rename(tempPath, savePath)) {
            if (backupPath.Strlen() != 0) cRZFile::Remove(backupPath);
        } else {
            cRZFile::Remove(tempPath);
            if (backupPath.Strlen() != 0) cRZFile::Rename(backupPath, savePath);
            success = false;
        }
        if (success && pathDiffers && cRZFile::FileExists(path)) cRZFile::Remove(path);   // the original removed it after a failed rename too
    }
    if (tempPath.Strlen() != 0) cRZFile::Remove(tempPath);
    if (std::getenv("SC4_DEBUG")) std::printf("save: %s %s\n", savePath.ToChar(), success ? "done" : "FAILED");

    city_->SetCitySaveFilePath(success ? savePath : previousSavePath);
    if (regional && !success) regional->SetCitySaveFilePath(regionalPath);
    cRZString reopenPath;
    city_->GetCitySaveFilePath(reopenPath);
    RegisterCityDBSegment(reopenPath);

    if (success) {
        if (pictures == sc4::SavePictures::Drawn) picturesOld_ = false;
        WriteNeighbours();
    }
    return success;
}

// A test switch: before the real save the city, which stands, is written four times beside its file: directly, directly with every number by
// itself, and held. The first and the held one are compared with the second, but for the header's two dates, then record by record. The first save of a
// play can change the regional record, so the first of the three may differ there; between the last two nothing may.
// A fourth is held with packed class records, whatever the city's size and the setting; unpacked they are the second's. It is for comparing
// only: its version record says what the setting says, so it need not fit the lists, and the file is not one to load.
// They stay if any two differ.
void cSC4App::SaveTwice(const cRZString& path, sc4::SavePictures pictures) {
    using Key = std::array<std::uint32_t, 3>;
    std::string bytes[4];
    std::map<Key, std::vector<std::uint8_t>> records[4];
    cRZString names[4];
    bool all = true;
    for (int i = 0; i < 4; ++i) {
        constexpr const char* kKinds[] = {".direct1", ".directN", ".held", ".packed"};
        names[i] = cRZString((std::string(path.ToChar()) + kKinds[i]).c_str());
        std::function<bool()> rest;
        g_saveNumberByNumber = i == 1;
        bool ok = SaveCityTo(path, pictures, &names[i], nullptr, &rest, i >= 2, i == 3) && (!rest || rest());
        g_saveNumberByNumber = false;
        std::ifstream file(names[i].ToChar(), std::ios::binary);
        bytes[i].assign(std::istreambuf_iterator<char>(file), {});
        if (bytes[i].size() >= 0x60) std::fill_n(bytes[i].begin() + 0x18, 8, '\0');   // created, modified
        cRZAutoRefCount<sc4::cSC4DBSegment> segment(new sc4::cSC4DBSegment());
        cRZAutoRefCount<cGZPersistResourceKeyList> keys(new cGZPersistResourceKeyList());
        ok = ok && segment->Init() && segment->SetPath(names[i]) && segment->Open(true, false) && segment->GetResourceKeyList(*keys);
        for (std::uint32_t k = 0; ok && k < keys->Size(); ++k) {
            const cGZPersistResourceKey key = *keys->GetKey(k);
            std::uint32_t size = segment->GetRecordSize(key);
            std::vector<std::uint8_t>& record = records[i][{key.type, key.group, key.instance}];
            record.resize(size);
            ok = segment->ReadRecord(key, record.data(), size) == record.size();
        }
        segment->Close();
        if (!ok) std::printf("savetwice: %s could not be written and read\n", names[i].ToChar());
        all = all && ok;
    }
    bool equal = all;
    for (const int i : {0, 2}) {
        if (!all) break;
        std::set<Key> differ;
        for (const int from : {1, i})
            for (const auto& [key, record] : records[from]) {
                const auto& others = records[i + 1 - from];
                const auto other = others.find(key);
                if (other == others.end() || other->second != record) differ.insert(key);
            }
        const bool same = bytes[1] == bytes[i];
        std::printf("savetwice: number by number/%s: files %s, %zu bytes, %zu records, %zu of them differ", i == 0 ? "direct" : "held", same ? "equal" : "NOT equal",
                    bytes[i].size(), records[i].size(), differ.size());
        for (const Key& key : differ) std::printf(" %08x-%08x-%08x", key[0], key[1], key[2]);
        std::printf("\n");
        equal = equal && same;
    }
    if (all) {
        std::string first;
        for (auto& [key, record] : records[3]) {
            std::vector<std::uint8_t> list;
            std::string error;
            if (key[1] != sc4::kClassObjectGroup || key[0] == sc4::kClassTableType) continue;
            if (!UnpackObjectList(record.data(), record.size(), UINT32_MAX, list, error) && first.empty()) first = error;
            record.swap(list);
        }
        for (const int from : {1, 3})
            for (const auto& [key, record] : records[from]) {
                const std::vector<std::uint8_t>& other = records[4 - from][key];
                if (!first.empty() || other == record) continue;
                const auto at = std::mismatch(record.begin(), record.end(), other.begin(), other.end()).first - record.begin();
                char text[96];
                std::snprintf(text, sizeof text, "%08x-%08x-%08x: from byte %zu on (%zu and %zu bytes)", key[0], key[1], key[2], std::size_t(at), records[1][key].size(), records[3][key].size());
                first = text;
            }
        std::printf("savetwice: number by number/packed: unpacked lists and other records %s%s, %zu and %zu bytes, %zu records\n",
                    first.empty() ? "equal" : "NOT equal, first ", first.c_str(), bytes[1].size(), bytes[3].size(), records[3].size());
        equal = equal && first.empty();
    }
    std::fflush(stdout);
    if (equal) for (const cRZString& name : names) cRZFile::Remove(name);
}

void cSC4App::WriteNeighbours() {
    std::vector<cISC4RegionalCity*> neighbours;
    if (cityHooks_.connectedCities) cityHooks_.connectedCities(neighbours);
    else SC4_UNWIRED("cSC4App::SaveCity: the connected neighbor cities' regional records are not rewritten (SL::spNeighborsSim 0xa0 + SC4WriteRegionalCity)");
    for (cISC4RegionalCity* neighbour : neighbours) {
        if (!neighbour) continue;
        cRZString neighbourPath;
        neighbour->GetCitySaveFilePath(neighbourPath);
        if (neighbourPath.Strlen() != 0 && cityHooks_.writeRegionalCityFile) cityHooks_.writeRegionalCityFile(neighbourPath, neighbour);
    }
}

// The main thread, which mounts the city's file and lets it go, and has the city: its own reads are not under way, the simulation thread stands.
// A loader that still asks the old segment finds it closed: no such record. Until the rename the old file is whole, from then on the new one.
bool cSC4App::ReplaceCityFile(sc4::CityAside& next) {
    cRZString before;
    city_->GetCitySaveFilePath(before);
    const double start = platform::PerfNowMs();
    UnregisterCityDBSegment();
    const double closed = platform::PerfNowMs();
    const bool renamed = std::strcmp(before.ToChar(), next.file.ToChar()) != 0;   // ... since: no other city's file is ever replaced
    const bool success = next.written.Strlen() != 0 &&
                         (renamed ? cRZFile::RenameNoReplace(next.written, next.file) : cRZFile::RenameReplacing(next.written, next.file));
    if (success) {
        next.written = cRZString();
        city_->SetCitySaveFilePath(next.file);
        // ... and the region's record of it, which names the file that is there (SaveCityTo put the old name back)
        if (regionalCity_ && regionalCity_->get()) regionalCity_->get()->SetCitySaveFilePath(next.file);
        if (renamed && cRZFile::FileExists(before)) cRZFile::Remove(before);
    }
    const double placed = platform::PerfNowMs();
    RegisterCityDBSegment(success ? next.file : before);
    platform::PerfNote("city: save: the old file closed in %.1f ms, replaced in %.1f ms, the new one opened in %.1f ms", closed - start, placed - closed, platform::PerfNowMs() - placed);
    if (std::getenv("SC4_DEBUG")) std::printf("save: %s put in its place: %s\n", next.file.ToChar(), success ? "done" : "FAILED");
    return success;
}

bool cSC4App::PutCityInPlace(sc4::CityAside& next) {
    const platform::CityExclusive whole("save");
    if (!city_ || !ReplaceCityFile(next)) return false;
    city_->SetCityNameChanged(false);
    picturesOld_ = picturesOld_ || next.oldPictures;
    WriteNeighbours();
    return true;
}

// The city goes and was not saved with new pictures: those of its file are drawn now, as the city is now, for the saved one is no more. All else in
// the file stays, and it stays whole: they go into a copy, which then takes its place. If that fails, the old ones stay.
void cSC4App::DrawOldPictures() {
    const platform::CityExclusive whole("leave");
    platform::PerfScope lap("city: the region's pictures drawn anew");
    sc4::cSC4AutoGamePause pause(false, true, true, true);
    BusyScope busy(cityHooks_);
    picturesOld_ = false;
    sc4::CityAside next;
    city_->GetCitySaveFilePath(next.file);
    next.written = AsideName(next.file);
    auto* rawSegment = new sc4::cSC4DBSegment();
    cIGZPersistDBSegment* segment = rawSegment->AsIGZPersistDBSegment();
    segment->AddRef();
    bool drawn = false;
    if (cRZFile::Copy(next.file, next.written, true) && segment->Init() && segment->SetPath(next.written) && segment->Open(true, true)) {
        cRZAutoRefCount<cRZString> written(new cRZString(next.written)), file(new cRZString(next.file));
        const sc4::RegionPicturesOfClosingCity closing(segment);
        SendSaveMessage(kSaveStartedMessage, segment, written.get(), file.get(), sc4::SavePictures::Drawn);   // who hears it writes them
        SendSaveMessage(kSaveFinishedMessage, segment, written.get(), file.get(), sc4::SavePictures::Drawn);
        drawn = segment->Close() && cRZFile::FlushToDisk(next.written.ToChar());
    }
    segment->Shutdown();
    segment->Release();
    if (drawn) ReplaceCityFile(next);
}

// The segment the city file is mounted as: <path> opened read-only, kept in +0x7a8 and registered at the back of the
// resource manager's segment list. Its reference is held by citySegment_.
void cSC4App::RegisterCityDBSegment(const cRZString& path) {
    auto* rawSegment = new sc4::cSC4DBSegment();
    cIGZPersistDBSegment* segment = rawSegment->AsIGZPersistDBSegment();
    segment->AddRef();
    segment->Init();
    segment->SetPath(path);
    if (!segment->Open(true, false)) {
        segment->Shutdown();
    } else {
        citySegment_ = segment;
        segment->AddRef();
        if (SL::spRM) SL::spRM->RegisterDBSegmentBack(*segment);
    }
    segment->Release();
}

// ---- obliterating a city -------------------------------------------------------------------------------------------

// Saves an empty ("obliterated") city over the city's file: the camera position is kept across the close, the city is
// partially closed, the old file is removed, a new empty city is created with a temporary segment parked in +0x670,
// saved to the old path and the segment is dropped. Returns false only when no temporary path could be made.
bool cSC4App::DoCityObliteration() {
    const platform::CityExclusive whole("obliterate");
    if (city_ && cityHooks_.playersSave) cityHooks_.playersSave(true);
    BusyScope busy(cityHooks_);
    bool result = false;
    cRZString tempPath;
    if (cRZFile::MakeTempPathName(tempPath, nullptr)) {
        result = true;
        SaveCityForObliteration(tempPath);
    }

    int zoom = 0, rotation = 0;
    if (SL::spViewUtilities && cityHooks_.viewZoomAndRotation) cityHooks_.viewZoomAndRotation(zoom, rotation);

    cRZString previousPath;
    if (city_) {
        city_->GetCitySaveFilePath(previousPath);
        city_->SetEstablished(false);
    }
    PartialCloseCity();
    if (previousPath.Strlen() != 0) cRZFile::Remove(previousPath);

    auto* rawSegment = new sc4::cSC4DBSegment();
    cIGZPersistDBSegment* segment = rawSegment->AsIGZPersistDBSegment();
    segment->AddRef();
    if (segment->Init()) {
        segment->SetPath(tempPath);
        if (segment->Open(true, false)) {
            obliterationSegment_ = segment;
            NewCity();
            if (city_) {
                city_->SetEstablished(false);
                city_->SetCitySaveFilePath(previousPath);
            }
            obliterationSegment_ = nullptr;
            segment->Close();
            if (city_) SaveCity(previousPath, false);
        }
    }
    if (SL::spView3D && cityHooks_.setViewZoomAndRotation) cityHooks_.setViewZoomAndRotation(zoom, rotation);
    segment->Shutdown();
    segment->Release();
    cRZFile::Remove(tempPath);
    return result;
}

// The city object writes its empty state into <path> (opened for writing); the game is paused and the input queue
// flushed around it. Always answers true.
bool cSC4App::SaveCityForObliteration(const cRZString& path) {
    sc4::cSC4AutoFlushInputMessageQueue flush(1000);
    sc4::cSC4AutoGamePause pause(false, true, true, true);
    auto* rawSegment = new sc4::cSC4DBSegment();
    cIGZPersistDBSegment* segment = rawSegment->AsIGZPersistDBSegment();
    segment->AddRef();
    if (segment->Init()) {
        segment->SetPath(path);
        if (segment->Open(false, true)) {
            if (city_) city_->SaveObliterated(segment);
            segment->Close();
        }
        segment->Shutdown();
    }
    segment->Release();
    return true;
}
