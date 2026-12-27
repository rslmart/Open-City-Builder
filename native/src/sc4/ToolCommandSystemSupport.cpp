// cGZToolCommandSystemSupport (GOG Windows: ctor 0x005c5090, Init 0x005c45a0, Shutdown 0x005c4680, DoMessage 0x005c5380,
// ImplementGUIDragOperation 0x005c4740) and SC4CellRegion<long>::AddRect (0x005c5140).
#include "sc4/CommandSystemSupport.h"

#include <algorithm>

#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "gz/GZCOMDirector.h"
#include "gz/cIGZFrameWork.h"
#include "platform/ToolEvents.h"
#include "rz/cRZVariant.h"
#include "sc4/ServiceLocator.h"

namespace sc4 {

namespace {

IToolCommandSupportHost* g_toolHost = nullptr;

enum : std::uint32_t {
    kPlaceNetwork = 0xcbade58e, kPlaceNetworkIntersection = 0x2badf573, kPlaceLot = 0x2bb48d26, kPlaceZone = 0xebb48d31,
    kDemolish = 0x2bb48d41, kGetViewTarget = 0x0bb9853c, kSetViewTarget = 0x8bb756a4,
};

struct CommandName {
    std::uint32_t id;
    const char* name;
};
constexpr CommandName kCommands[] = {
    {0xcbade58e, "PlaceNetwork"}, {0x2badf573, "PlaceNetworkIntersection"}, {0x2bb48d26, "PlaceLot"},
    {0xebb48d31, "PlaceZone"},       {0x2bb48d41, "Demolish"},       {0x0bb9853c, "GetViewTarget"},
    {0x8bb756a4, "SetViewTarget"},
};

cIGZVariant& Parameter(cIGZCommandParameterSet* set, std::uint32_t id) { return (*set)[id]; }
std::int32_t Sint32(cIGZCommandParameterSet* set, std::uint32_t id) { return Parameter(set, id).GetValSint32(); }
// fild of a 32-bit value the original treats as unsigned (the 2^32 correction for a negative one)
float UnsignedToFloat(std::uint32_t value) { return float(value); }

cIGZCommandServer* FrameworkCommandServer() {
    cIGZCommandServer* server = nullptr;
    if (cIGZFrameWork* framework = RZGetFramework())
        framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, reinterpret_cast<void**>(&server));
    return server;
}

// The cell rectangles of a Demolish / PlaceZone command: the first four parameters from `first` make the region,
// then each further four (x0 z0 x1 z1) is added while x1 > x0 and z1 > z0, up to parameter 0x40.
SC4CellRegion<int> CommandRegion(cIGZCommandParameterSet* in, std::uint32_t first, std::uint32_t limit) {
    SC4Rect<int> rect{Sint32(in, first), Sint32(in, first + 1), Sint32(in, first + 2), Sint32(in, first + 3)};
    SC4CellRegion<int> region = SC4CellRegion<int>::Make(rect, true);
    for (std::uint32_t at = first + 4; at < limit; at += 4) {
        const SC4Rect<int> more{Sint32(in, at), Sint32(in, at + 1), Sint32(in, at + 2), Sint32(in, at + 3)};
        if (!(more.x1 > more.x0 && more.z1 > more.z0)) break;
        AddRectToCellRegion(region, more, true);
    }
    return region;
}

cRZVariant Sint64Value(std::int64_t v) { cRZVariant value; value.SetValSint64(v); return value; }
cRZVariant Sint32Value(std::int32_t v) { cRZVariant value; value.SetValSint32(v); return value; }

}  // namespace

void SetToolCommandSupportHost(IToolCommandSupportHost* host) { g_toolHost = host; }
IToolCommandSupportHost* ToolCommandSupportHost() { return g_toolHost; }

void AddRectToCellRegion(SC4CellRegion<int>& region, const SC4Rect<int>& rect, bool value) {
    const SC4Rect<int> old = region.bounds;
    const SC4Rect<int> grown{std::min(old.x0, rect.x0), std::min(old.z0, rect.z0), std::max(old.x1, rect.x1),
                             std::max(old.z1, rect.z1)};
    if (grown.x0 != old.x0 || grown.z0 != old.z0 || grown.x1 != old.x1 || grown.z1 != old.z1) {
        SC4CellRegion<int> bigger;
        bigger.bounds = grown;
        bigger.Reset(std::uint32_t(grown.x1 - grown.x0 + 1), std::uint32_t(grown.z1 - grown.z0 + 1), false);
        for (int x = old.x0; x <= old.x1; ++x)
            for (int z = old.z0; z <= old.z1; ++z)
                if (region.Test(x, z)) bigger.SetBit(x, z);
        region = std::move(bigger);
    }
    for (int x = rect.x0; x <= rect.x1; ++x)
        for (int z = rect.z0; z <= rect.z1; ++z) {
            if (value) region.SetBit(x, z);
            else region.ClearBit(x, z);
        }
}

