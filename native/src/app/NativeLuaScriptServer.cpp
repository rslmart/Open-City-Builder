// The script server's host (gz/LuaScriptServer.h ILuaScriptServerHost) on the game's own services: the Lua comes from the
// GZCOM scripting host class (cSCLua), the command generator from GZCOM class 0x2bd13fb4 (gz/Lua5CommandGenerator.cpp),
// the command and message servers and the tick list from the framework, the debug calls from the real Lua 5.0.
#include <cstdio>
#include <cstring>
#include <vector>

#include "gz/CommandServer.h"
#include "gz/GZCOMDirector.h"
#include "gz/GZFramework.h"
#include "gz/Lua5CommandGenerator.h"
#include "gz/LuaScriptServer.h"
#include "lua/Lua5.h"
#include "lua/RealLuaApi.h"
#include "lua/SCLuaInstance.h"
#include "rz/COMDirectors.h"

namespace native {
namespace {

class Host final : public ILuaScriptServerHost {
public:
    // GZCOM()->CreateInstance(0x4b2811aa, 0x6b2811a6): the cSCLua's cIGZLua5 view. The port's cSCLua keeps its Lua machine
    // behind a separate cISCLua object that closes the machine when it is released, so the host keeps that object for
    // the whole run; the server's own Close + Release then end the machine as in the original.
    lua5::cGZLua5* CreateLua() override {
        cISCLua* host = lua5::CreateSCLua();
        if (!host) return nullptr;
        auto* lua = static_cast<lua5::cGZLua5*>(host->AsIGZLua5());
        if (!lua) { host->Release(); return nullptr; }
        lua->AddRef();
        kept_.push_back(host);
        return lua;
    }
    ILuaCommandGeneratorApi* CreateCommandGenerator() override {
        void* out = nullptr;
        if (!GZCOM() || !GZCOM()->CreateInstance(kGZCLSID_cGZLua5CommandGenerator, kGZIID_cGZLua5CommandGenerator, &out)) return nullptr;
        return static_cast<ILuaCommandGeneratorApi*>(out);
    }
    cIGZCommandServer* GetCommandServer() override {
        void* out = nullptr;
        cGZFramework* framework = cGZFramework::FrameWork();
        if (!framework || !framework->GetSystemService(kGZSID_cGZCommandServer, kGZIID_cIGZCommandServer, &out)) return nullptr;
        return static_cast<cIGZCommandServer*>(out);
    }
    cIGZMessageServer2* GetMessageServer() override {
        void* out = nullptr;
        cGZFramework* framework = cGZFramework::FrameWork();
        if (!framework || !framework->GetSystemService(0x04fa845b, 0x652294c7, &out)) return nullptr;
        return static_cast<cIGZMessageServer2*>(out);
    }
    void AddToTick(cIGZSystemService* service) override {
        if (cGZFramework* framework = cGZFramework::FrameWork()) framework->AddToTick(service);
    }
    void RemoveFromTick(cIGZSystemService* service) override {
        if (cGZFramework* framework = cGZFramework::FrameWork()) framework->RemoveFromTick(service);
    }
    // cGZLua5DebugInfo::GetCurrentScriptNameAndLine (GOG Windows build 0x008b1d60): lua_getstack(level), lua_getinfo("Sl"),
    // the source without a leading '@' and the current line; false when there is no such level.
    bool GetCurrentScriptNameAndLine(lua5::cGZLua5Thread* thread, int level, cRZString& name, int& line) override {
        if (!thread) return false;
        LuaDebug ar{};
        lua5::lua_State* state = thread->GetContext();
        if (!lua5::RealLuaGetStack(state, level, &ar)) return false;
        lua5::RealLuaGetInfo(state, "Sl", &ar);
        const char* source = ar.source ? ar.source : "";
        if (*source == '@') ++source;
        name = cRZString(source);
        line = ar.currentline;
        return true;
    }
    lua5::cGZLua5Thread* ThreadForState(lua5::lua_State* state) override { return lua5::LuaApi().get_thread_slot(state); }
    void SetLuaHook(lua5::lua_State* state, void (*hook)(lua5::lua_State*, LuaDebug*), int mask) override {
        lua5::RealLuaSetHook(state, reinterpret_cast<void (*)(lua5::lua_State*, void*)>(hook), mask);
    }
    void GetLuaInfoLine(lua5::lua_State* state, LuaDebug* ar) override { lua5::RealLuaGetInfo(state, "l", ar); }
    // GOG Windows build 0x008ae850 reads the state's nCcalls (+0x2e) == 0.
    bool IsLuaYieldable(lua5::lua_State* state) override { return lua5::RealLuaNoCCalls(state); }
    void YieldLua(lua5::lua_State* state) override { lua5::LuaApi().yield(state, 0); }

private:
    std::vector<cISCLua*> kept_;
};

}  // namespace

// Called by the boot before the services are made: the generator's GZCOM maker and the server's host.
void InstallLuaScriptServerHost() {
    static Host host;
    SetLuaScriptServerHost(&host);
    // the server itself (GZCOM 0xcbd101a9, the application's start-up creates and registers it as a service)
    gz::RegisterDirectorMaker("cGZLuaScriptServer",
                              +[]() -> cIGZUnknown* { return static_cast<cIGZSystemService*>(new cGZLuaScriptServer()); });
    gz::RegisterDirectorMaker("cGZLua5CommandGenerator",
                              +[]() -> cIGZUnknown* { return static_cast<cIGZCommandGenerator*>(new cGZLua5CommandGenerator()); });
}

// The framework's tick of the script server (the port's frame loop ticks the services it names): its scripts run here.
void TickScriptServer() {
    static const std::uint32_t kIds[] = {kGZSID_cGZLuaScriptServer};
    if (cGZFramework* framework = cGZFramework::FrameWork()) framework->TickServices(kIds, 1);
}

bool ScriptsRun() {
    cGZFramework* framework = cGZFramework::FrameWork();
    void* found = nullptr;
    if (!framework || !framework->GetSystemService(kGZSID_cGZLuaScriptServer, kGZIID_cIGZLuaScriptServer, &found) || !found) return false;
    auto* server = static_cast<cIGZLuaScriptServer*>(found);
    const bool waits = static_cast<cGZLuaScriptServer*>(server)->HasScriptToGoOn();
    server->Release();
    return waits;
}

// Kit: a Lua string run by the script server (RunScriptString, chunk "kit"); its script id, -1 when it was not taken.
int NativeRunScriptServerLua(const char* code) {
    cGZFramework* framework = cGZFramework::FrameWork();
    void* found = nullptr;
    if (!framework || !framework->GetSystemService(kGZSID_cGZLuaScriptServer, kGZIID_cIGZLuaScriptServer, &found) || !found) {
        std::printf("slua: no script server\n");
        return -1;
    }
    auto* server = static_cast<cIGZLuaScriptServer*>(found);
    const int id = server->RunScriptString(cRZString(code), cRZString("kit"), cRZString(""));
    std::printf("slua: script %d\n", id);
    server->Release();
    return id;
}

}  // namespace native
