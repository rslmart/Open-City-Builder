#include "app/NativeKeyboard.h"
#include "rz/cRZVariant.h"
#include "gz/CommandParameterSet.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#include "app/NativeUi.h"
#include "gz/CommandServer.h"
#include "gz/WinKeyAccelerator.h"
#include "gz/WinKeyAcceleratorRes.h"
#include "sc4/ServiceLocator.h"

namespace native {

cIGZWinKeyAccelerator* CreateGameKeyAccelerator(std::uint32_t instance) {
    auto* accelerator = new gz::cRZWinKeyAccelerator();
    accelerator->AddRef();
    accelerator->Init();
    std::vector<std::uint8_t> bytes;
    if (LoadResourceBytes(gz::kKeyAcceleratorResType, gz::kKeyAcceleratorResGroup, instance, bytes)) {
        gz::cRZWinKeyAcceleratorRes table;
        table.SerialRead(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        table.ApplyTo(accelerator);
        if (std::getenv("SC4_KEYDEBUG")) {
            std::printf("keys: table %08x: %zu bindings\n", instance, table.Bindings().size());
            for (const auto& [code, bound] : table.Bindings())   // the key code (modifiers in the high bits) -> the message
                std::printf("keys: table %08x: key %08x -> %08x %08llx\n", instance, code, bound.type, static_cast<unsigned long long>(bound.param1));
        }
    } else if (std::getenv("SC4_KEYDEBUG")) {
        std::printf("keys: table %08x: not in the data\n", instance);
    }
    return accelerator;
}

cIGZCommandServer* GameCommandServer() {
    return static_cast<cIGZCommandServer*>(SL::spCommandServer);   // the 0xcb90253a interface pointer
}

std::uint32_t ExecuteGameCommand(std::uint32_t command) {
    cIGZCommandServer* server = GameCommandServer();
    const std::uint32_t status = server ? server->ExecuteCommand(command, nullptr, nullptr) : 2;
    if (std::getenv("SC4_KEYDEBUG"))
        std::printf("keys: command %08x -> status %u (server %p, dispatcher %p)\n", command, status, static_cast<void*>(server),
                    server ? static_cast<void*>(server->GetCommandDispatcher()) : nullptr);
    return status;
}

std::uint32_t ExecuteGameCommandWithParameters(std::uint32_t command, std::uint32_t p1, std::uint32_t p2, std::uint32_t p3) {
    cIGZCommandServer* server = GameCommandServer();
    if (!server) return 2;
    cIGZCommandParameterSet* params = nullptr;
    server->CreateCommandParameterSet(&params);
    if (params) {
        for (std::uint32_t value : {p1, p2, p3}) params->AppendParameter(cRZVariant(value));
    }
    const std::uint32_t status = server->ExecuteCommand(command, params, nullptr);
    if (std::getenv("SC4_KEYDEBUG"))
        std::printf("keys: command %08x (%08x %08x %08x) -> status %u\n", command, p1, p2, p3, status);
    if (params) params->Release();
    return status;
}

}  // namespace native
