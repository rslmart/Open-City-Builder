// NativeLuaExtensions — what _SC4LuaExtensions.dll adds to the game's Lua, written natively (phase 11c), switched on by
// the DLL in a Plugins folder (sc4/DllMods.h). Reference for each function (read, never copied): sc4-lua-extensions
// (LGPL-3.0) and its Lua declarations (dat/null45_lua_extensions.lua, shipped in the player's SC4LuaExtensions.dat):
//  - dbpf.get_cohort_property_value / get_exemplar_property_value / resource_exists;
//  - game.execute_cheat (with the DLL's blocked cheats and commands), game.pause, game.resume;
//  - sc4game.budget.get_department_total_expense / _income (the Colossus Addon Mod's gambling rewards call these);
//  - sc4game.city, sc4game.camera, sc4game.language as game-data registry tables;
//  - print to the log (Maxis' own debug lines hidden unless the ShowMaxisLuaDebugText cheat), Lua script errors always
//    logged, package script chunks named by their TGI;
//  - print and hex2dec in the Lua script server's test scripts.
// The functions are registered when the advisor package script 0x4a5e8ef6 / 0xae36ed6a has compiled (the DLL's script
// compilation callback), or when the city opens if that script never ran.
#include "app/NativeLuaExtensions.h"

#include <charconv>
#include <functional>
#include <utility>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>

#include "app/NativeCity.h"
#include "app/NativeGameData.h"
#include "gz/CheatCodeManager.h"
#include "gz/CommandParameterSet.h"
#include "gz/CommandServer.h"
#include "gz/LuaScriptServer.h"
#include "rz/cRZMessage2Standard.h"
#include "sc4/AdvisorSystem.h"
#include "sc4/Render3D.h"
#include "gz/RZServices.h"
#include "gz/cIGZPersistResourceManager.h"
#include "lua/ISCLua.h"
#include "lua/Lua5Thread.h"
#include "lua/RealLuaApi.h"
#include "lua/SCLuaInstance.h"
#include "lua/SCLuaScripts.h"
#include "platform/ToolEvents.h"
#include "rz/LanguageManager.h"
#include "rz/cRZString.h"
#include "rz/cRZVariant.h"
#include "sc4/BudgetSimulator.h"
#include "sc4/DllMods.h"
#include "sc4/Exemplar.h"
#include "sc4/GameDataRegistry.h"
#include "sc4/ServiceLocator.h"
#include "sc4/Simulator.h"
#include "sc4/ViewInputControlPlaceLot.h"
#include "sc4/cSC4City.h"
#include "sc4/cSTETerrain.h"

namespace native {
namespace {

using sc4::cISC4GameDataRegistry;
using sc4::EntryId;

constexpr std::uint32_t kTargetScriptGroup = 0x4a5e8ef6, kTargetScriptInstance = 0xae36ed6a;
constexpr std::uint32_t kShowMaxisLuaDebugTextCheat = 0x519e8a25, kHideMaxisLuaDebugTextCheat = 0x519e8a26;
constexpr std::uint32_t kStatusParameterId = 0x2b999d2b;
bool g_registered = false;   // this city's advisor scripts have the functions

bool On() { return DllModsOn().luaExtensions; }

cISCLua* LuaOf(lua_State* L) { return lua5::SCLuaFromState(L); }

// LuaHelper::GetNumber: a number in range of T (SafeCast: whole part, range checked); a uint32 may also be a hex string of an
// even number of digits, with or without 0x.
bool ParseHex(std::string_view text, std::uint32_t& out) {
    if (text.empty() || text.size() % 2 != 0) return false;
    if (text.size() > 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) text.remove_prefix(2);
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), out, 16);
    return error == std::errc() && end == text.data() + text.size();
}
template <class T> bool InRange(double number, T& out) {
    if constexpr (std::is_floating_point_v<T>) {
        out = static_cast<T>(number);
        return true;
    } else {
        if (!(number >= static_cast<double>(std::numeric_limits<T>::min()) && number <= static_cast<double>(std::numeric_limits<T>::max())))
            return false;
        out = static_cast<T>(number);
        return true;
    }
}
template <class T> bool GetNumber(cISCLua* lua, int index, T& out) {
    if (lua->IsNumber(index)) return InRange(lua->ToNumber(index), out);
    if constexpr (std::is_same_v<T, std::uint32_t>)
        if (lua->IsString(index)) return ParseHex(std::string_view(lua->ToString(index), lua->Strlen(index)), out);
    return false;
}
template <class T> bool GetNumber(cIGZCommandParameterSet* set, std::uint32_t index, T& out) {
    const cIGZVariant* value = set ? set->GetParameter(index) : nullptr;
    double number = 0.0;
    return value && value->GetValFloat64(number) && InRange(number, out);
}
bool GetString(cIGZCommandParameterSet* set, std::uint32_t index, cRZString& out) {
    const cIGZVariant* value = set ? set->GetParameter(index) : nullptr;
    return value && value->GetValString(out);
}
template <class T> void SetValue(cIGZCommandParameterSet* set, std::uint32_t index, T value) {
    if (!set) return;
    cRZVariant variant;
    if constexpr (std::is_same_v<T, bool>) variant.SetValBool(value);
    else if constexpr (std::is_same_v<T, std::int32_t>) variant.SetValSint32(value);
    else if constexpr (std::is_same_v<T, std::uint32_t>) variant.SetValUint32(value);
    else if constexpr (std::is_same_v<T, float>) variant.SetValFloat32(value);
    else if constexpr (std::is_same_v<T, double>) variant.SetValFloat64(value);
    else variant.SetValString(value);
    set->SetParameter(index, variant);
}