cGZToolCommandSystemSupport::cGZToolCommandSystemSupport() {
    for (const CommandName& command : kCommands) AddNotificationType(command.id);
}

bool cGZToolCommandSystemSupport::Init() {
    if (initialized_) return true;
    initialized_ = true;
    AddAllNotifications();
    if (cIGZCommandServer* server = FrameworkCommandServer()) {
        for (const CommandName& command : kCommands) server->RegisterCommand(command.id, command.name, nullptr);
        server->Release();
    }
    return true;
}

bool cGZToolCommandSystemSupport::Shutdown() {
    if (!initialized_) return true;
    initialized_ = false;
    if (cIGZCommandServer* server = FrameworkCommandServer()) {
        for (const CommandName& command : kCommands) server->UnregisterCommand(command.id);
        server->Release();
    }
    RemoveAllNotifications();
    return true;
}

void cGZToolCommandSystemSupport::ImplementGUIDragOperation(int x0, int z0, int x1, int z1) {
    IToolCommandSupportHost* host = g_toolHost;
    auto* commands = static_cast<cIGZCommandServer*>(SL::spCommandServer);
    if (!host || !commands || !host->HasTerrain() || !host->HasViewUtilities()) return;
    float target[3];
    if (!host->GetViewTarget(target)) return;   // the camera control must be there
    commands->ExecuteCommand("GZWinEnableUserInput 0", 0xffffffff, nullptr);
    float point[3];
    point[0] = (float(x0) + 0.5f) * 16.0f;
    point[2] = (float(z0) + 0.5f) * 16.0f;
    point[1] = host->TerrainAltitude(point[0], point[2]);
    host->SetViewTarget(point);
    host->ProjectPointToViewport(point);
    commands->ExecuteCommandFormatted("GZWinMoveCursorToPosition %d %d 200 true", nullptr, int(point[0]), int(point[1]));
    commands->ExecuteCommand("GZWinGenerateInputEvent cursorKey down left", 0xffffffff, nullptr);
    point[0] = (float(x1) + 0.5f) * 16.0f;
    point[2] = (float(z1) + 0.5f) * 16.0f;
    point[1] = host->TerrainAltitude(point[0], point[2]);
    host->ProjectPointToViewport(point);
    commands->ExecuteCommandFormatted("GZWinMoveCursorToPosition %d %d 200 true", nullptr, int(point[0]), int(point[1]));
    commands->ExecuteCommand("GZWinGenerateInputEvent cursorKey up left", 0xffffffff, nullptr);
    commands->ExecuteCommand("GZWinEnableUserInput 1", 0xffffffff, nullptr);
}

