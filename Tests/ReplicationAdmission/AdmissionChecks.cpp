#include "../../Replication/LocalReplication.h"
#include "../../Client/LocalMultiplayer.h"
#include "../../Replication/ReliableUdpLink.h"
#include <GameSproutFramework/Commands.h>
#include <GameSproutFramework/Replication.h>
#include <GameSproutFramework/Scripts.h>
#include <GRuntimeExport.h>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <thread>
#if defined(_WIN32)
#include <Windows.h>
#else
#include <dlfcn.h>
#if defined(__APPLE__)
#include "../../Platforms/macOS/GameLogic.h"
#endif
#endif

struct GateCall { std::int32_t Index; std::string Note; };
GSF_REQUEST(GateCall, &GateCall::Index, &GateCall::Note)
struct ControlledCall {};
GSF_REQUEST(ControlledCall)
struct Dial { std::int32_t Direction = 0; };
struct SwitchState { std::int32_t Edges = 0; };
struct Signal { std::int32_t Code = 0; };
GSF_REQUEST(Dial, &Dial::Direction)
GSF_REQUEST(SwitchState, &SwitchState::Edges)
GSF_EVENT(Signal, &Signal::Code)

namespace {
using namespace GameSproutHost;
using namespace GRuntime;
using namespace GPlayer;
using GameSproutFramework::Caller;
using GameSproutFramework::Reply;
using Frame = std::vector<std::uint8_t>;
using Session = GameSproutFramework::ReplicationSession;
constexpr int BurstSize = 17;
constexpr int Signals = 11;
using DialStream = GameSproutFramework::CommandStream<Dial, SwitchState>;
using StateSnapshot = GameSproutFramework::CommandSnapshot<SwitchState>;

SwitchState Turn(const SwitchState& previous, const GameSproutFramework::CommandStep<Dial>& step) {
    auto result = previous;
    for (const auto& change : step.Changes) {
        if (change.Pressed & 1) result.Edges = result.Edges * 10 + 1;
        if (change.Released & 1) result.Edges = result.Edges * 10 + 2;
    }
    return result;
}

void Check(bool success, const std::string& why) {
    if (!success) throw std::runtime_error(why);
}

void CheckModule(const char* path, MultiplayerDriver expected) {
#if defined(_WIN32)
    auto module = LoadLibraryA(path);
#elif defined(__APPLE__)
    auto module = OpenMacGameLogic(path);
#else
    auto module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
    Check(module != nullptr, "Cannot load test GameLogic");
    const auto driver = ResolveMultiplayerDriver(module);
    std::string detail;
    bool rejected = false;
    if (expected == MultiplayerDriver::VersionMismatch) {
        LocalMultiplayer client;
        rejected = !client.Resolve(module, {}, detail) && detail.find("version mismatch") != std::string::npos;
    }
#if defined(_WIN32)
    FreeLibrary(module);
#else
    dlclose(module);
#endif
    Check(driver == expected && (expected != MultiplayerDriver::VersionMismatch || rejected),
          "Framework module version did not control admission");
}

void LaunchArguments() {
    std::string error;
    LocalClientOptions base;
    for (const auto* arg : {"--multiplayer", "--port=32000", "--transport=udp",
                            "--instance=sample-1", "--client-index=1"})
        Check(base.Parse(arg, error), error);
    Check(!base.Validate(true, error), "Missing host accepted");
    auto local = base;
    Check(local.Parse("--host=127.0.0.1", error) && local.Validate(false, error) && local.Validate(true, error) &&
          local.ServerName.empty() && local.Launch.Host == "127.0.0.1", "Loopback launch failed");
    constexpr auto direct = "--host=192.0.2.5";
    constexpr auto label = "--server-name=Example = Tokyo \xf0\x9f\x8c\x90";
    auto launch = base;
    Check(launch.Parse(direct, error) && launch.Validate(true, error) &&
          launch.Launch.Host == "192.0.2.5", "Headless direct route lost");
    Check(launch.Parse(label, error) && launch.Validate(false, error) &&
          launch.ServerName == "Example = Tokyo \xf0\x9f\x8c\x90", "Window label lost");
    Check(!launch.Validate(true, error) && !launch.Parse(label, error) &&
          !launch.Parse("--host=192.0.2.6", error) && launch.Launch.Host == "192.0.2.5" &&
          !local.Parse("--direct-ipv4=192.0.2.5", error),
          "Conflicting launch arguments accepted");
    for (const auto* arg : {"--host=", "--host=host", "--host=0.0.0.0",
                            "--host=192.0.2.999", "--host=127.0.1", "--host=127.00.0.1",
                            "--host=224.1.2.3", "--host=192.0.2.255", "--host=192.0.2.1:80",
                            "--server-name=", "--server-name=bad\nline"})
        Check(!base.Parse(arg, error), std::string("Malformed argument accepted: ") + arg);
    for (const auto* arg : {direct, label}) {
        LocalClientOptions offline;
        Check(offline.Parse(arg, error) && !offline.Validate(false, error), "Standalone accepted multiplayer metadata");
    }
    local.Launch.Transport = launch.Launch.Transport = "tcp";
    Check(local.Validate(false, error) && !launch.Validate(false, error), "TCP not restricted to local host");
}

class Root final : public GameSproutFramework::ServerScript<> {
public:
    Root() { ReplicateSubtree(); }
    bool Revoked = false;
    bool Reassign = false;
    GameSproutFramework::PlayerHandle Occupant;
    GameSproutFramework::PlayerInput LastInput;
    int Jumps = 0;
    float JumpDirection = 0;
    int Handled = 0;
    int ControlledCalls = 0;
    bool Timing = false, DialEnabled = false, Emitted = false;
    GameSproutFramework::PeerTimingInfo Latency;
    GameSproutFramework::InputStepMapping Mapping;
    DialStream Stream;
    StateSnapshot Snapshot;
    GameSproutFramework::NetworkIdentity Identity;
    std::function<bool()> Nested;
    std::uint64_t ReplicationOwner(std::uint64_t& peer) const noexcept override {
        peer = Revoked ? 0 : 1;
        return Revoked ? 2 : 1;
    }
    void OnInitialized(IGRuntime*) override {
        Check(HandleControlled<ControlledCall>([this](const Caller&, const ControlledCall&) {
            ++ControlledCalls;
            return Reply::Accept();
        }), "Cannot install controlled handler");
        Check(Handle<GateCall>([this](const Caller& caller, const GateCall& request) {
            if (caller.Standalone() || !Occupant || caller.Player() != Occupant ||
                request.Index != Handled || request.Note != "gate") return Reply::Reject("Wrong caller or order");
            if (++Handled == 1) {
                if (Nested()) return Reply::Reject("Nested server tick");
                GetGameObject()->SetName("GateChanged");
            }
            return request.Index % 2 ? Reply::Reject("TooFar") : Reply::Accept();
        }), "Cannot install request handler");
    }
    void FixedUpdate(IGRuntime*, float) override {
        auto players = Players();
        Occupant = players.Find(1);
        if (!Occupant) return;
        const auto id = GetGameObject()->GetInstanceID();
        if (Reassign) {
            Check(players.RevokeControl(Occupant), "Control revoke failed");
            Reassign = false;
        }
        if (!players.HasControl(Occupant))
            Check(players.GrantControl(Occupant, id), "Control grant failed");
        Identity = players.Identity(id);
        LastInput = players.ConsumeInput(Occupant, id);
        if (LastInput.JumpPressed) {
            ++Jumps;
            JumpDirection = LastInput.Wish.X;
        }
        Check(players.SetMotion(Occupant, id, 23.f, Jumps ? 8u : 7u), "Motion update failed");
        if (Timing && players.PeerTiming(Occupant, Latency))
            Check(players.MapInputStep(Occupant, UINT64_MAX, Mapping), "Authority lost its latest step");
        if (DialEnabled)
            Check(Stream.FixedUpdate(players, id, {}, Turn), "Missing server command stream");
    }
    void Update(IGRuntime*, float) override {
        if (!DialEnabled || !Stream.Read(Players(), Self(), Snapshot) || Emitted ||
            Snapshot.ProcessedThrough != 2) return;
        Emitted = true;
        for (int i = 1; i <= Signals; ++i)
            Check(i == 1 ? Events().Send(Occupant, Signal{i}) :
                  i == 2 ? Events().SendToObject(Self(), Signal{i}) : Events().Broadcast(Signal{i}),
                  "Signal reservation failed");
    }
};

class Controller final : public GameSproutFramework::ClientScript<> {
public:
    GameSproutFramework::PlayerHandle Local;
    GameSproutFramework::PlayerMotion Latest;
    std::uint64_t Control = 0;
    bool SendDirection = false, Jump = false;
    bool Sent = false;
    bool EarlyAttempt = false, EarlyAccepted = false;
    bool SendBurst = false, Ordered = true;
    bool SendControlled = false;
    int ControlledReplies = 0;
    bool Accepted = false;
    bool Timing = false, DialEnabled = false, SubmitDial = false;
    GameSproutFramework::ServerTimeEstimate Estimate;
    DialStream Stream;
    StateSnapshot Snapshot;
    int Received = 0;
    std::string Rejection;
    GameSproutFramework::NetworkIdentity Identity;
    int Replies = 0;
    std::function<bool()> Nested;
    void OnInitialized(IGRuntime*) override {
        Check(OnEvent<Signal>([this](const GameSproutFramework::EventContext& context, const Signal& signal) {
            ++Received;
            Check(signal.Code == Received && context.Sequence == std::uint64_t(Received) &&
                  context.ServerStep && context.Object == (Received == 2 ? Self() : 0),
                  "Missing, duplicate or misrouted signal");
        }), "Cannot subscribe to signals");
    }
    void EarlyUpdate(IGRuntime*, float) override {
        if (SubmitDial) {
            SubmitDial = false;
            Check(Stream.Submit(Players(), Self(), {1}, 1) && Stream.Submit(Players(), Self(), {0}, 0),
                  "Same-step press and release rejected");
        }
        if (!SendDirection) return;
        SendDirection = false;
        Check(Players().DispatchInput(Self(), {{-1, 0, 0}, Jump, true}) ==
              GameSproutFramework::InputDispatchResult::Submitted, "Direction change rejected");
        Jump = false;
    }
    void FixedUpdate(IGRuntime*, float) override {
        if (DialEnabled)
            Check(Stream.FixedUpdate(Players(), Self(), {}, Turn), "Missing client command stream");
    }
    void Update(IGRuntime*, float) override {
        auto players = Players();
        Local = players.Local();
        if (!Local && !EarlyAttempt) {
            EarlyAttempt = true;
            EarlyAccepted = bool(Request(GateCall{-1, "early"}, [](Reply) {}));
        }
        if (!Local || !players.HasControl(Local)) return;
        Control = players.ControlGeneration(Local);
        Identity = players.Identity(Self());
        if (Timing) players.ServerTime(Estimate);
        if (DialEnabled) Check(Stream.Read(players, Self(), Snapshot), "No command prediction");
        if (SendControlled) {
            SendControlled = false;
            auto pending = Request(ControlledCall{}, [this](Reply result) {
                ++ControlledReplies;
                Accepted = result.Accepted();
                Rejection = result.Reason();
            });
            Check(bool(pending), pending.Error());
        }
        players.Latest(Local, Latest);
        if (!Sent) Sent = players.SubmitInput({{1, 0, 0}, true, true});
        if (!SendBurst) return;
        SendBurst = false;
        for (int i = 0; i < BurstSize; ++i) {
            auto pending = Request(GateCall{i, "gate"}, [this, i](Reply reply) {
                const bool expected = i % 2 ? reply.Reason() == "TooFar" : reply.Accepted();
                Ordered &= expected && i == Replies && GetGameObject()->GetName() == "AfterSnapshot";
                if (i == 0 && Nested()) Ordered = false;
                ++Replies;
            });
            Check(bool(pending), pending.Error());
        }
    }
};

template<class T>
void Attach(IGRuntime& runtime, IGameObject* node, const char* guid, const char* name) {
    ScriptTypeRegistration type;
    type.Info.TypeID = guid;
    type.Info.Name = name;
    type.Info.SourceFile = __FILE__;
    type.Info.Target = T::GameSproutScriptTarget;
    type.Source = {guid, 1};
    type.CppType = &typeid(T);
    type.Create = [](IGameObject* owner, IGRuntime*) -> IScript* {
        GRuntime::Internal::ScriptConstructionScope binding(owner);
        return new T;
    };
    type.Destroy = [](IScript* script) { delete script; };
    std::string error;
    Check(runtime.RegisterScriptType(type, error), error);
    Check(runtime.AddScriptComponent(node, type.Info.TypeID, type.Source, 0, error), error);
}

// Delay the world ACK independently from the gameplay stream. The relay
// classifies frames through the public API and never decodes the payload.
struct Endpoint {
    using Classifier = bool (*)(std::span<const std::uint8_t>) noexcept;
    Classifier IsGameplay, IsCall;
    ReliableUdpLink Link;
    std::uint32_t Peer = 0;
    std::deque<Frame> Frames, Gameplay, Calls;
    void Pump() {
        Link.Pump();
        ReliableUdpEvent event;
        while (Link.Poll(event)) {
            Check(event.Type != ReliableUdpEventType::Disconnected, "Unexpected disconnect");
            if (event.Type == ReliableUdpEventType::Connected) Peer = event.Peer;
            else {
                Check(!event.Data.empty(), "Empty host frame");
                auto& queue = IsCall(event.Data) ? Calls : IsGameplay(event.Data) ? Gameplay : Frames;
                queue.push_back(std::move(event.Data));
            }
        }
    }
    void Send(const Frame& bytes) { Check(Link.Send(Peer, bytes), Link.LastError()); }
    void ForwardCalls(Endpoint& destination) {
        for (const auto& bytes : Calls) destination.Send(bytes);
        Calls.clear();
        destination.Pump();
    }
};

void Advance(IGRuntime& runtime, unsigned steps = 1, LocalReplicationClient* client = nullptr) {
    constexpr float dt = 1.f / 60.f;
    runtime.AdvanceFrame(steps ? dt * steps : dt * .5f, steps, dt, 0);
    runtime.CompleteInputFrame();
    std::string error;
    // The windowed host must hand commands to the link before presentation.
    if (client) Check(client->Send(error), error);
    Check(runtime.EndFrame(error), error);
}

bool PumpServer(LocalReplicationServer& server, ServerHostStatus& players, std::string& error) {
    return server.Receive(ServerHostPhase::Serving, error) && server.Send(ServerHostPhase::Serving, players, error);
}

bool PumpClient(LocalReplicationClient& client, ClientHostStatus& connection, std::string& error) {
    return client.Receive(connection, error) && client.Send(error);
}

// The relay held back the control change while replaying commands for the
// previous actor. Deliver it, then verify held input on the new generation.
void CheckHeldInput(IGRuntime& authority, IGRuntime& display,
                     LocalReplicationServer& server, LocalReplicationClient& client,
                     Endpoint& upstream, Endpoint& downstream, Root& root, Controller& controller) {
    ServerHostStatus players;
    ClientHostStatus connection;
    std::string error;
    auto wait = [](auto poll, const char* message) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!poll()) {
            Check(std::chrono::steady_clock::now() < until, message);
            std::this_thread::yield();
        }
    };
    auto deliver = [&] {
        upstream.Pump();
        while (!upstream.Gameplay.empty()) {
            downstream.Send(upstream.Gameplay.front());
            upstream.Gameplay.pop_front();
        }
        downstream.Pump();
        Check(client.Receive(connection, error), error);
        Advance(display, 0, &client); // Observe the result without generating another command.
    };
    const auto previous = controller.Control;
    wait([&] { deliver(); return controller.Control > previous; }, "Missing new control");
    const auto start = controller.Latest;
    Check(start.Step && !start.ProcessedInput && downstream.Gameplay.empty(), "Command history survived re-grant");
    controller.SendDirection = controller.Jump = true;
    Check(client.Receive(connection, error), error);
    Advance(display, 3, &client);
    wait([&] { downstream.Pump(); return !downstream.Gameplay.empty(); }, "Direction change not flushed");
    Check(downstream.Gameplay.size() == 1, "A single change generated multiple commands");
    upstream.Send(downstream.Gameplay.front());
    upstream.Send(downstream.Gameplay.front());
    downstream.Gameplay.pop_front();
    const auto jumps = root.Jumps;
    wait([&] {
        upstream.Pump();
        Check(server.Receive(ServerHostPhase::Serving, error), error);
        Advance(authority);
        Check(server.Send(ServerHostPhase::Serving, players, error), error);
        return root.Jumps != jumps;
    }, "Server never consumed the first command");

    wait([&] { deliver(); return controller.Latest.ProcessedInput != 0; },
         "New input was not confirmed on the first successful step");
    const auto& latest = controller.Latest;
    Check(latest.ProcessedInput == 1 && latest.Step > start.Step && latest.Position == start.Position &&
          latest.Intent.Wish.X == -1.f && root.Jumps == jumps + 1 && root.JumpDirection == -1.f,
          "Repeated command changed the outcome of a single transition");
    const auto first = latest.Step;
    // The application can sample the key on every frame. The control state must
    // survive on the server even when the relay forwards nothing for two seconds.
    for (int frame = 0; frame < 40; ++frame) {
        controller.SendDirection = true;
        Check(client.Receive(connection, error), error);
        Advance(display, 3, &client);
        for (int step = 0; step < 3; ++step) {
            Check(server.Receive(ServerHostPhase::Serving, error), error);
            Advance(authority);
            Check(server.Send(ServerHostPhase::Serving, players, error), error);
            Check(root.LastInput.Wish.X == -1.f && !root.LastInput.JumpPressed && root.Jumps == jumps + 1,
                  "The server dropped a held key or repeated an edge");
        }
        downstream.Pump();
        upstream.Pump();
        Check(downstream.Gameplay.empty() && upstream.Gameplay.empty() && controller.Latest.Step == first,
              "Steady movement produced a redundant message before verification");
    }
    std::cout << "120 held steps, one transition, one jump, no intermediate movement messages\n";

    // Keep the relay closed to acknowledgements. A second suspension must
    // cancel the intervening movement even while the first loss is in flight.
    client.CancelInput();
    Check(PumpClient(client, connection, error), error);
    controller.SendDirection = controller.Jump = true;
    Check(client.Receive(connection, error), error);
    Advance(display, 1, &client);
    client.CancelInput();
    Check(PumpClient(client, connection, error), error);
    Advance(display, 0);
    wait([&] { downstream.Pump(); return downstream.Gameplay.size() == 3; }, "Missing suspension frame");
    for (const auto& frame : downstream.Gameplay) upstream.Send(frame);
    downstream.Gameplay.clear();
    wait([&] {
        upstream.Pump();
        Check(server.Receive(ServerHostPhase::Serving, error), error);
        Advance(authority);
        Check(server.Send(ServerHostPhase::Serving, players, error), error);
        deliver();
        return controller.Latest.ProcessedInput == 4;
    }, "Missing server acknowledgement for the second suspension");
    Check(!root.LastInput.Focused && !root.LastInput.JumpPressed && root.LastInput.Wish.X == 0,
          "Suspended client left the server moving");
}

