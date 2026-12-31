#include <Transport/ServiceLink.h>
#include <Transport/AdmissionTicket.h>
#include <Transport/ReliableUdpLink.h>
#include <Transport/StartupResources.h>
#include <Foundation/StandaloneNet.h>
#include <GFrameworkApi.h>
#include <Session.h>
#include <GRuntimeExport.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace GRuntime;
using namespace GFramework;
using namespace GameSproutHost;
using namespace GFramework::Transport;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Bytes = std::vector<std::uint8_t>;
using Id = std::uint64_t;
constexpr Id Alice = UINT64_MAX, Bob = 0x123456789abcdef0ULL;
const ResourceReference Asset{"abc12345678901234567890123456789", 1};

void Check(bool success, const std::string& why, std::source_location where = std::source_location::current()) {
    if (!success) throw std::runtime_error(std::string(where.function_name()) + " line " +
                                           std::to_string(where.line()) + ": " + why);
}

struct Game {
    std::unique_ptr<IGRuntime> Runtime;
    IScene* Scene;
    std::string Error;
    Game(const char* sdk, ScriptExecutionDomain domain) : Runtime(Export(sdk)) {
        Check(Runtime && Runtime->SetScriptExecutionDomain(domain, Error), Error);
        Scene = Runtime->CreateScene("World");
        Check(Scene, "Cannot create empty scene");
    }
    void Begin() {
        Scene->SetSimulationEnabled(true);
        Check(Runtime->BeginExecution(Error), Error);
    }
    void Step() {
        const float dt = 1.f / Runtime->GetProjectSettings().SimulationHz;
        Runtime->AdvanceFrame(dt, 1, dt, 0);
        Runtime->CompleteInputFrame();
        Check(Runtime->EndFrame(Error), Error);
    }
    ~Game() {
        if (Runtime->IsScriptExecutionEnabled()) Runtime->EndExecution(Error);
    }
};

struct Server : Game {
    ServerTransport Host;
    ServerHostLaunch Launch{};
    ServerHostStatus Status{};
    explicit Server(const char* sdk) : Game(sdk, ScriptExecutionDomain::Server) {
        ReliableUdpLink reserve;
        Check(reserve.Listen(0), reserve.LastError());
        Launch.ListenHost = "127.0.0.1";
        Launch.Transport = "udp";
        Launch.Port = reserve.Port();
        Launch.InstanceID = "player-events";
        reserve.Close();
        Check(Host.Start(*Runtime, Asset, Launch, {}).State == ServerHostState::Starting, "No listener");
        Begin();
        Check(Host.Send(ServerHostPhase::Starting, Status, Error), Error);
    }
    void Tick() {
        Check(Host.Receive(ServerHostPhase::Serving, Error), Error);
        Step();
        Check(Host.Send(ServerHostPhase::Serving, Status, Error), Error);
    }
    void Drain() {
        Check(Host.Receive(ServerHostPhase::Draining, Error) && Host.Send(ServerHostPhase::Draining, Status, Error)
              && !Status.Players && Status.State == ServerHostState::Drained, Error);
    }
};

struct Load final : IJoinResources {
    bool Hold = false, Begun = false, Cancelled = false;
    bool Begin(std::span<const ResourceReference>, std::string&) override { Begun = true; return true; }
    bool Poll(bool& done, std::string&) override { done = !Hold; return !Cancelled; }
    std::uint64_t Progress() const noexcept override { return 1; }
    void Cancel() noexcept override { Cancelled = true; }
};