bool cGZToolCommandSystemSupport::DoMessage(cIGZMessage2* message) {
    const std::uint32_t type = message->GetType();
    auto* standard = static_cast<cIGZMessage2Standard*>(message);
    auto* in = static_cast<cIGZCommandParameterSet*>(standard->GetVoid1());
    auto* out = static_cast<cIGZCommandParameterSet*>(standard->GetVoid2());
    IToolCommandSupportHost* host = g_toolHost;
    switch (type) {
    case kPlaceLot: {
        bool placed = false;
        if (host && host->CityOpen()) {
            const std::uint32_t id = Parameter(in, 0).GetValUint32();
            if (id != 0 && host->LotConfigurationExists(id)) {
                const float position[3] = {UnsignedToFloat(Parameter(in, 1).GetValUint32() << 4), 0.0f,
                                           UnsignedToFloat(Parameter(in, 2).GetValUint32() << 4)};
                const bool playEffects = Parameter(in, 4).GetValBool();
                Parameter(in, 5).GetValBool();   // read and unused
                // North, East and South are compared and their answers dropped; only West counts (facing 0), any other
                // value is read as a number
                in->CompareParameterString(3, "North", false);
                in->CompareParameterString(3, "East", false);
                in->CompareParameterString(3, "South", false);
                const int facing = in->CompareParameterString(3, "West", false) ? 0 : Sint32(in, 3);
                placed = host->PlaceLot(id, position, facing, playEffects);
            }
        }
        if (!placed) out->SetStatusParameterValue(2);
        return true;
    }
    case kPlaceNetworkIntersection:
        // the parameters are read and nothing is placed: the command always fails
        if (Parameter(in, 0).GetValUint32() != 0) {
            Sint32(in, 4); Sint32(in, 3); Sint32(in, 2); Sint32(in, 1);
            Parameter(in, 5).GetValBool();
        }
        out->SetStatusParameterValue(2);
        return true;
    case kGetViewTarget: {
        float target[3];
        if (!host || !host->CityOpen() || !host->HasTerrain() || !host->GetViewTarget(target)) {
            out->SetStatusParameterValue(2);
            return true;
        }
        if (in->CompareParameterString(0, "cell", false)) {
            out->SetParameter(0, Sint32Value(std::int32_t(target[0] * 0.0625f)));
            out->SetParameter(1, Sint32Value(std::int32_t(target[2] * 0.0625f)));
        } else {
            out->SetParameter(0, cRZVariant(target[0]));
            out->SetParameter(1, cRZVariant(target[1]));
            out->SetParameter(2, cRZVariant(target[2]));
        }
        return true;
    }
    case kDemolish: {
        bool done = false;
        if (host && host->CityOpen() && host->HasDemolition()) {
            const SC4CellRegion<int> region = CommandRegion(in, 0, 0x40);
            const int privilege = in->CompareParameterString(kGZAnyParameterID, "Sim", false) ? 0 : 1;
            std::uint32_t effect = in->CompareParameterString(kGZAnyParameterID, "None", false) ? 0 : 1;
            if (in->CompareParameterString(kGZAnyParameterID, "Explode", false)) effect = 2;
            std::int64_t cost = 0;
            done = host->DemolishRegion(region, privilege, effect, cost);
            if (done) out->SetParameter(0, Sint64Value(cost));
        }
        if (!done) out->SetStatusParameterValue(2);
        return true;
    }
    case kPlaceZone: {
        bool done = false;
        if (host && host->CityOpen() && host->HasZoneManager()) {
            const int zoneType = Sint32(in, 0);
            SC4CellRegion<int> region = CommandRegion(in, 1, 0x41);
            const bool checkTerrain = !in->CompareParameterString(kGZAnyParameterID, "Sim", false);
            std::int64_t cost = 0;
            done = host->PlaceZone(region, zoneType, checkTerrain, cost);
            if (done) out->SetParameter(0, Sint64Value(cost));
        }
        if (!done) out->SetStatusParameterValue(2);
        return true;
    }
    case kPlaceNetwork: {
        bool placed = false;
        if (host && host->CityOpen()) {
            static const char* const kWords[] = {"Road", "Rail", "Highway", "Street", "Pipe", "PowerLine", "Avenue", "Subway", "LightRail"};
            int networkType = -1;
            for (int i = 0; i < 9; ++i)
                if (networkType < 0 && in->CompareParameterString(0, kWords[i], false)) networkType = i;
            if (networkType < 0) networkType = Sint32(in, 0);
            if (networkType < 13) {   // a signed test: a negative number passes
                const int z1 = Sint32(in, 4), x1 = Sint32(in, 3), z0 = Sint32(in, 2), x0 = Sint32(in, 1);
                const bool drag = Parameter(in, 5).GetValBool();
                if (drag) {
                    struct Drag {
                        cGZToolCommandSystemSupport* self;
                        int x0, z0, x1, z1;
                    } context{this, x0, z0, x1, z1};
                    // the drag answers nothing: the command reports failure after it
                    // (port, simthread: it moves the mouse's pointer, so it is the main thread's, with the city)
                    platform::AskPlayer([host, networkType, context]() mutable {
                        host->WithNetworkUITool(std::uint32_t(networkType), [](void* raw) {
                            auto* d = static_cast<Drag*>(raw);
                            d->self->ImplementGUIDragOperation(d->x0, d->z0, d->x1, d->z1);
                        }, &context);
                        return true;
                    });
                } else {
                    placed = host->PlaceNetworkOccupants(std::uint32_t(networkType), x0, z0, x1, z1);
                }
            }
        }
        if (!placed) out->SetStatusParameterValue(2);
        return true;
    }
    case kSetViewTarget: {
        float position[3];
        bool moved = false;
        if (host && host->CityOpen() && host->HasTerrain() && host->GetViewTarget(position)) {
            if (in->CompareParameterString(0, "cell", false)) {
                position[0] = (UnsignedToFloat(Parameter(in, 1).GetValUint32()) + 0.5f) * 16.0f;
                position[2] = (UnsignedToFloat(Parameter(in, 2).GetValUint32()) + 0.5f) * 16.0f;
                position[1] = host->TerrainAltitude(position[0], position[2]);
            } else {
                position[0] = Parameter(in, 1).GetValFloat32();
                position[1] = Parameter(in, 2).GetValFloat32();
                position[2] = Parameter(in, 3).GetValFloat32();
                if (position[1] < 0.0f) position[1] = host->TerrainAltitude(position[0], position[2]);   // only below 0
            }
            moved = host->SetViewTarget(position);
        }
        if (!moved) out->SetStatusParameterValue(2);
        return true;
    }
    default:
        return true;
    }
}

}  // namespace sc4