// LuaHelper::SetResultFromIGZVariant: a number, a boolean, an array (a one-element array is its element) or the text form.
template <class T> void PushArray(cISCLua* lua, const T* values, std::uint32_t count) {
    auto push = [&](T value) {
        if constexpr (std::is_same_v<T, bool>) lua->PushBoolean(value);
        else lua->PushNumber(static_cast<double>(value));
    };
    if (count == 1) {
        push(values[0]);
        return;
    }
    lua->NewTable();
    for (std::uint32_t i = 0; i < count; ++i) {
        push(values[i]);
        lua->RawSetI(-2, static_cast<int>(i + 1));
    }
}
void PushVariant(cISCLua* lua, const cIGZVariant* v) {
    const std::uint16_t type = v->GetType();
    const bool array = (type & cIGZVariant::kTypeArrayFlag) != 0;
    const std::uint32_t n = v->GetCount();
    switch (type & 0x7fff) {
        case cIGZVariant::kTypeBool: array ? PushArray(lua, v->RefBool(), n) : lua->PushBoolean(v->GetValBool()); return;
        case cIGZVariant::kTypeUint8: array ? PushArray(lua, v->RefUint8(), n) : lua->PushNumber(v->GetValUint8()); return;
        case cIGZVariant::kTypeSint8: array ? PushArray(lua, v->RefSint8(), n) : lua->PushNumber(v->GetValSint8()); return;
        case cIGZVariant::kTypeUint16: array ? PushArray(lua, v->RefUint16(), n) : lua->PushNumber(v->GetValUint16()); return;
        case cIGZVariant::kTypeSint16: array ? PushArray(lua, v->RefSint16(), n) : lua->PushNumber(v->GetValSint16()); return;
        case cIGZVariant::kTypeUint32: array ? PushArray(lua, v->RefUint32(), n) : lua->PushNumber(v->GetValUint32()); return;
        case cIGZVariant::kTypeSint32: array ? PushArray(lua, v->RefSint32(), n) : lua->PushNumber(v->GetValSint32()); return;
        case cIGZVariant::kTypeUint64: array ? PushArray(lua, v->RefUint64(), n) : lua->PushNumber(static_cast<double>(v->GetValUint64())); return;
        case cIGZVariant::kTypeSint64: array ? PushArray(lua, v->RefSint64(), n) : lua->PushNumber(static_cast<double>(v->GetValSint64())); return;
        case cIGZVariant::kTypeFloat32: array ? PushArray(lua, v->RefFloat32(), n) : lua->PushNumber(v->GetValFloat32()); return;
        case cIGZVariant::kTypeFloat64: array ? PushArray(lua, v->RefFloat64(), n) : lua->PushNumber(v->GetValFloat64()); return;
        default: {
            cRZString text;
            v->GetValString(text);
            lua->PushLString(text.Data(), static_cast<int>(text.Strlen()));
            return;
        }
    }
}

// LuaHelper::SetResultFromIGZCommandParameterSet: no output = nil, the status alone = a boolean (0 = true), one value = the
// value, more = an array of them (the status left out). The DLL's array path writes into the slot below without making
// the table first; the table is made here, as its documentation describes.
void PushParameters(cISCLua* lua, cIGZCommandParameterSet* set) {
    std::uint32_t count = set ? set->GetParameterCount() : 0;
    if (count == 0) {
        lua->PushNil();
        return;
    }
    if (count == 1) {
        const std::uint32_t id = set->GetFirstParameterID();
        const cIGZVariant* value = set->GetParameter(id);
        if (id == kStatusParameterId) lua->PushBoolean(value && value->GetValSint32() == 0);
        else if (value) PushVariant(lua, value);
        else lua->PushNil();
        return;
    }
    set->RemoveParameter(kStatusParameterId);
    count = set->GetParameterCount();
    if (count == 1) {
        PushVariant(lua, set->GetParameter(set->GetFirstParameterID()));
        return;
    }
    lua->NewTable();
    int index = 1;
    for (std::uint32_t id = set->GetFirstParameterID(); id != 0xffffffffu; id = set->GetNextParameterID(id)) {
        PushVariant(lua, set->GetParameter(id));
        lua->RawSetI(-2, index++);
    }
}

cIGZCommandServer* CommandServer() { return static_cast<cIGZCommandServer*>(SL::spCommandServer); }
cGZCheatCodeManager* Cheats() { return dynamic_cast<cGZCheatCodeManager*>(SL::spCCM); }