struct Display : Game {
    Load Loader;
    ClientHostStatus Status;
    std::function<void(IServices&)> Register;
    ClientTransport Client;
    Display(const char* sdk, const Server& server, Admission::Login login, bool hold, std::uint16_t relay = 0)
        : Game(sdk, ScriptExecutionDomain::Client) {
        Loader.Hold = hold;
        const auto& destination = server.Launch;
        const ClientHostLaunch launch{destination.ListenHost, relay ? relay : destination.Port,
                                      "udp", destination.InstanceID, 999};
        const auto& settings = Runtime->GetProjectSettings();
        Check(Client.Start(*Runtime, Asset, launch, settings.PhysicsBackend, settings.SimulationHz,
                           login, &Loader, Error), Error);
    }
    bool Tick() {
        if (Client.Replaced()) return true;
        if (!Client.Receive(Status, Error)) return false;
        if (Client.CheckingReplacement() || Client.Replaced()) return true;
        if (Client.NeedsExecution()) {
            Check(Client.BeginClient(Error), Error);
            if (Register) Register(*GetServices(Runtime.get()));
            Begin();
            Check(Client.ExecutionStarted(Error), Error);
        }
        if (Status.State == ClientHostState::Connected) Step();
        return Client.Send(Error);
    }
};

template<class Tick, class Complete>
void Wait(Tick tick, Complete complete, std::source_location where = std::source_location::current()) {
    const auto end = Clock::now() + 8s;
    while (!complete()) {
        Check(Clock::now() < end, "Timed out waiting for player stream", where);
        tick();
        std::this_thread::sleep_for(1ms);
    }
}

struct Log {
    std::map<Id, std::string> Events;
    std::string Bytes;
    bool Valid = true;
};

void Observe(IServices& services, std::shared_ptr<Log> log) {
    auto* players = services.GetPlayers();
    players->RegistPlayerEvent(ePlayerEvent::Connected, [players, log](IPlayer* player) {
        log->Valid &= players->QueryPlayer(player->Guid()) == player;
        log->Events[player->Guid()] += 'C';
    });
    players->RegistPlayerEvent(ePlayerEvent::Disconnected, [players, log](IPlayer* player) {
        log->Valid &= !players->QueryPlayer(player->Guid());
        log->Events[player->Guid()] += 'D';
    });
}

