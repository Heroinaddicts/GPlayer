#include "../HostCheckPlatform.h"
#include <GameSproutHost/ClientHostApi.h>
#include <GameSproutHost/ServerHostApi.h>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

namespace {
using namespace GRuntime;
using namespace GameSproutHost;
using namespace HostCheck;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Phase = ServerHostPhase;
using ClientState = ClientHostState;

void Check(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

template<class F>
void Until(const char* error, F poll, Clock::duration timeout = 3s) {
    const auto deadline = Clock::now() + timeout;
    do {
        if (poll()) return;
        std::this_thread::sleep_for(10ms);
    } while (Clock::now() < deadline);
    throw std::runtime_error(error);
}

struct World {
    std::unique_ptr<IGRuntime> Runtime;
    explicit World(const char* sdk, ScriptExecutionDomain role = ScriptExecutionDomain::Client) : Runtime(Export(sdk)) {
        std::string error;
        Check(Runtime != nullptr, "Cannot load Runtime");
        Check(Runtime->SetScriptExecutionDomain(role, error), error);
        if (!Runtime->ReplaceGameLogicTypes({}, {}, {}, error))
            throw std::runtime_error("Cannot register GameLogic: " + error);
        if (!Runtime->CreateScene("Local") || !Runtime->BeginExecution(error))
            throw std::runtime_error("Cannot start Runtime: " + error);
    }
    void Frame() {
        std::string error;
        const float dt = 1.f / Runtime->GetProjectSettings().SimulationHz;
        Runtime->AdvanceFrame(dt, 1, dt);
        Runtime->CompleteInputFrame();
        Check(Runtime->EndFrame(error), error);
    }
    ~World() {
        std::string error;
        Runtime->EndExecution(error);
    }
};

struct Peer {
    SocketHandle Handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    std::uint16_t Bind(std::uint16_t port = 0) const {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        Check(bind(Handle, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0, "Port unavailable");
        AddressLength size = sizeof(address);
        Check(getsockname(Handle, reinterpret_cast<sockaddr*>(&address), &size) == 0, "getsockname");
        return ntohs(address.sin_port);
    }
    void Send(std::uint16_t port, std::string_view request) const {
        sockaddr_in target{};
        target.sin_family = AF_INET;
        target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        target.sin_port = htons(port);
        const int size = static_cast<int>(request.size());
        Check(sendto(Handle, request.data(), size, 0, reinterpret_cast<sockaddr*>(&target), sizeof(target)) == size,
              "UDP probe send");
    }
    bool Receive(std::string& message, std::uint16_t& port) const {
        fd_set reads{};
        FD_ZERO(&reads);
        FD_SET(Handle, &reads);
        timeval timeout{0, 10000};
        const int ready = select(DescriptorCount(Handle), &reads, nullptr, nullptr, &timeout);
        Check(ready >= 0, "UDP select");
        if (!ready) return false;
        char bytes[256];
        sockaddr_in source{};
        AddressLength size = sizeof(source);
        const auto n = recvfrom(Handle, bytes, sizeof(bytes), 0, reinterpret_cast<sockaddr*>(&source), &size);
        Check(n > 0 && source.sin_addr.s_addr == htonl(INADDR_LOOPBACK), "Wrong probe source");
        message.assign(bytes, static_cast<std::size_t>(n));
        port = ntohs(source.sin_port);
        return true;
    }
    bool Received(std::string_view expected) const {
        std::string message;
        std::uint16_t port = 0;
        if (!Receive(message, port)) return false;
        Check(message == expected, "Wrong probe response");
        return true;
    }
    ~Peer() { CloseSocket(Handle); }
};

struct Server {
    World& Owner;
    const ServerHostAPI& API;
    void* Data = nullptr;
    ServerHostStatus Status;
    Server(World& world, const ServerHostAPI& api, std::uint16_t port) : Owner(world), API(api) {
        std::string instance = "test-match";
        ServerHostLaunch launch{instance, "allocation", "profile", "build", "launch",
                                1, 1, "127.0.0.1", port, "udp", {}};
        API.Start(Owner.Runtime.get(), launch, Data, Status);
        instance[0] = 'X';
    }
    void Tick(Phase phase = Phase::Serving) {
        Owner.Frame();
        Status = {};
        API.Tick(Owner.Runtime.get(), Data, phase, Status);
        Check(Status.State != ServerHostState::Failed, "Server failure: " + std::string(Status.Code));
    }
    ~Server() { API.Stop(Owner.Runtime.get(), Data); }
};

struct Client {
    World& Owner;
    const ClientHostAPI& API;
    void* Data = nullptr;
    ClientHostStatus Status;
    Client(World& owner, const ClientHostAPI& api, std::uint16_t port, unsigned index,
           std::string instance = "test-match", std::string_view host = "127.0.0.1") : Owner(owner), API(api) {
        ClientHostLaunch launch{host, port, "udp", instance, index};
        API.Start(Owner.Runtime.get(), launch, Data, Status);
        instance[0] = 'X';
    }
    void Tick() {
        Check(Status.State != ClientState::Failed, "Tick after terminal client status");
        Owner.Frame();
        Status = {};
        API.Tick(Owner.Runtime.get(), Data, Status);
    }
    ~Client() { API.Stop(Owner.Runtime.get(), Data); }
};

void ExerciseRoundTrip(World& world, const ClientHostAPI& game) {
    Peer peer;
    Client client(world, game, peer.Bind(), 1);
    Check(client.Status.State == ClientState::Connecting && client.Status.RoundTripMilliseconds < 0,
          "Unknown latency was presented as a real sample");
    std::string packet;
    std::uint16_t source = 0;
    auto waitForSend = [&] {
        Until("No tagged join or heartbeat", [&] {
            client.Tick();
            Check(client.Status.RoundTripMilliseconds < 0, "Sample repeated on a later tick");
            return peer.Receive(packet, source);
        });
    };
    waitForSend();
    Check(packet == "join test-match 1 1", "First join needs a unique sequence");
    peer.Send(source, "joined test-match 1 2"); // Not sent yet.
    peer.Send(source, "joined test-match 1 1x");
    std::this_thread::sleep_for(25ms);
    client.Tick();
    Check(client.Status.State == ClientState::Connecting && client.Status.RoundTripMilliseconds < 0,
          "Accepted a future or malformed acknowledgement");
    waitForSend();
    Check(packet == "join test-match 1 2", "Retry reused the first sequence");
    auto acknowledge = [&](std::string_view reply) {
        peer.Send(source, reply);
        Until("No fresh sample for matched response", [&] {
            client.Tick();
            return client.Status.RoundTripMilliseconds >= 0;
        });
        Check(client.Status.State == ClientState::Connected && client.Status.RoundTripMilliseconds >= 20.0 &&
              client.Status.RoundTripMilliseconds < 5000.0, "RTT did not include delayed server processing");
    };
    acknowledge("joined test-match 1 1");
    Check(client.Status.RoundTripMilliseconds >= 140.0, "Delayed response used the retry send time");
    peer.Send(source, "joined test-match 1 1"); // Old response while the retry is outstanding.
    std::this_thread::sleep_for(25ms);
    client.Tick();
    Check(client.Status.State == ClientState::Connected && client.Status.RoundTripMilliseconds < 0,
          "An earlier response measured a different send");
    acknowledge("joined test-match 1 2");
    peer.Send(source, "joined test-match 1 1");
    peer.Send(source, "joined test-match 1 2");
    std::this_thread::sleep_for(25ms);
    client.Tick();
    Check(client.Status.State == ClientState::Connected && client.Status.RoundTripMilliseconds < 0,
          "Duplicate or reordered acknowledgement yielded a new sample");
    waitForSend();
    Check(packet == "join test-match 1 3", "Heartbeat reused a sequence");
    std::this_thread::sleep_for(25ms);
    acknowledge("joined test-match 1 3");
    std::cout << "PASS matched UDP RTT, duplicate, malformed, reordered and unsolicited replies\n";
}

void Exercise(const char* sdk, const ServerHostAPI& host, const ClientHostAPI& game) {
    const auto port = Peer{}.Bind();
    World serverWorld(sdk, ScriptExecutionDomain::Server), world1(sdk), world2(sdk), extra(sdk);
    ExerciseRoundTrip(extra, game);
    {
        Client invalid(extra, game, port, 0);
        Check(invalid.Status.State == ClientState::Failed && !invalid.Data, "Accepted index zero");
    }
    {
        Client invalid(extra, game, port, 1, "test-match", "0.0.0.0");
        Check(invalid.Status.State == ClientState::Failed && !invalid.Data, "Non-loopback address accepted");
    }
    {
        Server server(serverWorld, host, port);
        Check(server.Status.State == ServerHostState::Ready, "Server not ready");
        auto first = std::make_unique<Client>(world1, game, port, 1);
        auto second = std::make_unique<Client>(world2, game, port, 2);
        first->Tick();
        second->Tick();
        server.Tick(Phase::Starting);
        Check(!server.Status.Players && first->Status.State == ClientState::Connecting &&
              second->Status.State == ClientState::Connecting, "Clients admitted without approval");
        {
            Peer early;
            early.Bind();
            early.Send(port, "join test-match 9 1");
#if defined(__APPLE__)
            Check(LoopbackMarkerReceived(early.Handle), "Pre-admission loopback marker missing");
#endif
            server.Tick(); // Discard any packets queued before admission was authorized.
            Check(!server.Status.Players && !early.Received("joined test-match 9 1"), "Queued join admitted");
        }
        Until("Two clients did not connect", [&] {
            first->Tick();
            second->Tick();
            server.Tick();
            return server.Status.Players == 2 && first->Status.State == ClientState::Connected &&
                   second->Status.State == ClientState::Connected;
        });
        auto probe = [&](std::string_view request, std::string_view expected) {
            Peer query;
            query.Bind();
            query.Send(port, request);
            Until("Probe did not receive response", [&] { server.Tick(); return query.Received(expected); });
        };
        probe("ping", "pong");
        probe("instance", "test-match");
        probe("players", "2");
        {
            Peer other;
            other.Bind();
            other.Send(port, "leave test-match 1");
            server.Tick();
            Check(server.Status.Players == 2 && !other.Received("left"), "Unrelated endpoint released a seat");
        }
        {
            Client wrong(extra, game, port, 3, "other-match");
            Until("Wrong instance not rejected", [&] {
                wrong.Tick();
                server.Tick();
                return wrong.Status.State == ClientState::Failed;
            });
            Check(wrong.Status.Code == "INSTANCE_MISMATCH" && server.Status.Players == 2, "Wrong match was joined");
        }
        {
            Client duplicate(extra, game, port, 1);
            Until("Duplicate client not rejected", [&] {
                duplicate.Tick();
                server.Tick();
                return duplicate.Status.State == ClientState::Failed;
            });
            Check(duplicate.Status.Code == "JOIN_REJECTED" && server.Status.Players == 2, "Slot was taken over");
        }
        // A third source vanishes without Stop. The two live clients must keep
        // their slots via real acknowledgements and never count twice.
        probe("join test-match 3 7", "joined test-match 3 7");
        Check(server.Status.Players == 3, "Third player was not counted");
        const auto start = Clock::now();
        Until("Silent peer did not expire", [&] {
            first->Tick();
            second->Tick();
            server.Tick();
            Check(first->Status.State == ClientState::Connected && second->Status.State == ClientState::Connected,
                  "Lost a live client during heartbeat");
            return server.Status.Players == 2;
        }, 8s);
        Check(Clock::now() - start >= 4500ms, "Silent peer expired too early");
        first.reset();
        Until("First leave not counted", [&] { server.Tick(); return server.Status.Players == 1; });
        probe("players", "1");
        server.Tick(Phase::Draining);
        Peer newcomer;
        newcomer.Bind();
        newcomer.Send(port, "join test-match 4 1");
        server.Tick(Phase::Draining);
        Check(server.Status.State == ServerHostState::Draining && server.Status.Players == 1 &&
              !newcomer.Received("joined test-match 4 1"), "Draining accepted a player or ended early");
        second.reset();
        Until("Last client did not finish drain", [&] {
            server.Tick(Phase::Draining);
            return server.Status.State == ServerHostState::Drained && !server.Status.Players;
        });
        std::cout << "PASS test-match: 0 -> 2 -> 3 -> 2 -> 1 -> 0, duplicate and mismatch rejected\n";
    }
    Peer{}.Bind(port);
    {
        auto server = std::make_unique<Server>(serverWorld, host, port);
        Check(server->Status.State == ServerHostState::Ready, "Restart did not bind");
        server->Tick();
        Client lost(world1, game, port, 1);
        Until("Cannot reconnect", [&] {
            lost.Tick();
            server->Tick();
            return lost.Status.State == ClientState::Connected;
        });
        server.reset();
        Peer delayed;
        Client expired(extra, game, delayed.Bind(), 1);
        expired.Tick();
        std::string request;
        std::uint16_t source = 0;
        Until("Missing probe for timeout test", [&] { return delayed.Receive(request, source); });
        Check(request == "join test-match 1 1", "Unexpected probe for timeout test");
        Client absent(world2, game, port, 2);
        const auto start = Clock::now();
        Until("Client timeout missing", [&] {
            if (lost.Status.State != ClientState::Failed) lost.Tick();
            if (absent.Status.State != ClientState::Failed) absent.Tick();
            return lost.Status.State == ClientState::Failed && absent.Status.State == ClientState::Failed;
        }, 8s);
        Check(lost.Status.Code == "CONNECTION_LOST" && absent.Status.Code == "CONNECT_TIMEOUT" &&
              Clock::now() - start >= 4500ms, "Unexpected timeout semantics");
        delayed.Send(source, "joined test-match 1 1");
        std::this_thread::sleep_for(25ms);
        expired.Tick();
        Check(expired.Status.State == ClientState::Failed && expired.Status.Code == "CONNECT_TIMEOUT" &&
              expired.Status.RoundTripMilliseconds < 0, "An expired acknowledgement revived the connection");
        std::cout << "PASS connection lost and no listener after "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count() << " ms\n";
    }
}

void CheckModule(Library library, unsigned target) {
    using Query = unsigned (*)() noexcept;
    const auto role = reinterpret_cast<Query>(Symbol(library, "GetGameSproutFrameworkTarget"));
    Check(role && role() == target, "Wrong multiplayer module target");
    const auto scripts = reinterpret_cast<fGetScriptModule>(Symbol(library, ScriptModuleEntryName));
    const auto* module = scripts ? scripts() : nullptr;
    Check(module && module->Version == ScriptModuleABIVersion && !module->Count && !module->ModuleCount,
          "Invalid fixture script catalog");
}

void Test(Library clientLibrary, Library serverLibrary, const char* sdk) {
    CheckModule(clientLibrary, 2);
    CheckModule(serverLibrary, 1);
    const auto server = reinterpret_cast<fGetServerHost>(Symbol(serverLibrary, ServerHostEntryName));
    const auto client = reinterpret_cast<fGetClientHost>(Symbol(clientLibrary, ClientHostEntryName));
    const auto* host = server ? server() : nullptr;
    const auto* game = client ? client() : nullptr;
    Check(host && host->Version == ServerHostABIVersion && host->Start && host->Tick && host->Stop, "Server ABI");
    Check(game && game->Version == ClientHostABIVersion && game->Start && game->Tick && game->Stop, "Client ABI");
    Exercise(sdk, *host, *game);
}
}

int main(int argc, char** argv) {
    if (argc != 4) return 2;
#if defined(_WIN32)
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 2;
#endif
    int code = 0;
    Library library = nullptr, serverLibrary = nullptr;
    try {
        const auto path = std::filesystem::absolute(std::filesystem::path(reinterpret_cast<const char8_t*>(argv[2])));
        library = Load(path);
        Check(library != nullptr, "Cannot load multiplayer fixture library");
        serverLibrary = Load(std::filesystem::absolute(std::filesystem::path(reinterpret_cast<const char8_t*>(argv[3]))));
        Check(serverLibrary != nullptr, "Cannot load server fixture library");
        Test(library, serverLibrary, argv[1]);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        code = 1;
    }
    if (serverLibrary && !Unload(serverLibrary)) code = 1;
    if (library && !Unload(library)) code = 1;
#if defined(_WIN32)
    WSACleanup();
#endif
    return code;
}