struct ParameterSet {
    cIGZCommandParameterSet* set = nullptr;
    ParameterSet() { if (cIGZCommandServer* server = CommandServer()) server->CreateCommandParameterSet(&set); }
    ~ParameterSet() { if (set) set->Release(); }
    explicit operator bool() const { return set != nullptr; }
};

// ---- dbpf ------------------------------------------------------------------------------------------------------------
int PropertyValue(lua_State* L, std::uint32_t type, std::uint32_t iid, const char* function, const char* what) {
    cISCLua* lua = LuaOf(L);
    if (!lua) return 0;
    std::uint32_t group = 0, instance = 0, property = 0;
    if (lua->GetTop() != 3) {
        std::fprintf(stderr, "Lua extensions: dbpf.%s: Requires 3 parameters.\n", function);
    } else if (!GetNumber(lua, 1, group) || !GetNumber(lua, 2, instance) || !GetNumber(lua, 3, property)) {
        std::fprintf(stderr, "Lua extensions: dbpf.%s: Failed to read the %s id number.\n", function,
                     !GetNumber(lua, 1, group) ? "group" : !GetNumber(lua, 2, instance) ? "instance" : "property");
    } else {
        void* raw = nullptr;
        if (SL::spRM && SL::spRM->GetResource(cGZPersistResourceKey{type, group, instance}, iid, &raw, 0, nullptr) && raw) {
            // the exemplar and the cohort share the resource object: both views carry AsISCPropertyHolder
            auto* exemplar = static_cast<sc4::cISCResExemplar*>(raw);
            const sc4::cISCProperty* p = exemplar->AsISCPropertyHolder()->GetProperty(property);
            const cIGZVariant* value = p ? p->GetPropertyValue() : nullptr;
            if (value) PushVariant(lua, value);
            else {
                std::fprintf(stderr, "Lua extensions: dbpf.%s: Failed to read property 0x%08X in %s 0x%08X, 0x%08X, 0x%08X\n", function,
                             property, what, type, group, instance);
                lua->PushNil();
            }
            exemplar->Release();
            return 1;
        }
        std::fprintf(stderr, "Lua extensions: dbpf.%s: Failed to open %s 0x%08X, 0x%08X, 0x%08X\n", function, what, type, group, instance);
    }
    lua->PushNil();
    return 1;
}
int get_cohort_property_value(lua_State* L) {
    return PropertyValue(L, 0x05342861, sc4::kGZIID_cISCResExemplarCohort, "get_cohort_property_value", "cohort");
}
int get_exemplar_property_value(lua_State* L) {
    return PropertyValue(L, 0x6534284a, 0xa52160f5, "get_exemplar_property_value", "exemplar");
}
int resource_exists(lua_State* L) {
    cISCLua* lua = LuaOf(L);
    if (!lua) return 0;
    cGZPersistResourceKey key{};
    if (lua->GetTop() == 3 && GetNumber(lua, 1, key.type) && GetNumber(lua, 2, key.group) && GetNumber(lua, 3, key.instance) && SL::spRM)
        lua->PushBoolean(SL::spRM->TestForKey(key));
    else
        lua->PushNil();
    return 1;
}

// ---- game ------------------------------------------------------------------------------------------------------------
// The cheats and commands a script may not run (the DLL's lists): ones that show UI, crash, touch files or the registry,
// drive the UI, save or quit.
constexpr std::uint32_t kBlockedCheats[] = {0x4ac096ca, 0x4ac096c6, 0x88f3d4bb, 0x88f3d4bc, 0x4ab569c9, 0x8929e68e,
                                            0x0bfd8064, 0x6976afa0, 0xcbf31943, 0x2b60e45b, 0x8b6d4f8d, 0x2ab5c431};
constexpr std::uint32_t kBlockedCommands[] = {
    0x0bc24f90, 0x6bbc0dad, 0xabac26b5, 0xabac067c, 0xcbb17c11, 0xcbb17c12, 0x4bb17c4d, 0x2bb17c4e, 0xabb17c74, 0x6bb9bbe3,
    0xcbac32f4, 0xebac3957, 0x0bb5c013, 0x6bce8ae6, 0x2bb48d41, 0x4ba12cee, 0x8ba12cf2, 0xcba12cfa, 0xabb17c0e, 0xebb151d7,
    0x4ba6c540, 0xabb151c8, 0x2ba12da6, 0x8ba12d0f, 0xcab22c64, 0xabb5eaeb, 0x6a935e36, 0x6a935e37, 0x6a935e39, 0x6a935e3c};
template <std::size_t N> bool Contains(const std::uint32_t (&list)[N], std::uint32_t id) {
    for (std::uint32_t entry : list) if (entry == id) return true;
    return false;
}

