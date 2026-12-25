// cRZNetCommandGenerator (Windows 0x0081e880..0x0081f450; Mac i386 0x0045a604..0x0045af66): the command socket the game opens
// for the -NetCommandGenerator:on switch (cSC4App::PostFrameWorkInit, Windows 0x0045338d: operator new(0x90), the constructor
// 0x0081e990, then Init through vslot 0x0c). It binds port number 0x64c3 stored unswapped (the address constructor 0x0081e7d0 writes
// it as is), so on x86 the socket listens on TCP port 50020 (0xc364). Every 250 ms of its idle message
// 0x0bbd947b, accepts one connection, reads one command, runs it through the command server (the debug console's path) and
// writes the result back.
//
// Two protocols: a first line that starts with "POST" and holds "HTTP/" is an HTTP request (the headers are read up to the
// blank line, "content-length: " limits the body, the body's value after its first '=' is the command, URL-decoded); any other
// first line is the command itself. Lines end at '\n', a '\r' before it is dropped. The HTTP answer is a "200 OK" text/plain
// page with the command and its result; the plain answer is the result. Both end with '\n'. The connection gets 5 s send and
// receive timeouts and is shut down after the answer.
#include <cstdio>
#include <cstdlib>
#include <string>

#include "app/NativeKeyboard.h"
#include "gz/CommandServer.h"
#include "gz/cIGZMessage2.h"
#include "platform/CityLock.h"
#include "platform/MainSide.h"
#include "rz/NetSocket.h"
#include "rz/cRZMessage2Standard.h"
#include "rz/cRZString.h"
#include "rz/cRZTimer.h"
#include "sc4/ServiceLocator.h"

namespace native {
namespace {

constexpr std::uint32_t kIdleMessage = 0x0bbd947b;
constexpr std::uint16_t kPort = 0x64c3;
constexpr std::uint32_t kPollMs = 250;
constexpr std::uint32_t kTimeoutMs = 5000;

class NetCommandGenerator final : public cIGZMessageTarget2, public platform::MainSide, public platform::ListenerNeeds {
public:
    Need Needs(cIGZMessage2*) const override { return Need::Free; }   // its own idle tick; a command takes the city
    NetCommandGenerator() : timer_(cRZTimer::kMilliseconds) {}
    virtual ~NetCommandGenerator() { if (server_) server_->Release(); }

    bool QueryInterface(std::uint32_t iid, void** out) override {
        if (iid == 1 || iid == 0x452294aa) {   // cIGZUnknown / cIGZMessageTarget2
            *out = this;
            AddRef();
            return true;
        }
        return false;
    }
    std::uint32_t AddRef() override { return ++refs_; }
    std::uint32_t Release() override {
        if (refs_ > 1) return --refs_;
        Shutdown();   // FinalRelease 0x0081e880: Shutdown, then the object goes
        delete this;
        return 0;
    }

    // 0x0081ea30
    bool Init() {
        if (initialized_) return true;
        initialized_ = true;
        timer_.Start();
        if (socket_.CreateSocket() && socket_.BindSocket(cRZINetSocketAddress(kPort, 0))) socket_.StartListen(5);
        if (std::getenv("SC4_DEBUG"))
            std::printf("net command generator: port %u %s\n", unsigned(((kPort & 0xff) << 8) | (kPort >> 8)), socket_.GetConnectStatus() == cRZNetStreamSocket::kListening ? "listening" : "not listening");
        if (!server_) {
            server_ = SL::spMS2;
            if (server_) {
                server_->AddRef();
                server_->AddNotification(this, kIdleMessage);
            }
        }
        PostIdleMessageToSelf();
        return true;
    }
    // 0x0081e8c0
    bool Shutdown() {
        if (!initialized_) return true;
        initialized_ = false;
        if (server_) {
            server_->RemoveNotification(this, kIdleMessage);
            server_->Release();
            server_ = nullptr;
        }
        if (socket_.GetConnectStatus() == cRZNetStreamSocket::kListening) {
            socket_.StopListen();
            socket_.ShutDownSocket(cRZNetSocket::kShutBoth);
            socket_.CloseSocket();
        }
        return true;
    }
    // 0x0081f450
    bool DoMessage(cIGZMessage2* message) override {
        if (message && message->GetType() == kIdleMessage) {
            if (timer_.GetElapsedTimeU32() > kPollMs) {
                timer_.Restart();
                CheckForCommands();
            }
            PostIdleMessageToSelf();
        }
        return true;
    }

private:
    enum Protocol { kNone = 0, kPlain = 1, kHttp = 2 };

    // 0x0081e930
    void PostIdleMessageToSelf() {
        if (!server_) return;
        auto* message = new cRZMessage2Standard();
        message->AddRef();
        message->SetType(kIdleMessage);
        server_->MessagePost(message, false);
        message->Release();
    }

    // 0x0081f320
    void CheckForCommands() {
        if (socket_.GetConnectStatus() != cRZNetStreamSocket::kListening || !socket_.IsWaitingDataAvailable(0)) return;
        cRZNetStreamSocket client;
        bool accepted = false;
        if (!socket_.Accept(client, accepted) || !accepted) return;
        client.SetSendTimeout(kTimeoutMs);
        client.SetReceiveTimeout(kTimeoutMs);
        std::string command, result;
        Protocol protocol = kNone;
        if (ReadCommandInput(client, command, protocol)) {
            {
                const platform::CityExclusive whole("command");   // the command may touch anything of the city
                ExecuteCommand(command, result);
            }
            WriteCommandOutput(client, command, result, protocol);
        }
        client.ShutDownSocket(cRZNetSocket::kShutBoth);
        client.CloseSocket();
    }

