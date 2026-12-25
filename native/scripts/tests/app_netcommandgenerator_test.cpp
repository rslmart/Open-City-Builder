// OCB-P5 R4: the -NetCommandGenerator socket's idle tick asks for no turn and takes the city only when a command has arrived.
#include <SDL.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

#include "app/NativeKeyboard.h"
#include "platform/CityLock.h"
#include "city_owner.h"
#include "gz/cGZMessageServer2.h"
#include "platform/MainSide.h"
#include "platform/ToolEvents.h"
#include "sc4/ServiceLocator.h"

namespace native {
cIGZUnknown* NativeCreateNetCommandGenerator();
cIGZCommandServer* GameCommandServer() { return nullptr; }   // the command answers "2"; the city is taken all the same
}

using namespace platform;

struct Idle final : CityWorkerHooks {
    void HandleToolEvents() override {
        ToolEventQueue().Drain([](const ToolEvent&) { return true; }, [](const ToolEvent& event) { event.call(); });
    }
    bool CanTick() override { return false; }
    double MsUntilTick() override { return 100; }
    std::uint32_t Tick(std::uint32_t) override { return 0; }
} idle;

int main() {
    const std::string log = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") + "/netcommandgenerator.perf";
    setenv("SC4_PERFLOG", log.c_str(), 1);
    MarkMainThread();
    auto* server = new cGZMessageServer2();
    server->AddRef();
    server->HoldForWindows([](cIGZMessageTarget2* target) { return dynamic_cast<MainSide*>(target) != nullptr; });
    SL::spMS2 = server;
    cIGZUnknown* made = native::NativeCreateNetCommandGenerator();
    made->AddRef();
    bool asksNothing = true;
    // past its 250 ms: the simulation thread pumps the message that it has posted to itself, and a frame without the city hears it
    const auto poll = [&] {
        g_ticks += 300;
        std::atomic<bool> pumped{false};
        CityCall([&] { server->OnTick(16), server->ReleaseFree(), pumped = true; });
        asksNothing = LetTheOwner([&] { return pumped.load(); }) && server->HeldCount() == 0 && asksNothing;
        server->SendFree();
    };
    const auto taken = [&] { std::ifstream in(log); return std::string(std::istreambuf_iterator<char>(in), {}).find("excl=command") != std::string::npos; };
    CityStartWorker(SimThreadMode::Normal, &idle);
    bool quiet = false, took = false;
    {
        CityReleaseWindow window;
        poll();
        quiet = !taken();
        sockaddr_in to{};
        to.sin_family = AF_INET;
        to.sin_port = htons(50020);
        to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int client = socket(AF_INET, SOCK_STREAM, 0);
        if (connect(client, reinterpret_cast<sockaddr*>(&to), sizeof to) == 0 && send(client, "x\n", 2, 0) == 2) shutdown(client, SHUT_WR);
        poll();
        took = taken();
        close(client);
    }
    CityShutdownRelease();
    server->RemoveNotification(dynamic_cast<cIGZMessageTarget2*>(made), 0x0bbd947b);
    made->Release();
    server->OnTick(16);   // its last message, which nobody hears
    SL::spMS2 = nullptr;
    server->Release();
    if (asksNothing && quiet && took) return 0;
    std::printf("FAIL asksNothing=%d quiet=%d took=%d\n", asksNothing, quiet, took);
    return 1;
}