int execute_cheat(lua_State* L) {
    cISCLua* lua = LuaOf(L);
    if (!lua) return 0;
    if (lua->GetTop() != 1 || !lua->IsString(-1) || lua->Strlen(-1) == 0) {
        lua->PushNil();
        return 1;
    }
    const cRZString text(lua->ToString(-1));
    cGZCheatCodeManager* cheats = Cheats();
    if (!cheats) {
        lua->PushNil();
        return 1;
    }
    std::uint32_t id = 0;
    if (cheats->DoesCheatCodeMatch(text, id)) {
        if (Contains(kBlockedCheats, id)) {
            lua->PushNil();
        } else {
            // Port (simthread): as from the cheat box, on the main thread with the city, for a cheat may open a window or change a tool.
            platform::AskPlayer([cheats, text, id] { return cheats->SendCheatNotifications(text, id); });
            lua->PushBoolean(true);
        }
        return 1;
    }
    if (!cheats->GetCheatCodesEnabled()) {
        lua->PushNil();
        return 1;
    }
    // not a cheat: a command
    cIGZCommandServer* server = CommandServer();
    std::uint32_t command = 0;
    cIGZCommandParameterSet* input = nullptr;
    bool ran = false;
    ParameterSet output;
    if (server && server->ConvertStringToCommand(text.ToChar(), text.Strlen(), command, input)) {
        if (!Contains(kBlockedCommands, command) && output) {
            server->ExecuteCommand(command, input, output.set);
            ran = true;
        }
        if (input) input->Release();
    }
    if (ran) PushParameters(lua, output.set);
    else lua->PushNil();
    return 1;
}
int pause(lua_State*) {
    if (sc4::cSC4Simulator* simulator = CitySimulatorObject(); simulator && !simulator->IsPaused()) simulator->Pause();
    return 0;
}
int resume(lua_State*) {
    if (sc4::cSC4Simulator* simulator = CitySimulatorObject(); simulator && simulator->IsPaused()) simulator->Resume();
    return 0;
}

// ---- sc4game.budget --------------------------------------------------------------------------------------------------
sc4::cSC4BudgetSimulator* Budget() {
    sc4::cSC4City* city = HostCity();
    cIGZUnknown* object = city ? city->GetComponent(sc4::CityComponent::BudgetSimulator) : nullptr;
    return object ? dynamic_cast<sc4::cSC4BudgetSimulator*>(object) : nullptr;
}
int DepartmentTotal(lua_State* L, bool income) {
    cISCLua* lua = LuaOf(L);
    if (!lua) return 0;
    std::int64_t total = 0;
    std::uint32_t id = 0;
    if (lua->GetTop() == 1 && GetNumber(lua, -1, id))
        if (sc4::cSC4BudgetSimulator* budget = Budget())
            if (sc4::cSC4DepartmentBudget* department = budget->GetDepartmentBudget(id))
                total = income ? department->GetTotalIncome() : department->GetTotalExpenses();
    lua->PushNumber(static_cast<double>(total));
    return 1;
}
int get_department_total_expense(lua_State* L) { return DepartmentTotal(L, false); }
int get_department_total_income(lua_State* L) { return DepartmentTotal(L, true); }

// ---- registration into Lua tables -----------------------------------------------------------------------------------
struct Function { const char* name; cISCLua::CFunction fn; };

// LuaFunctionRegistration::RegisterFunctionRaw: the table on top of the stack gets the function under its name.
void RegisterRaw(cISCLua* lua, const Function& f) {
    lua->Register(f.fn, "_temp_");
    lua->PushString(f.name);
    lua->GetGlobal("_temp_");
    lua->SetTable(-3);
}

// Into the global table `table` (the DLL's RegisterFunctions); it must exist (SC4LuaExtensions.dat makes dbpf).
void RegisterInGlobal(cISCLua* lua, const char* table, const Function* functions, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        const int top = lua->GetTop();
        lua->GetGlobal(table);
        if (lua->IsTable(-1)) RegisterRaw(lua, functions[i]);
        else std::fprintf(stderr, "Lua extensions: failed to register %s.%s: is SC4LuaExtensions.dat in the plugins folder?\n", table, functions[i].name);
        lua->SetTop(top);
    }
}

// Into sc4game.NAME (SC4GameTableSCLuaBase::Register).
void RegisterInSc4game(cISCLua* lua, const char* table, const Function* functions, std::size_t count) {
    const int top = lua->GetTop();
    lua->GetGlobal("sc4game");
    if (lua->IsTable(-1)) {
        lua->PushString(table);
        lua->GetTable(-2);
        if (lua->IsTable(-1)) for (std::size_t i = 0; i < count; ++i) RegisterRaw(lua, functions[i]);
        else std::fprintf(stderr, "Lua extensions: the sc4game.%s field is not a table\n", table);
    } else {
        std::fprintf(stderr, "Lua extensions: the sc4game global is not a table\n");
    }
    lua->SetTop(top);
}

// ---- sc4game.city / camera / language (game-data registry commands) -------------------------------------------------
using Command = bool (*)(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out);
struct RegistryFunction { const char* name; Command fn; };

sc4::cSC4City* City() { return HostCity(); }

