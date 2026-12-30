#include "../../Replication/LocalReplication.h"
#include "../../Replication/SceneTransfer.h"
#include "../../Replication/ReliableUdpLink.h"
#include "../../Client/JoinResources.h"
#include <Foundation/StandaloneNet.h>
#include <GameSproutFramework/Scripts.h>
#include <GRuntimeExport.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <deque>
#include <iostream>
#include <map>
#include <memory>
#include <source_location>
#include <stdexcept>
#include <thread>
#include <utility>

struct ReceiptState { std::int32_t Count = 0; };
namespace GameSproutFramework {
template<> struct Schema<ReceiptState> {
    static constexpr std::string_view Name = "ReceiptState";
    static constexpr auto Fields = std::tuple{Describe<&ReceiptState::Count>(Name, "Count", Visibility::Relevant)};
    struct Writer {
        WriteField<&ReceiptState::Count> Count;
        explicit Writer(Detail::Draft<ReceiptState>& draft) : Count(draft) {}
    };
    struct Reader {
        const std::int32_t Count;
        explicit Reader(const ReceiptState& state) : Count(state.Count) {}
    };
    using OwnerReader = Reader;
};
}

namespace {
using namespace GRuntime;
using namespace GameSproutFramework;
using namespace GameSproutHost;
using namespace GPlayer;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Bytes = std::vector<std::uint8_t>;
using Id = std::uint64_t;
constexpr Id Alice = UINT64_MAX, Bob = 0x123456789abcdef0ULL;
constexpr int Message = 901, Burst = 902, Pressure = 903;
constexpr int BigCount = 16, SmallCount = 196;
constexpr auto RulesId = "f1f170f1f170f1f170f1f170f1f170a1";
constexpr auto InboxId = "f1f170f1f170f1f170f1f170f1f170a2";
const ResourceReference Asset{"abc12345678901234567890123456789", 1};

void Check(bool success, const std::string& why, std::source_location where = std::source_location::current()) {
    if (!success) throw std::runtime_error(std::string(where.function_name()) + " line " +
                                           std::to_string(where.line()) + ": " + why);
}

template<class Script>
void Register(IGRuntime& runtime, const char* guid, const char* name, IGameObject* owner = nullptr) {
    ScriptTypeRegistration type;
    type.Info.TypeID = guid;
    type.Info.Name = name;
    type.Info.SourceFile = __FILE__;
    type.Info.Target = Script::GameSproutScriptTarget;
    type.Source = {guid, 1};
    type.CppType = &typeid(Script);
    type.Create = [](IGameObject* object, IGRuntime*) -> IScript* {
        Internal::ScriptConstructionScope binding(object);
        return new Script;
    };
    type.Destroy = [](IScript* script) { delete script; };
    std::string error;
    Check(runtime.RegisterScriptType(type, error), error);
    if (owner) Check(runtime.AddScriptComponent(owner, guid, type.Source, 0, error), error);
}

struct Trace {
    std::map<Id, std::string> EventsById;
    std::vector<Id> Senders;
    bool Measure = false, Fill = false, Recover = false;
    int Uploads = 0, LargeAccepted = 0, Inputs = 0;
    Clock::time_point Consumed;
};
struct Rules final : ServerScript<ReceiptState> {
    std::shared_ptr<Trace> Receipts = std::make_shared<Trace>();
    Rules() { ReplicateSubtree(); }
    void OnCreate(IGRuntime*) override {
        Check(BindPlayerEvents(), "Cannot bind player events");
        Check(RegistClientMessage(Pressure, [this](Id id, const void* bytes, int size) {
            Check(id == Alice && size == 1 && *static_cast<const std::uint8_t*>(bytes) ==
                  std::uint8_t(Receipts->Uploads), "Reordered or misattributed upload");
            ++Receipts->Uploads;
        }), "Cannot register pressure handler");
        Check(RegistClientMessage(Burst, [this](Id id, const void* bytes, int size) {
            Check(SendToClient(id, Burst, bytes, size), "Cannot enqueue burst echo");
        }), "Cannot bind burst receiver");
        Check(RegistClientMessage(Message, [this](Id id, const void* data, int size) {
            Receipts->Senders.push_back(id);
            if (!size) {
                Check(!data && SendToClient(id, Message, nullptr, 0), "Rejected empty reply");
                State.Count += 1;
                Reject();
                return;
            }
            Check(size == 3 && std::string_view(static_cast<const char*>(data), size) == std::string_view("x\0z", 3),
                  "Data was not copied");
            Check(SendToClient(id, Message, data, size), "Cannot echo to sender");
            Check(Broadcast(Message, nullptr, 0), "Cannot broadcast");
        }), "Cannot bind custom receiver");
    }
    void Enter(Id id, char what) {
        const auto handle = Players().FindByPlayerId(id);
        Check(handle && Players().PlayerId(handle) == id && SendToClient(id, Message, &what, 1),
              "Player event preceded admission");
        Receipts->EventsById[id].push_back(what);
    }
    void PlayerConnected(Id id) override { Enter(id, 'C'); }
    void PlayerReconnected(Id id) override { Enter(id, 'R'); }
    void PlayerDisconnected(Id id) override {
        Check(!Players().FindByPlayerId(id), "Disconnected player still valid");
        Receipts->EventsById[id].push_back('D');
    }
    void FixedUpdate(IGRuntime*, float) override {
        auto& trace = *Receipts;
        if (!trace.Measure) return;
        const auto players = Players();
        const auto healthy = players.FindByPlayerId(Bob);
        if (!players.HasControl(healthy)) Check(players.GrantControl(healthy, Self()), "Missing test input grant");
        if (players.ConsumeInput(healthy, Self()).JumpPressed) {
            trace.Consumed = Clock::now();
            auto* marker = GetGameObject()->GetChild(0);
            Check(marker, "Missing input progress marker");
            marker->SetName("Step" + std::to_string(++trace.Inputs));
        }
        Check(players.SetMotion(healthy, Self(), 0.f, trace.Inputs), "Missing input confirmation");
        if (std::exchange(trace.Fill, false)) {
            // No enqueue can be consumed within this script transaction.
            Bytes bytes(MaxMessagePayloadBytes, 7);
            while (trace.LargeAccepted <= BigCount && SendToClient(Alice, Pressure, bytes.data(), int(bytes.size())))
                ++trace.LargeAccepted;
            Check(trace.LargeAccepted == BigCount && !SendToClient(Alice, Pressure, "X", 1) &&
                  !Broadcast(Pressure, "X", 1) && SendToClient(Bob, Pressure, "U", 1),
                  "Full destination leaked a broadcast or blocked an independent unicast");
        }
        if (std::exchange(trace.Recover, false)) Check(Broadcast(Pressure, "R", 1), "Broadcast did not recover");
    }
};

struct Inbox final : ClientScript<> {
    Id SelfId = 0;
    std::string Deliveries;
    bool Reply = false;
    int Pending = 0, Received = 0;
    bool Flood = false, Jump = false;
    int Uploaded = 0, Full = 0, Peak = 0, Large = 0;
    Clock::time_point Submitted;
    std::string Reports;
    void OnCreate(IGRuntime*) override {
        Check(!SendToServer(Message, nullptr, 0), "Early submission accepted");
        Check(RegistServerMessage(Pressure, [this](const void* bytes, int size) {
            if (size == 1) Reports += *static_cast<const char*>(bytes);
            else {
                const auto* data = static_cast<const std::uint8_t*>(bytes);
                Check(size == MaxMessagePayloadBytes && std::all_of(data, data + size,
                      [](auto byte) { return byte == 7; }), "Damaged slow-client message");
                ++Large;
            }
        }), "Cannot install pressure receiver");
        Check(RegistServerMessage(Burst, [this](const void* bytes, int size) {
            const auto* data = static_cast<const std::uint8_t*>(bytes);
            const auto expected = Received < BigCount ? MaxMessagePayloadBytes : 1;
            Check(size == expected && std::all_of(data, data + size,
                  [this](auto value) { return value == Received; }), "Burst echo order or payload changed");
            ++Received;
        }), "Cannot bind burst echo");
        Check(RegistServerMessage(Message, [this](const void* data, int size) {
            SelfId = Players().LocalPlayerId();
            Check(SelfId && Players().Local(), "Message before identity");
            if (!size) {
                Check(!data, "Non-null empty payload");
                Deliveries += 'B';
            } else if (size == 1) {
                Deliveries += *static_cast<const char*>(data);
            } else {
                Check(size == 3 && std::string_view(static_cast<const char*>(data), size) ==
                      std::string_view("x\0z", 3), "Unexpected echo");
                Deliveries += 'E';
            }
        }), "Cannot register client receiver");
    }
    void EarlyUpdate(IGRuntime*, float) override {
        if (Flood) {
            int accepted = 0;
            while (accepted <= 256) {
                const auto sequence = static_cast<std::uint8_t>(Uploaded);
                if (!SendToServer(Pressure, &sequence, 1)) {
                    ++Full;
                    break;
                }
                ++Uploaded;
                ++accepted;
            }
            Peak = std::max(Peak, accepted);
        }
        if (std::exchange(Jump, false)) {
            Submitted = Clock::now();
            Check(Players().DispatchInput(Self(), {{}, true, true}) == InputDispatchResult::Submitted,
                  "Healthy client could not submit input");
        }
        if (Pending) {
            const int end = Pending == BigCount ? BigCount : BigCount + SmallCount;
            for (int n = end - Pending; n < end; ++n) {
                Bytes bytes(n < BigCount ? MaxMessagePayloadBytes : 1, static_cast<std::uint8_t>(n));
                Check(SendToServer(Burst, bytes.data(), static_cast<int>(bytes.size())), "Burst rejected");
            }
            Pending = 0;
        }
        if (!Reply) return;
        Reply = false;
        char bytes[] = {'x', 0, 'z'};
        Check(SendToServer(Message, nullptr, 0) && SendToServer(Message, bytes, 3), "Cannot send");
        bytes[0] = 'y';
    }
};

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
    LocalReplicationServer Host;
    ServerHostLaunch Launch{};
    ServerHostStatus Status{};
    std::shared_ptr<Trace> Listener;
    explicit Server(const char* sdk, bool scripts, bool pressure = false) : Game(sdk, ScriptExecutionDomain::Server) {
        auto* node = scripts ? Scene->CreateGameObject("Inbox") : nullptr;
        if (scripts) {
            Check(node && Scene->BindObjectIdentity(node, 11, Error), Error);
            if (pressure) Check(Scene->CreateGameObject("Step0", node), "Cannot create scene progress node");
            Register<Rules>(*Runtime, RulesId, "Rules", node);
            Register<Inbox>(*Runtime, InboxId, "Inbox", node);
        }
        ReliableUdpLink reserve;
        Check(reserve.Listen(0), reserve.LastError());
        Launch.ListenHost = "127.0.0.1";
        Launch.Transport = "udp";
        Launch.Port = reserve.Port();
        Launch.InstanceID = "player-events";
        reserve.Close();
        Check(Host.Start(*Runtime, *Scene, Asset, Launch, {}).State == ServerHostState::Starting, "No listener");
        Begin();
        Check(Host.Send(ServerHostPhase::Starting, Status, Error), Error);
        if (scripts) {
            auto* rules = node->GetComponent<Rules>();
            Check(rules, "Missing player listener");
            Listener = rules->Receipts;
        }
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
    LocalReplicationClient Client;
    Display(const char* sdk, const Server& server, Admission::Login login, bool hold, std::uint16_t relay = 0)
        : Game(sdk, ScriptExecutionDomain::Client) {
        Loader.Hold = hold;
        Register<Inbox>(*Runtime, InboxId, "Inbox");
        const auto& destination = server.Launch;
        const ClientHostLaunch launch{destination.ListenHost, relay ? relay : destination.Port,
                                      "udp", destination.InstanceID, 999};
        const auto& settings = Runtime->GetProjectSettings();
        Check(Client.Start(*Runtime, *Scene, Asset, launch, settings.PhysicsBackend, settings.SimulationHz,
                           login, &Loader, Error), Error);
    }
    Inbox* Box() {
        auto* node = Scene->FindChild("Inbox");
        return node ? node->GetComponent<Inbox>() : nullptr;
    }
    bool Tick() {
        if (Client.Replaced()) return true;
        if (!Client.Receive(Status, Error)) return false;
        if (Client.CheckingReplacement() || Client.Replaced()) return true;
        if (Client.NeedsExecution()) {
            Begin();
            Check(Client.ExecutionStarted(Error), Error);
        }
        if (Status.State == ClientHostState::Connected) Step();
        return Client.Send(Error);
    }
};

void Lifecycle(const char* sdk) {
    Server server(sdk, true);
    auto& events = server.Listener->EventsById;
    std::vector<std::unique_ptr<Display>> clients;
    auto add = [&](Id player, Id attempt, bool hold = false) -> Display& {
        clients.emplace_back(std::make_unique<Display>(sdk, server, Admission::Login{player, attempt}, hold));
        return *clients.back();
    };
    auto wait = [&](auto predicate, std::source_location where = std::source_location::current()) {
        const auto end = Clock::now() + 6s;
        while (!predicate()) {
            Check(Clock::now() < end, "Lifecycle timeout. A=" + events[Alice] + ", B=" + events[Bob], where);
            server.Tick();
            for (auto& player : clients) Check(player->Tick(), player->Error);
            std::this_thread::sleep_for(1ms);
        }
    };

    auto& first = add(Alice, 1);
    auto& other = add(Bob, 1);
    wait([&] { return first.Box() && other.Box() && first.Box()->Deliveries == "C" && other.Box()->Deliveries == "C"; });
    Check(first.Box()->SelfId == Alice && other.Box()->SelfId == Bob, "Player identity mismatch");
    first.Box()->Reply = true;
    wait([&] { return first.Box() && other.Box() && first.Box()->Deliveries == "CEB" && other.Box()->Deliveries == "CB"; });
    Check(server.Listener->Senders == std::vector<Id>{Alice, Alice}, "Invalid sender or reentrant delivery");

    first.Box()->Pending = BigCount;
    wait([&] { return first.Box() && first.Box()->Received == BigCount; });
    first.Box()->Pending = SmallCount;
    wait([&] { return first.Box() && first.Box()->Received == BigCount + SmallCount; });
    Check(!other.Box()->Received && server.Status.Players == 2, "Burst escaped unicast or disconnected a peer");

    auto& duplicate = add(Alice, 1);
    const auto until = Clock::now() + 3s;
    while (duplicate.Tick()) {
        Check(Clock::now() < until, "Duplicate attempt silently displaced the original");
        server.Tick();
        std::this_thread::sleep_for(1ms);
    }
    Check(duplicate.Error.find("LOGIN_REJECTED") != std::string::npos, duplicate.Error);
    clients.pop_back();

    auto& waiting = add(Alice, 2, true);
    wait([&] { return first.Client.Replaced() && waiting.Loader.Begun; });
    Check(events[Alice] == "C" && server.Status.Players == 1, "Premature replacement event");
    auto& winner = add(Alice, 3);
    wait([&] { return waiting.Client.Replaced() && winner.Box() && winner.Box()->Deliveries == "R"; });
    Check(first.Loader.Cancelled && waiting.Loader.Cancelled && events[Alice] == "CR" &&
          events[Bob] == "C" && server.Status.Players == 2, "Superseded login survived or affected another player");
    auto& failed = add(Alice, 4, true);
    wait([&] { return winner.Client.Replaced() && failed.Loader.Begun; });
    clients.pop_back();
    wait([&] { return events[Alice] == "CRD"; });
    auto& rejoin = add(Alice, 5);
    wait([&] { return rejoin.Box() && rejoin.Box()->Deliveries == "R"; });
    clients.pop_back();
    wait([&] { return events[Alice] == "CRDRD"; });
    auto& earlyExit = add(14, 6, true);
    wait([&] { return earlyExit.Loader.Begun; });
    clients.pop_back();
    auto& fresh = add(14, 7);
    wait([&] { return fresh.Box() && fresh.Box()->Deliveries == "C"; });
    server.Drain();
    Check(events[Alice] == "CRDRD" && events[Bob] == "CD" && events[14] == "CD", "Wrong drain notifications");
    std::cout << "PASS 64-bit identity, rollback, first packet, unicast + broadcast, 16 x 64KiB and 196 small frames, duplicate attempt, "
                 "two replacements during loading, failed transfer, reconnect and drain\n";
}

void PressureCheck(const char* sdk) {
    Server server(sdk, true, true);
    Display noisy(sdk, server, {Alice, 21}, false), normal(sdk, server, {Bob, 22}, false);
    auto& trace = *server.Listener;
    auto tick = [&](bool hold) {
        const auto start = Clock::now();
        const int before = trace.Uploads;
        server.Tick();
        const auto elapsed = Clock::now() - start;
        Check(trace.Uploads - before <= 8, "Exceeded the per-connection host dispatch budget");
        if (hold) {
            // Keep the transport and producer alive. Stop consuming the
            // server stream on this client alone, including live scene ACKs.
            noisy.Step();
            Check(noisy.Client.Send(noisy.Error), noisy.Error);
        } else {
            const int prior = noisy.Box() ? noisy.Box()->Large : 0;
            Check(noisy.Tick(), noisy.Error);
            if (auto* box = noisy.Box())
                Check((box->Large - prior) * MaxMessagePayloadBytes <= MaxMessageDispatchBytes,
                      "Client exceeded the payload dispatch budget");
        }
        Check(normal.Tick(), normal.Error);
        if (trace.Measure)
            Check(normal.Box() && noisy.Box() && server.Status.Players == 2 &&
                  !normal.Client.CheckingReplacement() && !noisy.Client.CheckingReplacement(),
                  "Active peer lost admission under pressure");
        std::this_thread::sleep_for(1ms);
        return std::chrono::duration<double, std::micro>(elapsed).count();
    };
    while (!normal.Box() || !noisy.Box() || normal.Box()->Deliveries != "C" || noisy.Box()->Deliveries != "C")
        tick(false);
    trace.Measure = true;
    while (!normal.Client.HasControl()) tick(false);
    trace.Fill = noisy.Box()->Flood = true;
    double serverMicros = 0, serverMax = 0, inputMicros = 0, inputMax = 0;
    int rounds = 0, peakDispatch = 0;
    constexpr int samples = 12;
    for (int n = 1; n <= samples; ++n) {
        normal.Box()->Jump = true;
        const auto target = "Step" + std::to_string(n);
        do {
            const int before = trace.Uploads;
            const auto micros = tick(true);
            ++rounds;
            serverMicros += micros;
            serverMax = std::max(serverMax, micros);
            peakDispatch = std::max(peakDispatch, trace.Uploads - before);
            Check(noisy.Box()->Large == 0, "Stalled client consumed data");
        } while (!normal.Scene->FindChild("Inbox")->FindChild(target));
        Check(trace.Inputs == n && !normal.Box()->Jump && trace.Consumed >= normal.Box()->Submitted,
              "Missed or duplicated input");
        const auto latency = std::chrono::duration<double, std::micro>(trace.Consumed - normal.Box()->Submitted).count();
        inputMicros += latency;
        inputMax = std::max(inputMax, latency);
    }
    Check(trace.Uploads > 0 && noisy.Box()->Peak == 256 && noisy.Box()->Full == rounds &&
          trace.LargeAccepted == BigCount && normal.Box()->Reports == "U" && !normal.Box()->Large,
          "Expected full queues, a rejected broadcast and an independent healthy unicast");
    noisy.Box()->Flood = false;
    trace.Recover = true;
    while (trace.Uploads < noisy.Box()->Uploaded || noisy.Box()->Large < BigCount ||
           noisy.Box()->Reports.empty() || normal.Box()->Reports == "U") tick(false);
    Check(trace.Uploads == noisy.Box()->Uploaded && noisy.Box()->Large == BigCount &&
          noisy.Box()->Reports == "R" && normal.Box()->Reports == "UR" && server.Status.Players == 2,
          "Dropped accepted traffic or leaked part of the failed broadcast");
    std::cout << "PASS slow-peer isolation: server rounds=" << rounds << " mean/max us=" << serverMicros / rounds
              << "/" << serverMax << ", consumed inputs and replicated scene changes=" << trace.Inputs
              << " input mean/max us=" << inputMicros / samples << "/" << inputMax
              << ", peak queued upstream messages=" << noisy.Box()->Peak
              << " downstream payload bytes=" << trace.LargeAccepted * MaxMessagePayloadBytes
              << ", upstream backpressure=" << noisy.Box()->Full << " delivered=" << trace.Uploads
              << " peak dispatched/tick=" << peakDispatch << ", no partial broadcast, recovery verified\n";
    server.Drain();
}

// Stop the old client pump with a real page on the wire. When it restarts,
// both that page and the transport terminal may arrive in one Net.Update.
void Backlog(const char* sdk) {
    enum class PauseAt { Initial, CatchUp, Live, OrdinaryClose };
    for (auto point : {PauseAt::Initial, PauseAt::CatchUp, PauseAt::Live, PauseAt::OrdinaryClose}) {
        Server server(sdk, true);
        Display old(sdk, server, {Alice, 14}, false);
        const auto end = Clock::now() + 6s;
        auto step = [&] {
            Check(Clock::now() < end, "Timed out while waiting for the old client");
            std::this_thread::sleep_for(1ms);
        };
        if (point == PauseAt::Initial || point == PauseAt::OrdinaryClose) {
            // Pump the handshake without asking the server to build any pages.
            for (int i = 0; i < 40; ++i) {
                Check(server.Host.Receive(ServerHostPhase::Serving, server.Error), server.Error);
                Check(old.Tick(), old.Error);
                step();
            }
            Check(old.Client.JoinProgress() == 0, "Client already saw the first page");
        } else {
            while (!old.Runtime->IsScriptExecutionEnabled() ||
                   (point == PauseAt::Live && old.Status.State != ClientHostState::Connected)) {
                server.Tick();
                Check(old.Tick(), old.Error);
                step();
            }
            if (point == PauseAt::Live) server.Scene->FindChild("Inbox")->SetName("AfterAdmission");
        }
        const auto progress = old.Client.JoinProgress();
        for (int i = 0; i < 20; ++i) {
            server.Tick();
            step();
        }
        if (point == PauseAt::OrdinaryClose) {
            server.Drain();
            while (old.Tick()) {
                Check(!old.Client.Replaced(), "Ordinary close misreported as a replacement");
                step();
            }
            Check(old.Error.find("connection closed") != std::string::npos, old.Error);
            continue;
        }
        Display next(sdk, server, {Alice, 15}, false);
        while (next.Status.State != ClientHostState::Connected) {
            server.Tick();
            Check(next.Tick(), next.Error);
            step();
        }
        while (!old.Client.Replaced()) {
            server.Tick();
            Check(old.Tick(), old.Error);
            Check(next.Tick(), next.Error);
            step();
        }
        Check(old.Client.JoinProgress() == progress && old.Loader.Cancelled && server.Status.Players == 1 &&
              server.Listener->EventsById[Alice] == (point == PauseAt::Live ? "CR" : "C"),
              "Retired client consumed a buffered page or disturbed its replacement");
        server.Drain();
    }
    std::cout << "PASS terminal behind Initial, CatchUp and Live pages, ordinary disconnect distinguished\n";
}

// Load fixture: one real server, one port, independent reliable sockets,
// Framework sessions and empty client scenes. Group sockets by network owner
// instead of creating a transport worker, renderer or GPU device per user.
struct Socket final : Foundation::IReliableUdper, Game {
    ReplicationSession Session;
    Admission::Login Login;
    std::uint64_t Seat = 0;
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
        // Only small login controls and scene ACKs are sent by this fixture.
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
    void Prepare(Admission::Token token) {
        std::vector<ResourceReference> assets;
        Check(Session.TakeSceneResources(token, assets, Error) && assets.empty(), "Non-empty scene");
        bool done = false;
        while (!done) Check(Session.ApplyReceivedScene(token, done, Error), Error);
    }
    void Process(const Bytes& frame) {
        if (!Seat) {
            Seat = Admission::ReadSeat({reinterpret_cast<const char*>(frame.data()), frame.size()}, Login);
            Check(Seat && Session.BeginClient(*Runtime, *Scene, Asset.Guid, Seat, Login.PlayerId, Error), Error);
        } else if (Admission::ReadControl(frame, Admission::Start)) {
            Check(!Ready, "Unexpected restart");
        } else if (const auto token = Admission::ReadControl(frame, Admission::Complete)) {
            Prepare(*token);
            Write(Admission::Control(Admission::ClientSceneReady, *token));
        } else if (Admission::ReadControl(frame, Admission::Ready)) {
            Check(!Ready, "Duplicate admission");
            Ready = true;
        } else if (Session.IsPlayerFrame(frame)) {
            Check(Ready && Session.ApplyPlayerFrame(frame, Error), Error);
        } else if (Session.IsClockFrame(frame)) {
            Check(Ready && Session.ApplyClockFrame(0, frame, Error), Error);
        } else {
            Bytes ack;
            SceneReceiveResult page;
            Check(Session.ReceiveScene(frame, ack, page, Error), Error);
            if (page.Phase != ScenePagePhase::Initial) Prepare(page.Token);
            Write(ack);
        }
    }
    bool Pump() {
        while (!Frames.empty()) {
            Process(Frames.front());
            Frames.pop_front();
        }
        return Ready && !Gone && Session.RosterReady() && Session.LocalPlayerId() == Login.PlayerId;
    }
};

// Only the late join goes through this relay. Hold the first roster after
// READY, replay the first page and independently release the remaining pages.
template<class Pump>
void FirstRoster(const char* sdk, Server& server, Pump population) {
    ReliableUdpLink up, down;
    Check(up.Connect(server.Launch.Port) && down.Listen(0), "No late-join relay");
    Display late(sdk, server, {Bob, 19}, false, down.Port());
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
            else if (holding && (!held.empty() || ReplicationSession::IsPlayerFrame(event.Data)))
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
    while (held.size() < 3) tick();
    const auto progress = late.Client.JoinProgress();
    Check(ReplicationSession::IsPlayerFrame(held[0]) && ReplicationSession::IsPlayerFrame(held[1]) &&
          down.Send(local, held[0]), "Missing multi-page roster");
    while (late.Client.JoinProgress() == progress) tick();
    Check(late.Client.JoinProgress() == progress + 1 && late.Status.State == ClientHostState::Connecting &&
          !late.Client.HasControl(), "First roster page exposed partial admission");
    Check(down.Send(local, held[0]) && down.Send(local, held[1]), "Cannot replay roster page");
    while (late.Client.JoinProgress() == progress + 1) tick();
    Check(late.Client.JoinProgress() == progress + 2 && late.Status.State == ClientHostState::Connecting,
          "Duplicate page renewed admission progress");
    for (std::size_t i = 2; i < held.size(); ++i) Check(down.Send(local, held[i]), down.LastError());
    held.clear();
    holding = false; // Also release pages arriving after the buffered subset.
    while (late.Status.State != ClientHostState::Connected) tick();
    Check(!late.Client.HasControl() && server.Status.Players == 514, "Empty player could not join without control");
    std::cout << "PASS 514th client waits for the first complete roster, duplicate page does not advance progress\n";
}

void Population(const char* sdk) {
    Server server(sdk, false);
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
        Check(clients.back()->Seat == old->Seat, "Replacing a player changed their seat");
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

void CheckLifecycle(const char* sdk) { Lifecycle(sdk); Backlog(sdk); }
void CheckPressure(const char* sdk) { PressureCheck(sdk); }
void CheckPopulation(const char* sdk) { Population(sdk); }