// No gameplay or simulation advances here. A delay held in the relay must be
// included in RTT even though the client's socket connects to local loopback.
void CheckLatency(LocalReplicationServer& server, LocalReplicationClient& client,
                  Endpoint& upstream, Endpoint& downstream) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    std::string error;
    ClientHostStatus connection;
    ServerHostStatus players;
    auto pump = [&] {
        upstream.Pump();
        downstream.Pump();
        Check(PumpServer(server, players, error), error);
        Check(PumpClient(client, connection, error), error);
        Check(players.Players == 1 && connection.State == ClientHostState::Connected, "RTT altered admission");
    };
    auto wait = [&](auto ready, const char* message) {
        const auto until = Clock::now() + 2s;
        do {
            pump();
            if (ready()) return;
            std::this_thread::sleep_for(1ms);
        } while (Clock::now() < until);
        throw std::runtime_error(message);
    };
    auto take = [&](Endpoint& from, const char* message) {
        wait([&] { return !from.Frames.empty(); }, message);
        Check(from.Frames.size() == 1, "Duplicate latency message");
        auto frame = std::move(from.Frames.front());
        from.Frames.pop_front();
        return frame;
    };
    Check(!client.RoundTripMilliseconds() && upstream.Frames.empty() && downstream.Frames.empty(),
          "Unexpected default measurement");
    client.EnableLatencyMeasurement(true);
    const auto start = Clock::now();
    const auto first = take(downstream, "No RTT probe on idle connection");
    Check(!client.RoundTripMilliseconds(), "RTT reported before reply");
    std::this_thread::sleep_for(15ms);
    upstream.Send(first);
    const auto reply = take(upstream, "No RTT reply on idle server");
    Check(reply != first, "Request and reply must be distinct");
    std::this_thread::sleep_for(20ms);
    downstream.Send(reply);
    wait([&] { return client.RoundTripMilliseconds().has_value(); }, "Missing first RTT sample");
    const auto sample = *client.RoundTripMilliseconds();
    Check(sample >= 34 && sample < 3000, "Latency did not include outbound and return relay delays");
    client.EnableLatencyMeasurement(true);
    downstream.Send(reply);
    const auto second = take(downstream, "No periodic RTT probe");
    Check(Clock::now() - start >= 500ms && first != second && client.RoundTripMilliseconds() == sample,
          "Duplicate reply, repeated enable or heartbeat cadence changed the sample");
    upstream.Send(second);
    const auto delayed = take(upstream, "Missing second RTT reply");
    std::this_thread::sleep_for(3010ms);
    Check(!client.RoundTripMilliseconds(), "Stale RTT survived expiry without another frame");
    downstream.Send(delayed);
    const auto third = take(downstream, "Timed-out probe blocked later measurements");
    Check(third != second && !client.RoundTripMilliseconds(), "Expired reply became a new sample");
    upstream.Send(third);
    const auto fresh = take(upstream, "Missing recovery reply");
    downstream.Send(delayed);
    downstream.Send(fresh);
    wait([&] { return client.RoundTripMilliseconds().has_value(); }, "RTT did not recover");
    client.EnableLatencyMeasurement(false);
    Check(!client.RoundTripMilliseconds(), "Disabled RTT retained the last sample");

    // A reply in the pipe while sampling is turned off cannot satisfy a new
    // probe started after it is turned back on.
    client.EnableLatencyMeasurement(true);
    upstream.Send(take(downstream, "No RTT probe after re-enable"));
    const auto retired = take(upstream, "No reply to re-enabled RTT");
    client.EnableLatencyMeasurement(false);
    client.EnableLatencyMeasurement(true);
    const auto current = take(downstream, "No RTT probe after toggle");
    downstream.Send(retired);
    downstream.Send(reply);
    upstream.Send(current);
    const auto latest = take(upstream, "No RTT reply after toggle");
    Check(!client.RoundTripMilliseconds() && latest != retired && latest != reply,
          "A previous measurement survived a toggle");
    downstream.Send(latest);
    wait([&] { return client.RoundTripMilliseconds().has_value(); }, "Missing fresh RTT after toggle");
    std::cout << "Idle RTT including relay holds = " << sample << " ms, expiry, recovery and toggle passed\n";
}