bool GetCityName(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    cRZString name;
    if (sc4::cSC4City* city = City()) city->GetCityName(name);
    SetValue<const cIGZString&>(out, 1, name);
    return true;
}
bool SetCityName(cIGZCommandParameterSet* in, cIGZCommandParameterSet*) {
    cRZString name;
    if (sc4::cSC4City* city = City(); city && GetString(in, 0, name) && name.Strlen() > 0) city->SetCityName(name);
    return true;
}
bool GetMayorName(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    cRZString name;
    if (sc4::cSC4City* city = City()) city->GetMayorName(name);
    SetValue<const cIGZString&>(out, 1, name);
    return true;
}
bool SetMayorName(cIGZCommandParameterSet* in, cIGZCommandParameterSet*) {
    cRZString name;
    if (sc4::cSC4City* city = City(); city && GetString(in, 0, name) && name.Strlen() > 0) city->SetMayorName(name);
    return true;
}
// place_lot(x, z, orientation 0-3, lot exemplar[, building exemplar]): the plop tool's PlaceLot without effects.
bool PlaceLot(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    bool result = false;
    sc4::cSC4City* city = City();
    std::int32_t x = 0, z = 0, facing = 0;
    std::uint32_t lot = 0, building = 0;
    if (city && GetNumber(in, 0, x) && GetNumber(in, 1, z) && GetNumber(in, 2, facing) && GetNumber(in, 3, lot) &&
        city->CellIsInBounds(x, z) && facing >= 0 && facing <= 3 && lot != 0) {
        if (!GetNumber(in, 4, building)) building = 0;
        if (auto* terrain = dynamic_cast<sc4::cSTETerrain*>(SL::spTerrain)) {
            cS3DVector3 position{};
            city->CellCenterToPosition(x, z, position.x, position.z);
            position.y = terrain->GetAltitude(position.x, position.z);
            auto* tool = new sc4::cSC4ViewInputControlPlaceLot(0, lot, building, false);
            tool->AddRef();
            tool->Init();
            sc4::SC4Rect<int> rect{};
            result = tool->PlaceLot(position, facing, false, rect);
            tool->Shutdown();
            tool->Release();
        }
    }
    SetValue(out, 1, result);
    return true;
}
const RegistryFunction kCityFunctions[] = {
    {"get_city_name", &GetCityName}, {"set_city_name", &SetCityName}, {"get_mayor_name", &GetMayorName},
    {"set_mayor_name", &SetMayorName}, {"place_lot", &PlaceLot},
};