void Lifecycle(const char* sdk) {
    {
        struct Audit final : IRuntimeLogListener {
            std::vector<std::string> Records;
            void OnRuntimeLog(const RuntimeLogRecord& row) override {
                if (row.Level == RuntimeLogLevel::Trace && row.Message.starts_with("[Game:"))
                    Records.push_back(row.Message);
            }
        } audit;
        Game solo(sdk, ScriptExecutionDomain::Client);
        Check(solo.Runtime->RegisterLogListener(&audit), "Cannot register client log listener");
        Session session;
        Check(session.BeginClient(*solo.Runtime, solo.Error), solo.Error);
        auto* local = GetServices(solo.Runtime.get());
        Check(local && local->GetPlayers() && !local->GetPlayers()->QueryPlayer(Alice) &&
              !local->GetServerService() && local->GetClientService() && !local->GetClientService()->GetLocalPlayer() &&
              local->GetLogService() && !local->GetDBService() && !local->GetRedisService(), "Wrong offline client role");
        solo.Begin();
        local->GetLogService()->LogAsync(42, "queued");
        local->GetLogService()->LogSync(41, "immediate");
        Check(audit.Records == std::vector<std::string>{"[Game:41] immediate"}, "Wrong synchronous client log");
        Check(session.Pump(solo.Error), solo.Error);
        Check(audit.Records == std::vector<std::string>{"[Game:41] immediate", "[Game:42] queued"},
              "Client pump lost or reordered async log");
        solo.Step();
        Check(solo.Runtime->EndExecution(solo.Error), solo.Error);
        Check(GetServices(solo.Runtime.get()) == local, "Client service lost before host shutdown");
        session.Reset();
        Check(!GetServices(solo.Runtime.get()), "Client registration leaked");
        solo.Runtime->UnregisterLogListener(&audit);
    }
    Server server(sdk);
    auto* services = GetServices(server.Runtime.get());
    Check(services && services->GetServerService() && !services->GetClientService() &&
          services->GetLogService() && services->GetDBService() && services->GetRedisService(), "Wrong server role");
    const auto owner = std::this_thread::get_id();
    auto unavailable = std::make_shared<int>(0);
    services->GetDBService()->LoadDB(Alice, [unavailable, owner](eDBResult result, IDB* db) {
        if (result == eDBResult::ServiceUnavailable && !db && owner == std::this_thread::get_id()) ++*unavailable;
    });
    services->GetRedisService()->SetAsync("fixture", "value", [unavailable, owner](eRedisResult result) {
        if (result == eRedisResult::ServiceUnavailable && owner == std::this_thread::get_id()) ++*unavailable;
    });
    Check(*unavailable == 0, "Missing provider completed synchronously");
    Check(server.Host.Receive(ServerHostPhase::Serving, server.Error), server.Error);
    Check(*unavailable == 2, "Data services were not pumped on the owner before the next server step");
    server.Step();
    Check(server.Host.Send(ServerHostPhase::Serving, server.Status, server.Error), server.Error);
    auto log = std::make_shared<Log>();
    Observe(*services, log);
    auto* sender = services->GetServerService();
    // The first bytes enter the queue from inside CommitPeer. The host must
    // publish READY and the entire initial roster first.
    services->GetPlayers()->RegistPlayerEvent(ePlayerEvent::Connected, [sender](IPlayer* player) {
        sender->SendToPlayer(player->Guid(), "hi", 2);
    });
    sender->RegistReceiver([sender, log](IPlayer* player, const void* data, int size) {
        log->Bytes.append(static_cast<const char*>(data), size);
        sender->SendToPlayer(player->Guid(), data, size);
        return size;
    });
    std::weak_ptr<int> lifetime;
    {
        auto token = std::make_shared<int>(1);
        lifetime = token;
        services->GetPlayers()->RegistPlayerEvent(ePlayerEvent::Disconnected, [token](IPlayer*) {});
    }
    auto attach = [](Display& client) {
        auto local = std::make_shared<Log>();
        client.Register = [local](IServices& service) {
            Observe(service, local);
            auto* stream = service.GetClientService();
            stream->RegistReceiver([stream, local](const void* bytes, int size) {
                local->Valid &= stream->GetLocalPlayer() != nullptr;
                local->Bytes.append(static_cast<const char*>(bytes), size);
                return size;
            });
        };
        return local;
    };
    auto first = std::make_unique<Display>(sdk, server, Admission::Login{Alice, 1}, false);
    auto a = attach(*first);
    Display other(sdk, server, {Bob, 2}, false);
    auto b = attach(other);
    auto tick = [&] {
        server.Tick();
        Check(other.Tick(), other.Error);
        if (first) Check(first->Tick(), first->Error);
    };
    Wait(tick, [&] { return a->Bytes == "hi" && b->Bytes == "hi" && b->Events[Alice] == "C"; });
    Check(log->Events[Alice] == "C" && log->Events[Bob] == "C" && server.Status.Players == 2,
          "Missing player or premature first delivery");
    char data[]{'x', '\0', 'y'};
    GetServices(first->Runtime.get())->GetClientService()->SendToServer(data, 3);
    data[0] = '!';
    Wait(tick, [&] { return a->Bytes.size() == 5; });
    Check(a->Bytes == std::string("hix\0y", 5) && log->Bytes == std::string("x\0y", 3) && b->Bytes == "hi",
          "Sender memory borrowed too long or echo misrouted");

    Display duplicate(sdk, server, {Alice, 1}, false);
    bool rejected = false;
    Wait([&] { tick(); rejected = !duplicate.Tick(); }, [&] { return rejected; });
    Check(duplicate.Error.find("LOGIN_REJECTED") != std::string::npos &&
          server.Status.Players == 2 && log->Events[Alice] == "C", "Duplicate attempt replaced a player");

    auto next = std::make_unique<Display>(sdk, server, Admission::Login{Alice, 3}, true);
    auto successor = attach(*next);
    auto replace = [&] { tick(); Check(next->Tick(), next->Error); };
    Wait(replace, [&] { return first->Client.Replaced() && next->Loader.Begun && b->Events[Alice] == "CD"; });
    Check(first->Loader.Cancelled && !GetServices(first->Runtime.get()) && a->Events[Alice] == "CD" &&
          log->Events[Alice] == "CD" && !services->GetPlayers()->QueryPlayer(Alice) &&
          server.Status.Players == 1 && successor->Events.empty(), "Retained a disconnected lifetime");
    next->Loader.Hold = false;
    Wait(replace, [&] { return successor->Bytes == "hi" && b->Events[Alice] == "CDC"; });
    Check(log->Events[Alice] == "CDC" && successor->Events[Alice] == "C" && server.Status.Players == 2,
          "Replacement reused old admission");
    sender->BroadcastToPlayers("!", 1);
    Wait(replace, [&] { return successor->Bytes == "hi!" && b->Bytes == "hi!"; });
    next.reset();
    Wait(tick, [&] { return log->Events[Alice] == "CDCD" && b->Events[Alice] == "CDCD"; });
    Check(server.Status.Players == 1 && !services->GetPlayers()->QueryPlayer(Alice) &&
          !lifetime.expired(), "Ordinary disconnect leaked player or cleared unrelated callbacks");
    server.Drain();
    Check(log->Events[Bob] == "CD" && lifetime.expired() && !GetServices(server.Runtime.get()) &&
          log->Valid && a->Valid && b->Valid && successor->Valid, "Invalid callback order or leaked receiver");
    std::cout << "PASS GUID lifetime, replacement D then C, unicast, broadcast and callback destruction\n";
}