void Run(const char* sdk, bool malformedInput) {
    std::unique_ptr<IGRuntime> authority(Export(sdk)), display(Export(sdk));
    Check(authority && display, "Cannot load Runtime");
    std::string error;
    Check(authority->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error), error);
    Check(display->SetScriptExecutionDomain(ScriptExecutionDomain::Client, error), error);
    auto* scene = authority->CreateScene("Test");
    auto* view = display->CreateScene("Test");
    Check(scene && view, "Cannot create scenes");
    scene->SetSimulationEnabled(true);
    view->SetSimulationEnabled(true);
    auto* hero = scene->CreateGameObject("Hero");
    Check(scene->BindObjectIdentity(hero, 11, error), error);
    auto* controls = view->CreateGameObject("Hero");
    Check(view->BindObjectIdentity(controls, 11, error), error);
    Attach<Root>(*authority, hero, "f1f170f1f170f1f170f1f170f1f170f1", "Root");
    Attach<Controller>(*display, controls, "f1f170f1f170f1f170f1f170f1f170f2", "Controller");

    Endpoint upstream{Session::IsPlayerFrame, Session::IsReplyFrame};
    Endpoint downstream{Session::IsInputFrame, Session::IsRequestFrame};
    ReliableUdpLink port;
    Check(port.Listen(0) && downstream.Link.Listen(0), "No loopback port");
    ServerHostLaunch launch;
    launch.ListenHost = "127.0.0.1";
    launch.Transport = "udp";
    launch.InstanceID = "test";
    launch.Port = port.Port();
    port.Close();
    ResourceReference asset{"abc12345678901234567890123456789", 1};
    const ClientHostLaunch join{launch.ListenHost, downstream.Link.Port(), "udp", "test", 1};
    if (malformedInput) {
        // Both local ports are valid. Silently using either would accept a
        // broken direct configuration and report a misleading later timeout.
        auto oldJoin = join;
        oldJoin.Transport = "tcp";
        auto oldLaunch = launch;
        oldLaunch.Transport = "tcp";
        LocalReplicationServer oldServer;
        LocalReplicationClient oldClient;
        Check(oldServer.Start(*authority, *scene, asset, oldLaunch, {}).State == ServerHostState::Failed &&
              !oldClient.Start(*display, *view, asset, oldJoin, error), "Framework accepted a TCP endpoint");
        constexpr auto invalid = "192.0.2.999";
        LocalReplicationServer rejectedServer;
        LocalReplicationClient rejectedClient;
        Check(rejectedServer.Start(*authority, *scene, asset, launch, invalid).State == ServerHostState::Failed,
              "Bad direct address fell back to a local listener");
        auto invalidJoin = join;
        invalidJoin.Host = invalid;
        Check(!rejectedClient.Start(*display, *view, asset, invalidJoin, error) && !error.empty(),
              "Bad direct address fell back to a local connection");
        error.clear();
    }
    const std::string_view direct = malformedInput ? launch.ListenHost : std::string_view{};
    {
        LocalReplicationServer server;
        LocalReplicationClient client;
        if (malformedInput) client.EnableLatencyMeasurement(true);
        Check(server.Start(*authority, *scene, asset, launch, direct).State == ServerHostState::Starting, "Server start failed");
        Check(upstream.Link.Connect(launch.Port), upstream.Link.LastError());
        Check(client.Start(*display, *view, asset, join, error), error);
        Check(authority->BeginExecution(error) && display->BeginExecution(error), error);
        ServerHostStatus players;
        ClientHostStatus connection;
        Check(server.Send(ServerHostPhase::Starting, players, error), error);
        auto tick = [&](bool stepServer = true) {
            if (stepServer) {
                Check(server.Receive(ServerHostPhase::Serving, error), error);
                Advance(*authority);
                Check(server.Send(ServerHostPhase::Serving, players, error), error);
            }
            Check(client.Receive(connection, error), error);
            Advance(*display, 1, &client);
            upstream.Pump();
            downstream.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        auto receive = [&](Endpoint& end, bool gameplay = false) {
            auto& frames = gameplay ? end.Gameplay : end.Frames;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (frames.empty() && std::chrono::steady_clock::now() < until) tick();
            Check(!frames.empty(), gameplay ? "Missing gameplay frame" : "Missing world frame");
            auto frame = std::move(frames.front());
            frames.pop_front();
            return frame;
        };
        upstream.Send(receive(downstream)); // Hello
        downstream.Send(receive(upstream)); // Original snapshot
        const auto retired = receive(downstream);
        auto* root = hero->GetComponent<Root>();
        Check(root != nullptr, "Missing replication root");
        root->Revoked = true;
        upstream.Send(retired);
        const auto replacement = receive(upstream);
        Check(!players.Players, "A retired snapshot admitted the player");
        upstream.Send(retired); // Must not unlock the replacement or queue another copy.
        downstream.Send(replacement);
        const auto current = receive(downstream);
        Check(current != retired && !players.Players && connection.State == ClientHostState::Connecting,
              "Client did not await confirmation of the replacement");
        Check(!client.RoundTripMilliseconds() && downstream.Frames.empty(),
              "RTT traffic started before admission");
        if (malformedInput) client.EnableLatencyMeasurement(false);
        Check(!root->Occupant && upstream.Gameplay.empty() && downstream.Gameplay.empty() &&
              upstream.Calls.empty() && downstream.Calls.empty(),
              "Gameplay started before admission");
        // A change between building the replacement and confirming it must
        // arrive after READY even when the current ACK is repeated.
        hero->SetName("AfterSnapshot");
        upstream.Send(current);
        upstream.Send(current);
        downstream.Send(receive(upstream)); // Admission
        downstream.Send(receive(upstream)); // Delta
        const auto delta = receive(downstream);
        auto* replica = display->QuerySceneObjectByFileID(view, 11);
        Check(replica && replica->GetName() == "AfterSnapshot" && players.Players == 1 &&
              connection.State == ClientHostState::Connected, "Missed change after replacement");
        // Hold the world ACK while control, input and the result of a successful
        // simulation step make a complete round trip. Replay the same jump.
        auto* controller = replica->GetComponent<Controller>();
        Check(controller != nullptr, "Missing controls");
        Check(!controller->Local && !controller->Sent && controller->EarlyAttempt && !controller->EarlyAccepted &&
              downstream.Gameplay.empty() && downstream.Calls.empty(), "Client submitted before admission");
        upstream.Send(current); // Duplicate initial ACK while the delta is outstanding.
        Frame input;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (controller->Latest.Action != 8 && std::chrono::steady_clock::now() < deadline) {
            // Once the server consumed the input, only the client and the
            // relay keep pumping. The result must leave on that same tick.
            tick(!root->Jumps);
            while (!upstream.Gameplay.empty()) downstream.Send(receive(upstream, true));
            if (input.empty() && !downstream.Gameplay.empty()) {
                input = receive(downstream, true);
                upstream.Send(input);
                upstream.Send(input);
            }
        }
        Check(root->Occupant && root->Occupant == controller->Local && controller->Sent &&
              root->Jumps == 1 && root->JumpDirection == 1.f && controller->Latest.Step > 0 &&
              controller->Latest.Action == 8 && controller->Latest.YawDegrees == 23.f,
              "Input or motion stalled behind the world ACK");
        Check(upstream.Frames.empty(), "Duplicate initial ACK released an unrelated frame");
        const auto& from = root->Identity;
        const auto& to = controller->Identity;
        Check(from.IsAuthority() && to.Role == GameSproutFramework::NetworkRole::AutonomousProxy &&
              from.World && from.World == to.World && from.NetworkID && from.NetworkID == to.NetworkID &&
              from.Generation && from.Generation == to.Generation && from.Controller == root->Occupant &&
              to.Controller == from.Controller && from.ControlGeneration == controller->Control &&
              to.ControlGeneration == controller->Control && !to.Owner && !from.Owner,
              "Replica lost its authority, inherited attribute ownership or targeted another controller");
        // A suspended app pumps the host without advancing the client scripts.
        // Only one client Tick is allowed before the relay receives focus loss.
        Check(downstream.Gameplay.empty(), "Unexpected input before suspension");
        client.CancelInput();
        Check(PumpClient(client, connection, error), error);
        const auto flushed = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (downstream.Gameplay.empty() && std::chrono::steady_clock::now() < flushed) {
            downstream.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Check(downstream.Gameplay.size() == 1, "Suspension input waited for another client tick");
        upstream.Send(receive(downstream, true));
        for (int i = 0; i < 8 && root->LastInput.Focused; ++i) {
            upstream.Pump();
            Check(server.Receive(ServerHostPhase::Serving, error), error);
            Advance(*authority);
            Check(server.Send(ServerHostPhase::Serving, players, error), error);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Check(!root->LastInput.Focused && root->LastInput.Wish.X == 0 && root->Jumps == 1,
              "Suspending without script updates did not clear held input");
        if (!malformedInput) {
            // The relay merges multiple sends into bursts, without interpreting
            // any command or reply. A held world ACK cannot stall either path.
            root->Nested = [&] {
                ServerHostStatus nested;
                std::string detail;
                return server.Receive(ServerHostPhase::Serving, detail) ||
                    server.Send(ServerHostPhase::Starting, nested, detail);
            };
            controller->Nested = [&] {
                ClientHostStatus nested;
                std::string detail;
                return client.Receive(nested, detail) || client.Send(detail);
            };
            controller->SendBurst = true;
            Advance(*display);
            for (unsigned expected : {8u, 16u, 17u}) {
                Check(PumpClient(client, connection, error), error);
                const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (downstream.Calls.size() < expected && std::chrono::steady_clock::now() < until) {
                    downstream.Pump();
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                }
                Check(downstream.Calls.size() == expected, "Client request budget or queue order failed");
            }
            const Frame retry = downstream.Calls.front();
            downstream.ForwardCalls(upstream);
            const auto served = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (upstream.Calls.size() < BurstSize && std::chrono::steady_clock::now() < served) {
                const int before = root->Handled;
                Check(PumpServer(server, players, error), error);
                Check(root->Handled - before <= 8, "Too many handlers in a single server tick");
                upstream.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            Check(root->Handled == BurstSize && upstream.Calls.size() == BurstSize &&
                  upstream.Frames.empty(), "Missing reply or premature object change");
            // Simulate a sender still waiting for the first result. The server
            // must re-send the exact result and the client must report it once.
            upstream.Send(retry);
            const auto retried = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (upstream.Calls.size() == BurstSize && std::chrono::steady_clock::now() < retried) tick();
            Check(root->Handled == BurstSize && upstream.Calls.size() == BurstSize + 1 &&
                  upstream.Calls.front() == upstream.Calls.back(), "Retry did not replay the original result");
            upstream.Send(delta);
            upstream.Send(delta);
            const auto change = receive(upstream);
            // All replies preceded the rename on the wire. The client must not
            // apply that world frame while earlier callbacks remain deferred.
            upstream.ForwardCalls(downstream);
            downstream.Send(change);
            downstream.Pump();
            const auto replied = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (downstream.Frames.empty() && std::chrono::steady_clock::now() < replied) {
                const int before = controller->Replies;
                tick();
                Check(controller->Replies - before <= 8, "Too many callbacks in a single client tick");
            }
            Check(controller->Replies == BurstSize && controller->Ordered &&
                  replica->GetName() == "GateChanged" && downstream.Frames.size() == 1,
                  "Reply order, business result, reentrancy or scene event failed");
            upstream.Send(receive(downstream));
            root->Nested = {};
            controller->Nested = {};
        } else {
            upstream.Send(delta);
            upstream.Send(delta);
        }
        // Keep the second request in the relay across revoke + grant of the
        // same object to the same peer. Only the control generation changes.
        auto captureControlled = [&] {
            controller->SendControlled = true;
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (downstream.Calls.empty() && std::chrono::steady_clock::now() < end) tick();
            Check(!controller->SendControlled && downstream.Calls.size() == 1, "No controlled request");
        };
        auto deliverControlled = [&] {
            const auto before = controller->ControlledReplies;
            downstream.ForwardCalls(upstream);
            const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (controller->ControlledReplies == before && std::chrono::steady_clock::now() < end) {
                tick();
                if (!upstream.Calls.empty()) upstream.ForwardCalls(downstream);
            }
            Check(controller->ControlledReplies == before + 1, "Missing controlled result");
        };
        if (!malformedInput) {
            captureControlled();
            deliverControlled();
            Check(controller->Accepted && root->ControlledCalls == 1, "Controller request failed");
            captureControlled();
        }
        // The old control's command is still a valid frame. It cannot trigger
        // a second jump or evict the player after an immediate re-grant.
        root->Reassign = true;
        tick();
        Check(!root->Reassign, "Control was not re-granted");
        if (!malformedInput) {
            deliverControlled();
            Check(!controller->Accepted && controller->Rejection == "Control required" &&
                  root->ControlledCalls == 1, "Old request survived re-grant");
            std::cout << "Controller-only call accepted once, delayed call rejected after re-grant\n";
        }
        upstream.Send(input);
        for (int i = 0; i < 32; ++i) tick();
        Check(players.Players == 1 && connection.State == ClientHostState::Connected && upstream.Frames.empty() &&
              downstream.Frames.empty(), "Expected exactly one admission and no redundant frames");
        Check(root->Jumps == 1, "A repeated input replayed a jump");
        if (malformedInput) {
            input.pop_back();
            Check(Session::IsInputFrame(input), "Truncated input lost its frame type");
            upstream.Send(input);
        } else {
            CheckHeldInput(*authority, *display, server, client, upstream, downstream, *root, *controller);
            CheckLatency(server, client, upstream, downstream);
            client.EnableLatencyMeasurement(false);
            root->Timing = controller->Timing = true;
            // Hold both directions in the existing reliable relay. Duplicate
            // the application messages as well as making the clocks wait.
            auto exchangeClocks = [&] {
                const auto askServer = receive(downstream);
                const auto askClient = receive(upstream);
                Check(Session::IsClockFrame(askServer) && Session::IsClockFrame(askClient),
                      "Clock traffic used the wrong channel");
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
                for (int i = 0; i < 2; ++i) {
                    upstream.Send(askServer);
                    downstream.Send(askClient);
                }
            };
            exchangeClocks();
            exchangeClocks();
            for (int i = 0; i < 200 && (!root->Mapping.MappedStep || !controller->Estimate.Step); ++i)
                tick();
            Check(root->Mapping.MappedStep && root->Mapping.MappedStep == root->Mapping.ReceivedStep &&
                  root->Mapping.Clamped && controller->Estimate.Step && root->Latency.RoundTripMilliseconds >= 30 &&
                  controller->Estimate.RoundTripMilliseconds >= 30 && !client.RoundTripMilliseconds(),
                  "The ordered link lost a held probe or mixed up a clock and the HUD");
            root->Timing = controller->Timing = false;
            auto nextData = [&](Endpoint& from) {
                for (;;) {
                    auto bytes = receive(from);
                    if (!Session::IsClockFrame(bytes)) return bytes;
                    (&from == &upstream ? downstream : upstream).Send(bytes);
                }
            };
            root->DialEnabled = controller->DialEnabled = controller->SubmitDial = true;
            const auto command = nextData(downstream);
            const auto baseline = nextData(upstream);
            Check(Session::IsCommandFrame(command) && Session::IsCommandStateFrame(baseline) &&
                  controller->Snapshot.State.Edges == 12, "Initial state or prediction missing");
            downstream.Send(baseline);
            upstream.Send(command);
            upstream.Send(command);
            const auto result = nextData(upstream);
            Check(Session::IsCommandStateFrame(result) && root->Snapshot.State.Edges == 12,
                  "Command applied twice or signal arrived before its result");
            downstream.Send(result);
            downstream.Send(result);
            for (int i = 0; i < Signals; ++i) {
                const auto signal = nextData(upstream);
                Check(Session::IsEventFrame(signal), "An ordered signal was skipped");
                downstream.Send(signal);
                downstream.Send(signal);
            }
            for (int i = 0; i < 200 && controller->Received < Signals; ++i) tick();
            Check(controller->Received == Signals && controller->Snapshot.State.Edges == 12 &&
                  controller->Snapshot.ProcessedThrough == 2 && root->Snapshot.State.Edges == 12,
                  "Duplicate command, missed edge or event dispatch");
            std::cout << "Server RTT " << root->Latency.RoundTripMilliseconds << " ms, client RTT "
                      << controller->Estimate.RoundTripMilliseconds << " ms, edges 12, "
                      << controller->Received << " ordered signals\n";
            // Drain transport without advancing simulation. A command waiting
            // in the host must still be acknowledged but must not fire late.
            controller->SubmitDial = true;
            const auto delayed = nextData(downstream);
            Check(Session::IsCommandFrame(delayed) && controller->Snapshot.State.Edges == 1212,
                  "Deferred command not predicted");
            upstream.Send(delayed);
            const auto queueUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(150);
            do {
                upstream.Pump();
                Check(server.Receive(ServerHostPhase::Serving, error), error);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            } while (std::chrono::steady_clock::now() < queueUntil);
            std::this_thread::sleep_for(std::chrono::milliseconds(260));
            tick();
            Check(root->Snapshot.ProcessedThrough == 4 && root->Snapshot.Expired && root->Snapshot.State.Edges == 12,
                  "Late input replayed on authority or lost its acknowledgement");
            const auto expired = nextData(upstream);
            Check(Session::IsCommandStateFrame(expired), "Missing expiry state");
            downstream.Send(expired);
            for (int i = 0; i < 200 && controller->Snapshot.ProcessedThrough != 4; ++i) tick();
            Check(controller->Snapshot.Expired && controller->Snapshot.State.Edges == 12,
                  "Expired authority correction did not remove predicted edges");
            // Delayed traffic from a previous grant to this same object may
            // not enter the new command history on either side.
            root->DialEnabled = controller->DialEnabled = false;
            const auto previous = controller->Control;
            root->Reassign = true;
            for (int i = 0; i < 200 && controller->Control == previous; ++i) {
                tick();
                while (!upstream.Gameplay.empty()) {
                    downstream.Send(upstream.Gameplay.front());
                    upstream.Gameplay.pop_front();
                }
            }
            Check(controller->Control && controller->Control != previous, "Missing command re-grant");
            upstream.Send(delayed);
            downstream.Send(expired);
            root->DialEnabled = controller->DialEnabled = true;
            downstream.Send(nextData(upstream));
            for (int i = 0; i < 40; ++i) tick();
            Check(players.Players == 1 && !root->Snapshot.ProcessedThrough && !root->Snapshot.State.Edges &&
                  !controller->Snapshot.ProcessedThrough && !controller->Snapshot.State.Edges &&
                  controller->Received == Signals, "Retired command or state survived re-grant");
            std::cout << "Expired edges corrected, old grant command and result ignored\n";
            root->DialEnabled = controller->DialEnabled = false;
            upstream.Send({0}); // Invalid data is not a valid duplicate ACK.
        }
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (players.Players && std::chrono::steady_clock::now() < until) {
            upstream.Link.Pump();
            Check(PumpServer(server, players, error), error);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        Advance(*authority);
        Check(!players.Players && !root->Occupant, "Invalid frame left the peer admitted");
        if (!malformedInput) {
            downstream.Link.Close();
            const auto stop = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (PumpClient(client, connection, error)) {
                Check(std::chrono::steady_clock::now() < stop, "Client did not observe closed link");
                std::this_thread::yield();
            }
            Check(error.starts_with("Game UDP 127.0.0.1:" + std::to_string(join.Port) + ": ") &&
                  !client.RoundTripMilliseconds(), "Disconnect lost endpoint or left old latency sample visible");
        }
        Check(server.Receive(ServerHostPhase::Draining, error) &&
              server.Send(ServerHostPhase::Draining, players, error) &&
              players.State == ServerHostState::Drained && players.Players == 0,
              "Server did not drain");
        // Simulate the endpoint already being gone at either host boundary.
        // Draining remains idempotent, but the same closed link cannot be ready.
        for (auto phase : {ServerHostPhase::Starting, ServerHostPhase::Serving}) {
            Check(server.Send(phase, players, error) && players.State == ServerHostState::Failed &&
                  players.Code == "REPLICATION_LISTENER_FAILED" && !players.Players,
                  "Lost UDP listener still advertised Ready");
        }
        Check(!server.Receive(ServerHostPhase::Serving, error) && error == "REPLICATION_LISTENER_FAILED",
              "Closed endpoint accepted another receive tick");
    }
    Check(display->EndExecution(error) && authority->EndExecution(error), error);
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 4 && std::string_view(argv[1]) == "--version-check") {
            CheckModule(argv[2], MultiplayerDriver::Framework);
            CheckModule(argv[3], MultiplayerDriver::VersionMismatch);
            return 0;
        }
        Check(argc == 2, "Missing Runtime SDK path");
        LaunchArguments();
        Run(argv[1], false);
        Run(argv[1], true);
        std::cout << "PASS replacement, admission, ACKs, input, suspension, request and reply bursts, "
                     "held movement, duplicate suppression, disconnect\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