// The camera through the view's commands (GetViewTarget 0x0bb9853c, SetViewTarget 0x8bb756a4, rotate 0x6a935cc9 /
// 0x6a935ccc, TakeSnapshot 0x2bb17574), as the DLL calls them.
bool RunCommand(std::uint32_t id, const std::function<void(cIGZCommandParameterSet*)>& fill, cIGZCommandParameterSet** keep = nullptr) {
    cIGZCommandServer* server = CommandServer();
    ParameterSet in, out;
    if (!server || !in || !out) return false;
    fill(in.set);
    server->ExecuteCommand(id, in.set, out.set);
    if (keep) {
        *keep = out.set;
        out.set = nullptr;
    }
    return true;
}
bool GetCurrentCell(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    std::int32_t x = 0, z = 0;
    cIGZCommandParameterSet* result = nullptr;
    if (RunCommand(0x0bb9853c, [](cIGZCommandParameterSet* in) { SetValue<const cIGZString&>(in, 0, cRZString("cell")); }, &result)) {
        const cIGZVariant* vx = result->GetParameter(0);
        const cIGZVariant* vz = result->GetParameter(1);
        if (vx && vz) { x = vx->GetValSint32(); z = vz->GetValSint32(); }
        result->Release();
    }
    SetValue(out, 0, x);
    SetValue(out, 1, z);
    return true;
}
bool GetCurrentPosition(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    float p[3] = {};
    cIGZCommandParameterSet* result = nullptr;
    if (RunCommand(0x0bb9853c, [](cIGZCommandParameterSet* in) { SetValue<const cIGZString&>(in, 0, cRZString("position")); }, &result)) {
        const cIGZVariant* v[3] = {result->GetParameter(0), result->GetParameter(1), result->GetParameter(2)};
        if (v[0] && v[1] && v[2]) for (int i = 0; i < 3; ++i) p[i] = v[i]->GetValFloat32();
        result->Release();
    }
    for (std::uint32_t i = 0; i < 3; ++i) SetValue(out, i, p[i]);
    return true;
}
bool JumpToCell(cIGZCommandParameterSet* in, cIGZCommandParameterSet*) {
    std::uint32_t x = 0, z = 0;
    sc4::cSC4City* city = City();
    if (city && GetNumber(in, 0, x) && GetNumber(in, 1, z) && city->CellIsInBounds(static_cast<int>(x), static_cast<int>(z)))
        RunCommand(0x8bb756a4, [&](cIGZCommandParameterSet* p) {
            SetValue<const cIGZString&>(p, 0, cRZString("cell"));
            SetValue(p, 1, x);
            SetValue(p, 2, z);
        });
    return true;
}
bool JumpToPosition(cIGZCommandParameterSet* in, cIGZCommandParameterSet*) {
    float x = 0, y = 0, z = 0;
    sc4::cSC4City* city = City();
    if (city && GetNumber(in, 0, x) && GetNumber(in, 1, y) && GetNumber(in, 2, z) && city->LocationIsInBounds(x, z))
        RunCommand(0x8bb756a4, [&](cIGZCommandParameterSet* p) {
            SetValue<const cIGZString&>(p, 0, cRZString("position"));
            SetValue(p, 1, x);
            SetValue(p, 2, y);
            SetValue(p, 3, z);
        });
    return true;
}
bool RotateClockwise(cIGZCommandParameterSet*, cIGZCommandParameterSet*) {
    if (cIGZCommandServer* server = CommandServer()) server->ExecuteCommand(0x6a935cc9, nullptr, nullptr);
    return true;
}
bool RotateCounterClockwise(cIGZCommandParameterSet*, cIGZCommandParameterSet*) {
    if (cIGZCommandServer* server = CommandServer()) server->ExecuteCommand(0x6a935ccc, nullptr, nullptr);
    return true;
}
bool ViewportSize(std::uint32_t& width, std::uint32_t& height) {
    auto* renderer = SL::spRenderer ? static_cast<cISC43DRender*>(SL::spRenderer) : nullptr;
    if (!renderer) return false;
    renderer->GetViewportSize(width, height);
    return true;
}
// take_snapshot(path[, x, y, width, height]): the TakeSnapshot command over the whole view or an area inside it. (Port, simthread: true says that
// it was asked for.)
bool TakeSnapshot(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    bool result = false;
    cRZString path;
    std::uint32_t width = 0, height = 0;
    if (GetString(in, 0, path) && path.Strlen() > 0 && ViewportSize(width, height)) {
        std::uint32_t x = 0, y = 0, w = width, h = height;
        bool ok = in->GetParameterCount() == 1;
        if (!ok && GetNumber(in, 1, x) && GetNumber(in, 2, y) && GetNumber(in, 3, w) && GetNumber(in, 4, h))
            ok = x < width && y < height && w > 0 && h > 0 && std::uint64_t(x) + w <= width && std::uint64_t(y) + h <= height;
        cIGZCommandParameterSet* status = nullptr;
        if (ok && RunCommand(0x2bb17574, [&](cIGZCommandParameterSet* p) {
                SetValue<const cIGZString&>(p, 0, path);
                SetValue(p, 1, x);
                SetValue(p, 2, y);
                SetValue(p, 3, w);
                SetValue(p, 4, h);
            }, &status)) {
            const cIGZVariant* code = status->GetParameter(kStatusParameterId);
            result = code && code->GetValSint32() == 0;
            status->Release();
        }
    }
    SetValue(out, 1, result);
    return true;
}
const RegistryFunction kCameraFunctions[] = {
    {"get_current_cell", &GetCurrentCell}, {"get_current_position", &GetCurrentPosition}, {"jump_to_cell", &JumpToCell},
    {"jump_to_position", &JumpToPosition}, {"rotate_clockwise", &RotateClockwise},
    {"rotate_counter_clockwise", &RotateCounterClockwise}, {"take_snapshot", &TakeSnapshot},
};

// The language of the game (the language manager's utility 0), and the Simolean sign as the currency symbol.
cIGZLanguageUtility* Language() {
    cIGZLanguageManager* languages = RZ::LM();
    return languages ? languages->GetLanguageUtility(0) : nullptr;
}
const cRZString kCurrencySymbol("\xC2\xA7");