void PressureCheck(const char* sdk) {
    Server server(sdk);
    auto* services = GetServices(server.Runtime.get());
    auto* stream = services->GetServerService();
    auto count = std::make_shared<int>(0);
    auto invalid = std::make_shared<bool>(false);
    stream->RegistReceiver([stream, count, invalid](IPlayer* player, const void* data, int size) {
        if (player->Guid() == Alice) {
            ++*count;
            if (*invalid) return size + 1;
            if (size < 4) return 0;
        }
        const auto used = std::min(4096, size);
        stream->SendToPlayer(player->Guid(), data, used);
        return used;
    });
    Display noisy(sdk, server, {Alice, 21}, false), healthy(sdk, server, {Bob, 22}, false);
    auto receiver = [](Display& client) {
        auto bytes = std::make_shared<Bytes>();
        client.Register = [bytes](IServices& svc) {
            svc.GetClientService()->RegistReceiver([bytes](const void* data, int size) {
                const auto* begin = static_cast<const std::uint8_t*>(data);
                const int used = std::min(1024, size);
                bytes->insert(bytes->end(), begin, begin + used);
                return used;
            });
        };
        return bytes;
    };
    auto a = receiver(noisy);
    auto b = receiver(healthy);
    auto tick = [&] {
        server.Tick();
        Check(noisy.Tick(), noisy.Error);
        Check(healthy.Tick(), healthy.Error);
    };
    Wait(tick, [&] { return noisy.Status.State == ClientHostState::Connected &&
                            healthy.Status.State == ClientHostState::Connected; });
    auto* send = GetServices(noisy.Runtime.get())->GetClientService();
    auto* other = GetServices(healthy.Runtime.get())->GetClientService();
    send->SendToServer("xy", 2);
    Wait(tick, [&] { return *count == 1; });
    other->SendToServer("B", 1);
    Wait(tick, [&] { return *b == Bytes{'B'}; });
    Check(*count == 1 && a->empty(), "Zero consumption spun or blocked another connection");
    send->SendToServer("zw", 2);
    Wait(tick, [&] { return *a == Bytes{'x','y','z','w'}; });
    Bytes burst(256 * 1024);
    for (std::size_t i = 0; i < burst.size(); ++i) burst[i] = static_cast<std::uint8_t>(i);
    send->SendToServer(burst.data(), static_cast<int>(burst.size()));
    Wait(tick, [&] { return a->size() >= burst.size() + 4; });
    Check(std::equal(burst.begin(), burst.end(), a->begin() + 4, a->end()), "Split stream corrupted or duplicated");
    *invalid = true;
    send->SendToServer("bad", 3);
    Check(noisy.Client.Send(noisy.Error), noisy.Error);
    Wait([&] { server.Tick(); Check(healthy.Tick(), healthy.Error); },
         [&] { return !services->GetPlayers()->QueryPlayer(Alice); });
    other->SendToServer("ok", 2);
    Wait([&] { server.Tick(); Check(healthy.Tick(), healthy.Error); }, [&] { return *b == Bytes{'B','o','k'}; });
    Check(server.Status.Players == 1 && services->GetPlayers()->QueryPlayer(Bob), "Bad receiver stopped listener");
    server.Drain();
    std::cout << "PASS partial reads, zero consumption, fragmented stream and single-peer fault containment\n";
}