    // 0x0081eb30: the command server (service 0xeb903a32, iid 0xcb90253a) runs the text; its output as a string. 2 without one.
    std::uint32_t ExecuteCommand(const std::string& command, std::string& result) {
        cIGZCommandServer* server = GameCommandServer();
        if (!server) return 2;
        cIGZCommandParameterSet* output = nullptr;
        server->CreateCommandParameterSet(&output);
        const std::uint32_t status = server->ExecuteCommand(command.c_str(), static_cast<std::uint32_t>(command.size()), output);
        cRZString text;
        server->ConvertCommandOutputToString(output, text);
        result.assign(text.ToChar(), text.Strlen());
        if (output) output->Release();
        return status;
    }

    // 0x0081ed50: one line from `pending` (topped up from the socket 512 bytes at a time) without its "\r\n"; at `limit`
    // bytes the whole of `pending` is the line. False when the socket gives nothing and nothing is pending.
    bool ReadLine(cRZNetStreamSocket& socket, std::string& line, std::string& pending, std::size_t limit) {
        line.clear();
        std::size_t end = pending.find('\n');
        while (end == std::string::npos) {
            if (limit <= pending.size()) {
                line = pending;
                pending.clear();
                return true;
            }
            char buffer[512];
            int size = sizeof buffer;
            if (!socket.Read(buffer, size) || size <= 0) {
                if (pending.empty()) return false;
                line = pending;
                pending.clear();
                return true;
            }
            pending.append(buffer, static_cast<std::size_t>(size));
            end = pending.find('\n');
        }
        std::size_t length = end;
        if (length >= 1 && pending[length - 1] == '\r') --length;
        line.assign(pending, 0, length);
        pending.erase(0, end + 1);
        return true;
    }

    // 0x0081ef00
    bool ReadCommandInput(cRZNetStreamSocket& socket, std::string& command, Protocol& protocol) {
        command.clear();
        protocol = kNone;
        std::string line, pending;
        std::size_t limit = static_cast<std::size_t>(-1);
        std::size_t bodyLine = static_cast<std::size_t>(-1);
        for (std::size_t index = 0;; ++index) {
            if (!ReadLine(socket, line, pending, limit)) return false;
            if (index == 0) {
                if (line.size() >= 5 && line.compare(0, 4, "POST") == 0 && line.find("HTTP/") != std::string::npos) {
                    protocol = kHttp;
                } else {
                    protocol = kPlain;
                    command = line;
                    return true;
                }
            }
            if (line.empty()) {
                bodyLine = index + 1;
            } else if (index < bodyLine) {
                std::string lower = line;
                for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (lower.compare(0, 16, "content-length: ") == 0) {
                    const std::size_t space = line.find(' ');
                    limit = static_cast<std::size_t>(std::atol(line.c_str() + (space == std::string::npos ? line.size() : space + 1)));
                }
            }
            if (index == bodyLine) {
                DecodeHTTPCommandLine(line, command);
                return true;
            }
        }
    }

    // 0x0081ebd0: the value after the first '=', '+' as a space, "%XX" as that byte, then trimmed.
    static void DecodeHTTPCommandLine(const std::string& body, std::string& out) {
        out.clear();
        const std::size_t equals = body.find('=');
        std::size_t i = equals == std::string::npos ? 0 : equals + 1;
        for (; i < body.size(); ++i) {
            const char c = body[i];
            if (c == '+') {
                out.push_back(' ');
            } else if (c != '%') {
                out.push_back(c);
            } else if (i + 2 < body.size()) {
                const char hex[3] = {body[i + 1], body[i + 2], 0};
                out.push_back(static_cast<char>(std::strtoul(hex, nullptr, 16)));
                i += 2;
            } else {
                i += 1;
            }
        }
        const std::size_t first = out.find_first_not_of(" \t\r\n");
        const std::size_t last = out.find_last_not_of(" \t\r\n");
        out = first == std::string::npos ? std::string() : out.substr(first, last - first + 1);
    }

    // 0x0081f180
    static void WriteCommandOutput(cRZNetStreamSocket& socket, const std::string& command, const std::string& result, Protocol protocol) {
        std::string text;
        if (protocol == kHttp) {
            text = "HTTP/1.1 200 OK\nServer: cRZNetCommandGenerator/1.0\nContent-type: text/plain\nConnection: close\n\r\n";
            text += "Command:\n   " + command + "\n" + "Result:\n   " + result;
        } else {
            text = result;
        }
        text += "\n";
        std::size_t sent = 0;
        while (sent < text.size()) {
            int size = static_cast<int>(text.size() - sent);
            if (!socket.Write(text.data() + sent, size, 0) || size <= 0) break;
            sent += static_cast<std::size_t>(size);
        }
    }

    std::uint32_t refs_ = 0;
    bool initialized_ = false;          // +0x08
    cRZNetStreamSocket socket_;         // +0x10
    cRZTimer timer_;                    // +0x70
    cIGZMessageServer2* server_ = nullptr;   // +0x84
};

}  // namespace

// cSC4App::PostFrameWorkInit's -NetCommandGenerator:on|enabled: new cRZNetCommandGenerator, then Init.
cIGZUnknown* NativeCreateNetCommandGenerator() {
    auto* generator = new NetCommandGenerator();
    generator->Init();
    return generator;   // the app adds its own reference
}
// cSC4App::Shutdown hands it to the shutdown manager: its Shutdown (the notification and the listening socket go).
void NativeShutdownNetCommandGenerator(cIGZUnknown* object) {
    if (auto* generator = dynamic_cast<NetCommandGenerator*>(object)) generator->Shutdown();
}

}  // namespace native