// FormatNumberString: with decimals, printf "%.{decimals + 1}f" through the language's number formatting; without, the
// rounded number formatted with "%.1f" and cut at the decimal separator.
cRZString FormatNumber(cIGZLanguageUtility* language, double value, std::uint32_t decimals) {
    cRZString result;
    cRZString text;
    if (decimals >= 1) {
        const cRZString format(("%." + std::to_string(decimals + 1) + "f").c_str());
        if (language->MakeFormattedNumberString(value, text, format) && text.Strlen() > 0) result = text;
        return result;
    }
    cRZString separator;
    if (language->MakeFormattedNumberString(std::round(value), text, cRZString("%.1f")) && text.Strlen() > 0 &&
        language->GetDecimalSeparator(separator)) {
        const std::string all(text.ToChar(), text.Strlen());
        const std::size_t at = all.rfind(std::string(separator.ToChar(), separator.Strlen()));
        if (at != std::string::npos && at > 0) result = cRZString(all.substr(0, at).c_str());
    }
    return result;
}
template <bool (cIGZLanguageUtility::*Ask)()> bool LanguageFlag(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    cIGZLanguageUtility* language = Language();
    SetValue(out, 1, language ? (language->*Ask)() : false);
    return true;
}
bool IsLeftHandDrive(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    cIGZLanguageUtility* language = Language();
    SetValue(out, 1, language ? language->GetLanguageRoadDrivingSide() == 0 : false);
    return true;
}
bool GetCurrencySymbol(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    SetValue<const cIGZString&>(out, 1, kCurrencySymbol);
    return true;
}
template <bool (cIGZLanguageUtility::*Ask)(cIGZString&), char Default>
bool Separator(cIGZCommandParameterSet*, cIGZCommandParameterSet* out) {
    cIGZLanguageUtility* language = Language();
    cRZString text;
    if (!language || !(language->*Ask)(text)) text = cRZString(std::string(1, Default).c_str());
    SetValue<const cIGZString&>(out, 1, text);
    return true;
}
bool GetDateString(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    cRZString result("Error");
    std::int32_t month = 0, day = 0, year = 0;
    cIGZLanguageUtility* language = Language();
    cRZString text;
    if (language && GetNumber(in, 0, month) && GetNumber(in, 1, day) && GetNumber(in, 2, year) &&
        language->MakeDateString(month, day, year, text, cIGZLanguageUtility::kDateNumeric))
        result = text;
    SetValue<const cIGZString&>(out, 1, result);
    return true;
}
bool GetMoneyString(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    cRZString result("Error");
    double number = 0.0;
    std::int64_t amount = 0;
    cIGZLanguageUtility* language = Language();
    cRZString text;
    if (language && GetNumber(in, 0, number) && InRange(std::round(number), amount) &&
        language->MakeMoneyString(amount, text, &kCurrencySymbol) && text.Strlen() > 0)
        result = text;
    SetValue<const cIGZString&>(out, 1, result);
    return true;
}
bool GetNumberString(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    cRZString result("Error");
    double number = 0.0;
    if (cIGZLanguageUtility* language = Language(); language && GetNumber(in, 0, number)) {
        cRZString text = FormatNumber(language, number, 0);
        if (text.Strlen() > 0) result = text;
    }
    SetValue<const cIGZString&>(out, 1, result);
    return true;
}
bool GetFormattedNumberString(cIGZCommandParameterSet* in, cIGZCommandParameterSet* out) {
    cRZString result("Error");
    double number = 0.0;
    std::uint32_t decimals = 0;
    if (cIGZLanguageUtility* language = Language(); language && GetNumber(in, 0, number) && GetNumber(in, 1, decimals)) {
        cRZString text = FormatNumber(language, number, decimals);
        if (text.Strlen() > 0) result = text;
    }
    SetValue<const cIGZString&>(out, 1, result);
    return true;
}
const RegistryFunction kLanguageFunctions[] = {
    {"is_left_hand_drive", &IsLeftHandDrive},
    {"are_first_and_last_names_reversed", &LanguageFlag<&cIGZLanguageUtility::AreFirstAndLastNamesReversed>},
    {"get_currency_symbol", &GetCurrencySymbol},
    {"does_currency_symbol_precede_amount", &LanguageFlag<&cIGZLanguageUtility::DoesCurrencySymbolPrecedeAmount>},
    {"is_space_between_currency_symbol_and_amount", &LanguageFlag<&cIGZLanguageUtility::IsSpaceBetweenCurrencySymbolAndAmount>},
    {"get_decimal_separator", &Separator<&cIGZLanguageUtility::GetDecimalSeparator, '.'>},
    {"get_thousands_separator", &Separator<&cIGZLanguageUtility::GetThousandSeparator, ','>},
    {"get_date_string", &GetDateString},
    {"get_money_string", &GetMoneyString},
    {"get_number_string", &GetNumberString},
    {"get_formatted_number_string", &GetFormattedNumberString},
};

// A registry command entry calls its function: the entry's handle is the RegistryFunction.
bool CallEntry(void* handle, cIGZCommandParameterSet* in, cIGZCommandParameterSet* out, cISC4GameDataRegistry*) {
    return static_cast<const RegistryFunction*>(handle)->fn(in, out);
}

// SC4GameTableBase::Register: a node under the registry's root with the table's name, a command entry per function.
class TableNode final : public cIGZUnknown {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1) return false;
        *out = static_cast<cIGZUnknown*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
};
TableNode g_cityNode, g_cameraNode, g_languageNode;

template <std::size_t N>
void RegisterTable(cISC4GameDataRegistry* registry, TableNode& node, const char* name, const RegistryFunction (&functions)[N]) {
    if (registry->GetEntryID(&node)) return;   // already in the registry (one registry for the whole run)
    const EntryId parent = registry->AddChildEntry(&node, name, registry->GetRootNodeEntry(), 0, nullptr);
    if (!parent) return;
    for (const RegistryFunction& f : functions)
        registry->AddChildEntry(const_cast<RegistryFunction*>(&f), f.name, &CallEntry, parent, 1, nullptr);
}

const Function kDbpfFunctions[] = {
    {"get_cohort_property_value", &get_cohort_property_value},
    {"get_exemplar_property_value", &get_exemplar_property_value},
    {"resource_exists", &resource_exists},
};
const Function kGameFunctions[] = {{"execute_cheat", &execute_cheat}, {"pause", &pause}, {"resume", &resume}};
const Function kBudgetFunctions[] = {
    {"get_department_total_expense", &get_department_total_expense},
    {"get_department_total_income", &get_department_total_income},
};