// Framework sessions and empty client scenes. Group sockets by network owner
// instead of creating a transport worker, renderer or GPU device per user.
struct Socket final : Foundation::IReliableUdper, Game {
    GFramework::Session Service;
    Admission::Login Login;
    PeerTicket Binding{};
    bool Ready = false, Gone = false;
    std::string Hello;
    std::deque<Bytes> Frames;
    Bytes Partial;
    Socket(const char* sdk, Server& server, Foundation::StandaloneNet& owner,
           Admission::Login login) : Game(sdk, ScriptExecutionDomain::Client), Login(login) {
        const auto& dest = server.Launch;
        Hello = Admission::Hello(Admission::HelloPrefix(dest.InstanceID, Asset.Guid, Asset.LocalID),
                                 server.Runtime->GetProjectSettings().PhysicsBackend,
                                 server.Runtime->GetProjectSettings().SimulationHz, Login);
        Check(owner.Api()->LaunchReliableUdper(this, "127.0.0.1", dest.Port), "Cannot start client endpoint");
    }
    void Write(std::span<const std::uint8_t> frame) {
        // Only small login controls are sent by this fixture.
        Check(!frame.empty() && frame.size() <= 65528, "Unexpected control size");
        Bytes message(8);
        for (int i = 0; i < 4; ++i) message[i] = static_cast<std::uint8_t>(frame.size() >> (24 - i * 8));
        message.insert(message.end(), frame.begin(), frame.end());
        Check(Send(message.data(), int(message.size())), "Failed to enqueue control");
    }
    void OnConnected() override { Write({reinterpret_cast<const std::uint8_t*>(Hello.data()), Hello.size()}); }
    void OnDisconnected() override { Gone = true; }
    void OnConnectFailed() override { Gone = true; }
    void OnReceive(const void* data, int size) override {
        auto* bytes = static_cast<const std::uint8_t*>(data);
        auto word = [](const std::uint8_t* p) {
            return (unsigned(p[0]) << 24) | (unsigned(p[1]) << 16) | (unsigned(p[2]) << 8) | p[3];
        };
        Check(size >= 8 && word(bytes + 4) == Partial.size() && word(bytes) <= ReliableUdpLink::MaxFrameBytes,
              "Out-of-order fragment");
        Partial.insert(Partial.end(), bytes + 8, bytes + size);
        Check(Partial.size() <= word(bytes), "Oversized frame");
        if (Partial.size() == word(bytes)) Frames.emplace_back(std::exchange(Partial, {}));
    }
    void Process(const Bytes& frame) {
        const std::string_view wire(reinterpret_cast<const char*>(frame.data()), frame.size());
        if (!Binding.Seat) {
            const auto assigned = Admission::ReadTicket(wire, Admission::Assigned, Login);
            Check(assigned.has_value(), "Missing ticket");
            Binding = *assigned;
            Check(Service.BeginClient(*Runtime, Binding, Error), Error);
            // Raw roster consumers have no scripts or simulation. The
            // relayed 514th client below runs the full execution sequence.
            const auto reply = Admission::Control(Admission::ClientReady, Login, Binding);
            Write({reinterpret_cast<const std::uint8_t*>(reply.data()), reply.size()});
        } else if (!Ready) {
            Check(Admission::ReadTicket(wire, Admission::Ready, Login) == Binding, "Missing or stale READY");
            Ready = true;
        } else if (Service.IsRosterFrame(frame)) {
            Check(Service.ApplyRosterFrame(frame, Error), Error);
        } else {
            throw std::runtime_error("Unexpected traffic on idle player link");
        }
    }
    bool Pump() {
        while (!Frames.empty()) {
            Process(Frames.front());
            Frames.pop_front();
        }
        if (!Ready || Gone || !Service.RosterReady()) return false;
        auto* local = GetServices(Runtime.get())->GetClientService()->GetLocalPlayer();
        return local && local->Guid() == Login.PlayerId;
    }
};

