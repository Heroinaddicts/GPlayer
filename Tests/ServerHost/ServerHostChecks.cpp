#include "../HostCheckPlatform.h"
#include <GameSproutHost/ServerHostApi.h>
#include "../../PackagedGameLogic.h"
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace GRuntime;
using namespace GameSproutHost;
using namespace HostCheck;
using namespace std::chrono_literals;
using Phase = ServerHostPhase;
using State = ServerHostState;
using Clock = std::chrono::steady_clock;

void Check(bool ok, const std::string& error) {
    if (!ok) throw std::runtime_error(error);
}

#if defined(_WIN32)
struct Winsock {
    Winsock() {
        WSADATA data{};
        Check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup");
    }
    ~Winsock() { WSACleanup(); }
};
#endif

struct Socket {
    SocketHandle Value = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    Socket() { Check(Value != InvalidSocket, "Cannot open test socket"); }
    ~Socket() { CloseSocket(Value); }

    std::uint16_t Bind(std::uint16_t port = 0) const {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        Check(bind(Value, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "UDP listener not released");
        AddressLength size = sizeof(addr);
        Check(getsockname(Value, reinterpret_cast<sockaddr*>(&addr), &size) == 0, "getsockname");
        return ntohs(addr.sin_port);
    }
    void Send(std::uint16_t port, std::string_view message) const {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(port);
        const int size = static_cast<int>(message.size());
        Check(sendto(Value, message.data(), size, 0, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == size,
              "Loopback send failed");
    }
    bool Readable() const {
        fd_set set{};
        FD_ZERO(&set);
        FD_SET(Value, &set);
        timeval timeout{0, 10000};
        const int count = select(DescriptorCount(Value), &set, nullptr, nullptr, &timeout);
        Check(count >= 0, "select");
        return count != 0;
    }
    std::string Read() const {
        char buffer[512];
        const int size = recv(Value, buffer, sizeof(buffer), 0);
        Check(size > 0, "Loopback receive failed");
        return {buffer, static_cast<std::size_t>(size)};
    }
};

struct Audit final : IRuntimeLogListener {
    unsigned Stops = 0;
    void OnRuntimeLog(const RuntimeLogRecord& record) override {
        if (record.Message == "ServerHost fixture stopped") ++Stops;
    }
};

// Stop is paired with entry into Start, even when no opaque state was allocated.
struct Session {
    const ServerHostAPI& API;
    IGRuntime& Runtime;
    void* Data = nullptr;
    ServerHostStatus Result;
    Session(const ServerHostAPI& api, IGRuntime& runtime, const ServerHostLaunch& launch)
        : API(api), Runtime(runtime) { API.Start(&Runtime, launch, Data, Result); }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() { API.Stop(&Runtime, Data); }

    void Tick(Phase phase, State expected) {
        Result = {};
        API.Tick(&Runtime, Data, phase, Result);
        Check(Result.State == expected, "Unexpected server state: " + std::string(Result.Code));
    }
    void Wait(Phase phase, State pending, State expected) {
        const auto deadline = Clock::now() + 2s;
        while (Result.State == pending && Clock::now() < deadline) {
            Result = {};
            API.Tick(&Runtime, Data, phase, Result);
            std::this_thread::sleep_for(1ms);
        }
        Check(Result.State == expected, "Server did not finish async phase");
    }
    void Exchange(const Socket& client, std::uint16_t port, std::string_view message,
                  std::string_view reply, Phase phase = Phase::Serving) {
        client.Send(port, message);
        for (int n = 0; n < 50; ++n) {
            Tick(phase, phase == Phase::Draining ? State::Draining : State::Ready);
            if (client.Readable()) {
                const auto actual = client.Read();
                Check(actual == reply, "Unexpected UDP reply to " + std::string(message) + ": " + actual);
                return;
            }
        }
        throw std::runtime_error("No UDP reply");
    }
};

void Exercise(const ServerHostAPI& api, IGRuntime& runtime, const Audit& audit) {
    const auto port = Socket{}.Bind();
    std::string instance = "instance-one";
    std::string session = "match-123";
    ServerHostContextEntry delays[]{{"startDelayMs", "60"}, {"drainDelayMs", "60"}, {"sessionRef", session}};
    ServerHostLaunch launch{instance, "allocation", "profile", "build", "launch", 1, 1,
                            "127.0.0.1", port, "udp", delays};
    Socket client;
    client.Bind();
    {
        Session host(api, runtime, launch);
        Check(host.Result.State == State::Starting, "Delayed Start must return without blocking");
        instance[0] = 'X'; // Game code must have copied both values.
        session[0] = 'X';
        launch.Context = {};
        host.Wait(Phase::Starting, State::Starting, State::Ready);
        client.Send(port, "ping");
        host.Tick(Phase::Starting, State::Ready);
        Check(!client.Readable(), "Served before authorization");
        client.Send(port, "join");
#if defined(__APPLE__)
        Check(LoopbackMarkerReceived(client.Value), "Pre-admission loopback marker missing");
#endif
        host.Tick(Phase::Serving, State::Ready);
        Check(!client.Readable() && host.Result.Players == 0, "Replayed traffic queued before authorization");
        host.Exchange(client, port, "ping", "pong");
        host.Exchange(client, port, "instance", "instance-one");
        host.Exchange(client, port, "sessionRef", "match-123");
        host.Exchange(client, port, "join", "joined");
        Check(host.Result.Players == 1, "No player count");
        host.Tick(Phase::Draining, State::Draining);
        std::this_thread::sleep_for(70ms);
        client.Send(port, "ping");
        host.Tick(Phase::Draining, State::Draining);
        Check(!client.Readable() && host.Result.Players == 1, "Draining accepted traffic or lost the player");
        client.Send(port, "leave");
        host.Wait(Phase::Draining, State::Draining, State::Drained);
        Check(host.Result.Players == 0 && client.Readable() && client.Read() == "left", "Drain did not finish leave");
    }
    Check(audit.Stops == 1, "Stop missing after drain");
    {
        Socket occupied;
        occupied.Bind(port);
        Session host(api, runtime, launch);
        Check(host.Result.State == State::Failed && host.Result.Stage == "bind" &&
              host.Result.Code == "PORT_IN_USE", "Assigned port conflict ignored");
    }
    {
        launch.Transport = "tcp";
        Session host(api, runtime, launch);
        Check(host.Result.State == State::Failed && !host.Data, "Unsupported transport silently accepted");
        launch.Transport = "udp";
    }
    for (std::string_view stage : {"init", "run", "drain"}) {
        const ServerHostContextEntry failure{"failStage", stage};
        launch.Context = {&failure, 1};
        Session host(api, runtime, launch);
        if (stage != "init") {
            Check(host.Result.State == State::Ready, "Unexpected early failure");
            host.Tick(stage == "drain" ? Phase::Draining : Phase::Serving, State::Failed);
        }
        Check(host.Result.State == State::Failed && host.Result.Stage == stage &&
              !host.Result.Code.empty() && !host.Result.Message.empty(), "Missing failure details");
    }
    {
        const ServerHostContextEntry slow{"startDelayMs", "5000"};
        launch.Context = {&slow, 1};
        Session host(api, runtime, launch);
        Check(host.Result.State == State::Starting, "Cannot cancel pending startup");
    }
    {
        launch.Context = delays;
        Session host(api, runtime, launch);
        host.Tick(Phase::Draining, State::Draining);
        host.Wait(Phase::Draining, State::Draining, State::Drained);
    }
    Check(audit.Stops == 8, "Expected exactly one Stop for each Start");
    Socket{}.Bind(port);
}

void CheckScriptAbi(const char* path, bool matching) {
    const auto library = Load(std::filesystem::absolute(std::filesystem::path(reinterpret_cast<const char8_t*>(path))));
    Check(library != nullptr, "Cannot load script ABI fixture");
    const auto get = reinterpret_cast<fGetScriptModule>(Symbol(library, ScriptModuleEntryName));
    const auto* catalog = get ? get() : nullptr;
    const auto* accepted = GPlayer::ReadPackagedGameLogic(library);
    const bool correct = catalog && (catalog->Version == ScriptModuleABIVersion) == matching &&
        accepted == (matching ? catalog : nullptr);
    Check(Unload(library), "Cannot unload script ABI fixture");
    Check(correct, matching ? "Matching GameLogic rejected" : "Expected a mismatched export and rejection");
}

void Test(Library library, const char* sdk) {
    auto scripts = reinterpret_cast<fGetScriptModule>(Symbol(library, ScriptModuleEntryName));
    auto get = reinterpret_cast<fGetServerHost>(Symbol(library, ServerHostEntryName));
    const auto* catalog = scripts ? scripts() : nullptr;
    const auto* api = get ? get() : nullptr;
    Check(catalog && catalog->Version == ScriptModuleABIVersion && !catalog->Count && !catalog->ModuleCount,
          "Invalid empty GameLogic export");
    Check(api && api->Version == ServerHostABIVersion && api->Start && api->Tick && api->Stop,
          "Incomplete server host ABI");
    Audit audit;
    std::unique_ptr<IGRuntime> runtime(Export(sdk));
    Check(runtime && runtime->RegisterLogListener(&audit), "Cannot load matching Runtime SDK");
    std::string error;
    Check(runtime->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error), error);
    Check(runtime->ReplaceGameLogicTypes({}, {}, {}, error), error);
    Check(runtime->CreateScene("Server") && runtime->BeginExecution(error), error);
    Exercise(*api, *runtime, audit);
    Check(runtime->EndExecution(error), error);
    runtime->UnregisterLogListener(&audit);
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--script-abi") {
            CheckScriptAbi(argv[2], true);
            CheckScriptAbi(argv[3], false);
            std::cout << "PASS packaged GameLogic ABI " << ScriptModuleABIVersion << " and mismatch rejection\n";
            return 0;
        }
        if (argc != 3) return 2;
#if defined(_WIN32)
        Winsock network;
#endif
        auto path = std::filesystem::absolute(std::filesystem::path(reinterpret_cast<const char8_t*>(argv[2])));
        Library library = Load(path);
        Check(library != nullptr, "Cannot load fixture library");
        try { Test(library, argv[1]); }
        catch (...) { Unload(library); throw; }
        Check(Unload(library), "Cannot unload fixture library");
        std::cout << "PASS server host: two exports, startup gate, UDP, identity, counts, drain, failures, 8 stops and rebind\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