// RegisterNativeLuaFunctions.
void Register(cISCLua* lua) {
    if (!lua) return;
    RegisterInGlobal(lua, "dbpf", kDbpfFunctions, std::size(kDbpfFunctions));
    RegisterInGlobal(lua, "game", kGameFunctions, std::size(kGameFunctions));
    RegisterInSc4game(lua, "budget", kBudgetFunctions, std::size(kBudgetFunctions));
    if (cISC4GameDataRegistry* registry = NativeGameDataRegistry()) {
        RegisterTable(registry, g_cameraNode, "camera", kCameraFunctions);
        RegisterTable(registry, g_cityNode, "city", kCityFunctions);
        RegisterTable(registry, g_languageNode, "language", kLanguageFunctions);
    }
    std::fprintf(stderr, "Lua extensions: registered dbpf, game, sc4game.budget/camera/city/language functions\n");
}

// The script compilation callback: the advisor script 0x4a5e8ef6 / 0xae36ed6a has compiled.
void ScriptCompiled(cISCLua* lua, const cGZPersistResourceKey& key) {
    if (!On() || key.group != kTargetScriptGroup || key.instance != kTargetScriptInstance) return;
    Register(lua);
    g_registered = true;
}

// ---- the Lua script server's test scripts: print and hex2dec ---------------------------------------------------------
int ServerPrint(lua5::lua_State* L) {
    lua5::ILuaApi& api = *lua5::RealLuaApi();
    const int count = api.gettop(L);
    std::string line;
    api.pushstring(L, "tostring");
    api.gettable(L, lua5::kGlobalsIndex);
    for (int i = 1; i <= count; ++i) {
        api.pushvalue(L, -1);
        api.pushvalue(L, i);
        api.call(L, 1, 1);
        const char* text = api.tostring(L, -1);
        if (!text) api.lerror(L, "`tostring' must return a string to `print'");
        if (i > 1) line += '\t';
        line += text;
        api.settop(L, -2);
    }
    std::fprintf(stderr, "lua: print: %s\n", line.c_str());
    return 0;
}
int ServerHex2dec(lua5::lua_State* L) {
    lua5::ILuaApi& api = *lua5::RealLuaApi();
    double result = 0;
    std::uint32_t value = 0;
    if (api.gettop(L) == 1 && api.isstring(L, -1) && ParseHex(std::string_view(api.tostring(L, -1), api.strlen(L, -1)), value)) result = value;
    api.pushnumber(L, result);
    return 1;
}
void ScriptServerSetup(lua5::cGZLua5Thread* thread) {
    if (!On() || !thread) return;
    for (const auto& [name, fn] : {std::pair<const char*, lua5::lua_CFunction>{"print", &ServerPrint}, {"hex2dec", &ServerHex2dec}}) {
        thread->PushString(name);
        thread->PushCClosure(fn, 0);
        thread->RawSet(lua5::kGlobalsIndex);
    }
}

class Target final : public cIGZMessageTarget2 {
public:
    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid != 1 && iid != sc4::kGZIID_cIGZMessageTarget2) { *out = nullptr; return false; }
        *out = static_cast<cIGZMessageTarget2*>(this);
        return true;
    }
    std::uint32_t AddRef() override { return 2; }
    std::uint32_t Release() override { return 1; }
    bool DoMessage(cIGZMessage2* message) override {
        if (!On()) return true;
        switch (message->GetType()) {
            case 0x26d31ec1:   // city init done: register now if the package script callback never did
                if (!g_registered)
                    if (sc4::cSC4AdvisorSystem* system = sc4::cSC4AdvisorSystem::Instance()) Register(system->GetScriptingContext());
                break;
            case 0x26d31ec2:   // city shutdown: the next city's advisor scripts are new
                g_registered = false;
                break;
            case 0x230e27ac: {   // a cheat
                const auto id = static_cast<std::uint32_t>(static_cast<cRZMessage2Standard*>(message)->GetData1());
                if (id == kShowMaxisLuaDebugTextCheat) SCLuaHelp::SetPrintMaxisScriptDebugOutput(true);
                else if (id == kHideMaxisLuaDebugTextCheat) SCLuaHelp::SetPrintMaxisScriptDebugOutput(false);
                break;
            }
            default: break;
        }
        return true;
    }
} g_target;

}  // namespace

void InstallLuaExtensions() {
    SCLuaHelp::g_scriptCompiledHook = &ScriptCompiled;
    g_luaScriptServerSetupHook = &ScriptServerSetup;
    if (SL::spMS2)
        for (std::uint32_t type : {0x26d31ec1u, 0x26d31ec2u}) SL::spMS2->AddNotification(&g_target, type);
    if (cGZCheatCodeManager* cheats = Cheats(); cheats && On()) {
        cheats->AddNotification2(&g_target, 0);
        cheats->RegisterCheatCode(kShowMaxisLuaDebugTextCheat, cRZString("ShowMaxisLuaDebugText"));
        cheats->RegisterCheatCode(kHideMaxisLuaDebugTextCheat, cRZString("HideMaxisLuaDebugText"));
    }
}

}  // namespace native