// Only the late join goes through this relay. Hold the first roster after
// READY, replay the first page and independently release the remaining pages.
template<class Pump>
void FirstRoster(const char* sdk, Server& server, Pump population) {
    ReliableUdpLink up, down;
    Check(up.Connect(server.Launch.Port) && down.Listen(0), "No late-join relay");
    auto notifications = std::make_shared<unsigned>(0);
    Display late(sdk, server, {Bob, 19}, false, down.Port());
    late.Register = [notifications](IServices& svc) {
        svc.GetPlayers()->RegistPlayerEvent(ePlayerEvent::Connected, [notifications, services = &svc](IPlayer*) {
            if (!services->GetClientService()->GetLocalPlayer() || !services->GetPlayers()->QueryPlayer(Alice))
                *notifications = UINT32_MAX / 2;
            ++*notifications;
        });
    };
    auto unpublished = [&] {
        return !*notifications && !GetServices(late.Runtime.get())->GetClientService()->GetLocalPlayer();
    };
    std::deque<Bytes> held;
    bool holding = true;
    std::uint32_t remote = 0, local = 0;
    const auto deadline = Clock::now() + 10s;
    auto tick = [&] {
        Check(Clock::now() < deadline, "Timed out while holding the first roster");
        population();
        up.Pump();
        down.Pump();
        ReliableUdpEvent event;
        while (up.Poll(event)) {
            Check(event.Type != ReliableUdpEventType::Disconnected, "Late-join relay lost its upstream");
            if (event.Type == ReliableUdpEventType::Connected) remote = event.Peer;
            else if (holding && (!held.empty() || Session::IsRosterFrame(event.Data)))
                held.push_back(std::move(event.Data));
            else Check(event.Type == ReliableUdpEventType::Frame && down.Send(local, event.Data), "Lost upstream");
        }
        if (remote) while (down.Poll(event)) {
            if (event.Type == ReliableUdpEventType::Connected) local = event.Peer;
            else Check(event.Type == ReliableUdpEventType::Frame && up.Send(remote, event.Data), "Lost client");
        }
        Check(late.Tick(), late.Error);
        std::this_thread::sleep_for(1ms);
    };
    // Tick queues CLIENT_READY after its only receive. Record that milestone
    // before the relay can forward the reply. Holding server frames does not
    // mean the client has already consumed READY from the downstream link.
    while (!late.Runtime->IsScriptExecutionEnabled()) tick();
    const auto reported = late.Client.JoinProgress();
    while (held.size() < 2 || late.Client.JoinProgress() == reported) tick();
    const auto progress = late.Client.JoinProgress();
    Check(progress == reported + 1 && late.Status.State == ClientHostState::Connecting &&
          unpublished(), "READY alone exposed a player before its roster");
    Check(Session::IsRosterFrame(held[0]) && Session::IsRosterFrame(held[1]) &&
          down.Send(local, held[0]), "Missing multi-page roster");
    while (late.Client.JoinProgress() == progress) tick();
    Check(late.Client.JoinProgress() == progress + 1 && late.Status.State == ClientHostState::Connecting &&
          unpublished(), "First roster page exposed partial admission");
    Check(down.Send(local, held[0]), "Cannot replay roster page");
    for (int i = 0; i < 24; ++i) tick();
    Check(late.Client.JoinProgress() == progress + 1 && late.Status.State == ClientHostState::Connecting &&
          unpublished(), "Duplicate page renewed admission progress or published a partial roster");
    for (std::size_t i = 1; i < held.size(); ++i) Check(down.Send(local, held[i]), down.LastError());
    held.clear();
    holding = false; // Also release pages arriving after the buffered subset.
    while (late.Status.State != ClientHostState::Connected) tick();
    Check(*notifications == 514 && server.Status.Players == 514 &&
          GetServices(late.Runtime.get())->GetClientService()->GetLocalPlayer()->Guid() == Bob,
          "Initial callback did not see the complete roster");
    std::cout << "PASS 514th client waits for the first complete roster, duplicate page does not advance progress\n";
}

void Population(const char* sdk) {
    Server server(sdk);
    std::vector<std::unique_ptr<Foundation::StandaloneNet>> owners;
    std::vector<std::unique_ptr<Socket>> clients;
    unsigned launched = 0;
    auto create = [&](Id id) {
        if (launched % 64 == 0) {
            owners.push_back(std::make_unique<Foundation::StandaloneNet>());
            Check(owners.back()->Start(), "No network owner");
        }
        return std::make_unique<Socket>(sdk, server, *owners.back(), Admission::Login{id, ++launched});
    };
    auto wait = [&](Socket* retiring = nullptr) {
        const auto deadline = Clock::now() + 25s;
        for (;;) {
            server.Tick();
            for (auto& net : owners) net->Update();
            std::size_t ready = 0;
            for (auto& client : clients) {
                Check(!client->Gone, "Lost live player " + std::to_string(client->Login.PlayerId));
                if (client->Pump()) ++ready;
            }
            if (ready == clients.size() && server.Status.Players == ready && (!retiring || retiring->Gone)) return;
            Check(Clock::now() < deadline, "Admission timeout at " + std::to_string(clients.size()) +
                  " with " + std::to_string(ready) + " client identities and " +
                  std::to_string(server.Status.Players) + " reported");
            std::this_thread::sleep_for(1ms);
        }
    };
    // Keep all earlier clients alive. One connection batch stays within the
    // transport's pending handshake budget, independently of the online count.
    for (const unsigned target : {33, 256, 513}) {
        while (clients.size() < target) {
            const auto count = std::min<std::size_t>(target, clients.size() + 48);
            while (clients.size() < count) clients.push_back(create(UINT64_MAX - clients.size() * 65537ULL));
            wait();
        }
        auto old = std::move(clients.back());
        clients.back() = create(old->Login.PlayerId);
        wait(old.get());
        Check(clients.back()->Binding.Seat == old->Binding.Seat && clients.back()->Binding.Generation != old->Binding.Generation, "Replacing a player changed their seat");
        std::cout << "PASS " << target << " concurrent admitted UDP users on one listener, replacement confirmed\n";
    }
    FirstRoster(sdk, server, [&] {
        server.Tick();
        for (auto& net : owners) net->Update();
        for (auto& client : clients) Check(client->Pump(), "Lost an admitted player while awaiting roster");
    });
    server.Drain();
}
} // namespace

void CheckLifecycle(const char* sdk) { Lifecycle(sdk); }
void CheckPressure(const char* sdk) { PressureCheck(sdk); }
void CheckPopulation(const char* sdk) { Population(sdk); }
