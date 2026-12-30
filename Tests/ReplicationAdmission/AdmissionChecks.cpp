#include "../../Replication/LocalReplication.h"
#include "../../Replication/Admission.h"
#include "../../Client/LocalMultiplayer.h"
#include "../../Replication/SceneTransfer.h"
#include "../../Client/JoinResources.h"
#include "../../Replication/ReliableUdpLink.h"
#include <GameSproutFramework/Commands.h>
#include <GameSproutFramework/Replication.h>
#include <GameSproutFramework/Scripts.h>
#include <GRuntimeExport.h>
#include <array>
#include <chrono>
#include <cmath>
#include <deque>
#include <functional>
#include <iostream>
#include <source_location>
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
struct GateState { std::int32_t Value = 1; };
namespace GameSproutFramework {
template<> struct Schema<GateState> {
    static constexpr std::string_view Name = "GateState";
    static constexpr auto Fields = std::tuple{Describe<&GateState::Value>(Name, "Value", Visibility::Relevant)};
    struct Writer {
        WriteField<&GateState::Value> Value;
        explicit Writer(Detail::Draft<GateState>& draft) : Value(draft) {}
    };
    struct Reader {
        const std::int32_t Value;
        explicit Reader(const GateState& state) : Value(state.Value) {}
    };
    using OwnerReader = Reader;
};
}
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
constexpr int BeforeRename = 11;
constexpr int BeforeSignals = 591;
constexpr int Signals = 11;
constexpr int SignalDeliveries = 2 * Signals;
using DialStream = GameSproutFramework::CommandStream<Dial, SwitchState>;
using StateSnapshot = GameSproutFramework::CommandSnapshot<SwitchState>;

static_assert(sizeof(ReplicationWireTag) == 10 && std::string_view(ReplicationWireTag) == "GS.REPL.7");
static_assert(Admission::Start == "GS.REPL.7 START " && Admission::Complete == "GS.REPL.7 COMPLETE ");
static_assert(Admission::ClientSceneReady == "GS.REPL.7 CLIENT_SCENE_READY " && Admission::Ready == "GS.REPL.7 READY ");
static_assert(Admission::Mismatch == "GS.REPL.7 PHYSICS_BACKEND_MISMATCH");
static_assert(Admission::RateMismatch == "GS.REPL.7 SIMULATION_HZ_MISMATCH");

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
    LocalClientOptions login = local;
    Check(login.Parse("--player-id=18446744073709551615", error) && !login.Validate(true, error) &&
          login.Parse("--login-attempt=4294967297", error) && login.Validate(true, error) &&
          login.Login == Admission::Login{UINT64_MAX, 4294967297ULL} &&
          !login.Parse("--login-attempt=2", error) && !login.Parse("--player-id=1", error),
          "Invalid or duplicate login parameters");
    for (auto badNumber : {"", "0", "01", " 7", "-1", "9a", "18446744073709551616"}) {
        LocalClientOptions invalid = local;
        Check(!invalid.Parse(std::string("--player-id=") + badNumber, error) &&
              !invalid.Parse(std::string("--login-attempt=") + badNumber, error),
              "Malformed identity accepted");
    }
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

class Root final : public GameSproutFramework::ServerScript<GateState> {
public:
    Root() { ReplicateSubtree(); }
    bool RevokeOwner = false;
    bool Reassign = false;
    GameSproutFramework::PlayerHandle Occupant;
    GameSproutFramework::PlayerInput LastInput;
    int Jumps = 0;
    float JumpDirection = 0;
    int Handled = 0;
    int ControlledCalls = 0;
    bool SendMarker = false;
    bool Timing = false, DialEnabled = false, Emitted = false;
    GameSproutFramework::PeerTimingInfo Latency;
    GameSproutFramework::InputStepMapping Mapping;
    DialStream Stream;
    StateSnapshot Snapshot;
    GameSproutFramework::NetworkIdentity Identity;
    std::function<bool()> Nested;
    void OnInitialized(IGRuntime*) override {
        SetOwner(1);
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
        if (RevokeOwner) {
            RevokeOwner = false;
            SetOwner(0);
        }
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
        if (SendMarker) {
            SendMarker = false;
            Check(SendToClient(Players().PlayerId(Occupant), BeforeSignals, nullptr, 0), "Cannot queue marker");
        }
        if (!DialEnabled || !Stream.Read(Players(), Self(), Snapshot) || Emitted ||
            Snapshot.ProcessedThrough != 2) return;
        Emitted = true;
        for (int i = 1; i <= Signals; ++i)
            Check(i == 1 ? Events().Send(Occupant, Signal{i}) :
                  i == 2 ? Events().SendToObject(Self(), Signal{i}) : Events().Broadcast(Signal{i}),
                  "Signal reservation failed");
    }
};

class Controller final : public GameSproutFramework::ClientScript<GateState> {
public:
    GameSproutFramework::PlayerHandle Local;
    GameSproutFramework::PlayerMotion Latest;
    std::uint64_t Control = 0;
    bool SendDirection = false, Jump = false;
    bool Sent = false;
    bool EarlyAttempt = false, EarlyAccepted = false, Updated = false;
    bool SendBurst = false, Ordered = true;
    bool SendControlled = false;
    int ControlledReplies = 0;
    bool Accepted = false;
    bool Timing = false, DialEnabled = false, SubmitDial = false;
    GameSproutFramework::ServerTimeEstimate Estimate;
    DialStream Stream;
    StateSnapshot Snapshot;
    int Received = 0, Markers = 0;
    std::string Rejection;
    GameSproutFramework::NetworkIdentity Identity;
    int Replies = 0;
    std::function<bool()> Nested;
    void OnCreate(IGRuntime*) override {
        Check(RegistServerMessage(BeforeSignals, [this](const void*, int size) {
            Ordered &= size == 0 && !Received;
            ++Markers;
        }), "Cannot subscribe to marker");
        EarlyAttempt = !Players().Local();
        EarlyAccepted = bool(Request(GateCall{-1, "early"}, [](Reply) {}));
    }
    void OnInitialized(IGRuntime*) override {
        Check(OnEvent<Signal>([this](const GameSproutFramework::EventContext& context, const Signal& signal) {
            Ordered &= Markers == 1 && GetGameObject()->GetName() == "BeforeSignals";
            const int expected = Received / 2 + 1;
            ++Received;
            Check(signal.Code == expected && context.ServerStep && context.Object == (expected == 2 ? Self() : 0),
                  "Missing, extra or misrouted signal");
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
        Updated = true;
        auto players = Players();
        Local = players.Local();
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
                const auto name = i < BeforeRename ? "AfterSnapshot" : "GateChanged";
                Ordered &= expected && i == Replies && GetGameObject()->GetName() == name;
                if ((i == 0 || i == BeforeRename) && Nested()) Ordered = false;
                ++Replies;
            });
            Check(bool(pending), pending.Error());
        }
    }
};

template<class T>
void Register(IGRuntime& runtime, const char* guid, const char* name, IGameObject* node = nullptr) {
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
    if (node) Check(runtime.AddScriptComponent(node, type.Info.TypeID, type.Source, 0, error), error);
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
    const float dt = 1.f / runtime.GetProjectSettings().SimulationHz;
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

// A deterministic owner-thread gate lets the reliable link keep pumping
// without starting physics or touching disk while the resource task is held.
struct Resources final : IJoinResources {
    bool Hold = false, Fail = false, Pending = false, Cancelled = false;
    unsigned Loads = 0;
    std::uint64_t Milestones = 0;
    bool Begin(std::span<const ResourceReference>, std::string&) override {
        Check(!Pending && !Cancelled, "Concurrent or cancelled resource load");
        Pending = true;
        ++Loads;
        return true;
    }
    bool Poll(bool& done, std::string& error) override {
        Check(Pending && !Cancelled, "Polled idle resources");
        if (Fail) {
            error = "missing local fixture";
            return false;
        }
        done = !Hold;
        if (done) Pending = false;
        return true;
    }
    std::uint64_t Progress() const noexcept override { return Milestones; }
    void Cancel() noexcept override { Cancelled = true; Pending = false; }
};

void StartExecution(LocalReplicationClient& client, IGRuntime& display, IScene& view,
                    bool& executing, std::string& error) {
    if (!client.NeedsExecution()) return;
    Check(!executing && !client.HasControl(), "Repeated startup or premature control");
    Check(!display.IsScriptExecutionEnabled(), "Client execution began before scene assembly");
    std::string early;
    Check(!client.ExecutionStarted(early) && !early.empty() && client.NeedsExecution(),
          "Accepted readiness before Runtime startup");
    view.SetSimulationEnabled(true);
    Check(display.BeginExecution(error), error);
    display.SetInputEnabled(false);
    executing = true;
    Check(client.ExecutionStarted(error), error);
    Check(!client.NeedsExecution() && !client.HasControl(), "Invalid post-execution state");
}

// Hold initial resources beyond the former admission timeout. Another
// connected peer holds its initial ACK throughout the same interval.
void CheckJoinProgress(const char* sdk) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    std::unique_ptr<IGRuntime> authority(Export(sdk)), display(Export(sdk));
    std::string error;
    Check(authority && display && authority->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error) &&
        display->SetScriptExecutionDomain(ScriptExecutionDomain::Client, error), "Cannot prepare test worlds: " + error);
    auto* scene = authority->CreateScene("Server");
    auto* view = display->CreateScene("Empty");
    Check(scene && view, "Cannot create test scenes");
    scene->SetSimulationEnabled(true);
    auto* hero = scene->CreateGameObject("Start");
    Check(hero && scene->BindObjectIdentity(hero, 11, error), error);
    Register<Root>(*authority, "f1f170f1f170f1f170f1f170f1f170f1", "Root", hero);
    for (int i = 0; i < 160; ++i)
        Check(scene->CreateGameObject("Child" + std::to_string(i), hero), "Cannot create test node");
    std::unique_ptr<IGRuntime> other(Export(sdk));
    Check(other && other->SetScriptExecutionDomain(ScriptExecutionDomain::Client, error), error);
    auto* otherView = other->CreateScene("Concurrent");
    Check(otherView, "Cannot create concurrent client");
    {
        LocalReplicationServer server;
        Resources resources;
        resources.Hold = true;
        bool executing = false;
        LocalReplicationClient client;
        Resources fastResources;
        LocalReplicationClient fast;
        bool fastExecuting = false;
        ClientHostStatus fastStatus;
        ReliableUdpLink silent;
        Endpoint upstream{Session::IsPlayerFrame, Session::IsReplyFrame};
        Endpoint downstream{Session::IsInputFrame, Session::IsRequestFrame};
        Check(silent.Listen(0) && downstream.Link.Listen(0), "Cannot reserve loopback ports");
        ServerHostLaunch launch;
        launch.ListenHost = "127.0.0.1";
        launch.Transport = "udp";
        launch.InstanceID = "progress";
        launch.Port = silent.Port();
        silent.Close();
        ResourceReference asset{"abc12345678901234567890123456789", 1};
        const ClientHostLaunch join{launch.ListenHost, downstream.Link.Port(), "udp", launch.InstanceID, 1};
        const ClientHostLaunch parallel{launch.ListenHost, launch.Port, "udp", launch.InstanceID, 3};
        Check(server.Start(*authority, *scene, asset, launch, {}).State == ServerHostState::Starting, "Server start failed");
        Check(upstream.Link.Connect(launch.Port) && silent.Connect(launch.Port), "Cannot connect relays");
        const auto& settings = authority->GetProjectSettings();
        Check(client.Start(*display, *view, asset, join, settings.PhysicsBackend, settings.SimulationHz,
                           {1, 1001}, &resources, error), error);
        Check(authority->BeginExecution(error), error);
        ServerHostStatus players;
        ClientHostStatus connection;
        Check(server.Send(ServerHostPhase::Starting, players, error), error);
        const auto hello = Admission::Hello(Admission::HelloPrefix(launch.InstanceID, asset.Guid, asset.LocalID),
                                            settings.PhysicsBackend, settings.SimulationHz, {2, 1002});
        const auto start = Clock::now();
        unsigned sent = 0, stalledFrames = 0;
        std::optional<Clock::time_point> loading;
        std::uint64_t heldProgress = 0;
        while (Clock::now() - start < 28s) {
            Check(PumpServer(server, players, error), error);
            Check(client.Receive(connection, error), error);
            StartExecution(client, *display, *view, executing, error);
            Check(client.Send(error), error);
            if (loading) {
                Check(fast.Receive(fastStatus, error), error);
                StartExecution(fast, *other, *otherView, fastExecuting, error);
                Check(fast.Send(error), error);
            }
            silent.Pump();
            ReliableUdpEvent event;
            while (silent.Poll(event)) {
                if (event.Type == ReliableUdpEventType::Connected)
                    Check(silent.Send(event.Peer, Frame(hello.begin(), hello.end())), silent.LastError());
                else if (event.Type == ReliableUdpEventType::Disconnected)
                    Check(false, "Waiting for a scene ACK disconnected an otherwise live peer");
                else {
                    ++stalledFrames;
                    Check(stalledFrames <= 3 &&
                          (stalledFrames == 2) == Admission::ReadControl(event.Data, Admission::Start).has_value(),
                          "Unacknowledged page was resent or missed Start");
                }
            }
            upstream.Pump();
            downstream.Pump();
            if (!resources.Loads || resources.Hold) {
                Check(!view->GetChildCount() && !executing && players.Players <= 1 &&
                      connection.State == ClientHostState::Connecting, "Premature scene preparation");
            }
            if (resources.Pending && resources.Hold) {
                if (!loading) {
                    loading = Clock::now();
                    heldProgress = client.JoinProgress();
                    Check(fast.Start(*other, *otherView, asset, parallel, settings.PhysicsBackend,
                                     settings.SimulationHz, {3, 1003}, &fastResources, error), error);
                }
                if (fastExecuting && fastStatus.State == ClientHostState::Connected &&
                    hero->GetName() == "Start") {
                    Check(otherView->FindChild("Start"), "Concurrent client missed the original tree");
                    hero->SetName("CaughtUp");
                }
                Check(upstream.Frames.empty() && downstream.Frames.empty() && sent >= 4 &&
                      downstream.Gameplay.empty() && downstream.Calls.empty() && !client.HasControl() &&
                      client.JoinProgress() == heldProgress, "Gameplay or phantom progress while loading");
                if (Clock::now() - *loading > 16s) {
                    Check(otherView->FindChild("CaughtUp") && players.Players == 1,
                          "A paused join blocked another client's admission or live updates");
                    resources.Hold = false;
                }
            }
            while (!upstream.Frames.empty()) {
                downstream.Send(upstream.Frames.front());
                upstream.Frames.pop_front();
            }
            while (!upstream.Gameplay.empty()) {
                downstream.Send(upstream.Gameplay.front());
                upstream.Gameplay.pop_front();
            }
            while (!downstream.Frames.empty()) {
                upstream.Send(downstream.Frames.front());
                downstream.Frames.pop_front();
                ++sent;
            }
            Check(players.Players <= 2, "Silent peer was admitted");
            if (connection.State == ClientHostState::Connected) break;
            std::this_thread::sleep_for(5ms);
        }
        const auto* replica = view->FindChild("CaughtUp");
        Check(stalledFrames == 3 && executing && fastExecuting && players.Players == 2 &&
              connection.State == ClientHostState::Connected && sent > 4 && replica &&
              replica->GetChildCount() == 160, "Join timed out or missed a catch-up change");
    }
    Check(other->EndExecution(error) && display->EndExecution(error) && authority->EndExecution(error), error);
    std::cout << "PASS multi-page scene, pause over 15 seconds, concurrent stall isolated, catch-up before Ready\n";
}

void CheckInterruptedJoin(const char* sdk) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    std::unique_ptr<IGRuntime> authority(Export(sdk));
    std::string error;
    Check(authority && authority->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error), error);
    auto* scene = authority->CreateScene("Empty");
    Check(scene, "Missing authority scene");
    scene->SetSimulationEnabled(true);
    ReliableUdpLink port;
    Check(port.Listen(0), port.LastError());
    ServerHostLaunch launch;
    launch.ListenHost = "127.0.0.1";
    launch.Transport = "udp";
    launch.InstanceID = "empty";
    launch.Port = port.Port();
    port.Close();
    const ResourceReference asset{"abc12345678901234567890123456789", 1};
    LocalReplicationServer server;
    Check(server.Start(*authority, *scene, asset, launch, {}).State == ServerHostState::Starting,
          "Empty server failed");
    Check(authority->BeginExecution(error), error);
    ServerHostStatus players;
    Check(server.Send(ServerHostPhase::Starting, players, error), error);
    enum class Case { Missing, Disconnect, StaleComplete, StaleResume, Reconnect };
    std::optional<Admission::Token> previous;
    for (auto test : {Case::Missing, Case::Disconnect, Case::StaleComplete, Case::StaleResume, Case::Reconnect}) {
        std::unique_ptr<IGRuntime> display(Export(sdk));
        Check(display && display->SetScriptExecutionDomain(ScriptExecutionDomain::Client, error), error);
        auto* view = display->CreateScene("Client");
        Check(view, "Missing empty client");
        Endpoint upstream{Session::IsPlayerFrame, Session::IsReplyFrame};
        Endpoint downstream{Session::IsInputFrame, Session::IsRequestFrame};
        Check(upstream.Link.Connect(launch.Port) && downstream.Link.Listen(0), "Missing empty scene relay");
        const ClientHostLaunch join{launch.ListenHost, downstream.Link.Port(), "udp", launch.InstanceID, 1};
        ClientHostStatus status;
        Resources resources;
        resources.Fail = test == Case::Missing;
        resources.Hold = test == Case::Disconnect;
        bool executing = false;
        {
            LocalReplicationClient client;
            const auto& settings = authority->GetProjectSettings();
            Check(client.Start(*display, *view, asset, join, settings.PhysicsBackend, settings.SimulationHz,
                               {1, 1001 + static_cast<unsigned>(test)}, &resources, error), error);
            auto tick = [&] {
                Check(PumpServer(server, players, error), error);
                Check(client.Receive(status, error), error);
                StartExecution(client, *display, *view, executing, error);
                Check(client.Send(error), error);
                upstream.Pump();
                downstream.Pump();
                std::this_thread::sleep_for(1ms);
            };
            auto take = [&](Endpoint& from) {
                const auto end = Clock::now() + 3s;
                while (from.Frames.empty() && Clock::now() < end) tick();
                Check(!from.Frames.empty(), "Missing empty scene control or frame");
                auto frame = std::move(from.Frames.front());
                from.Frames.pop_front();
                return frame;
            };
            upstream.Send(take(downstream));
            downstream.Send(take(upstream)); // Server-assigned seat for this login attempt.
            const auto start = take(upstream);
            const auto token = Admission::ReadControl(start, Admission::Start);
            Check(token && (!previous || token->Connection != previous->Connection),
                  "Reconnect reused a scene transfer");
            downstream.Send(start);
            downstream.Send(take(upstream)); // Even an empty tree needs a real page and ACK.
            upstream.Send(take(downstream));
            const auto complete = take(upstream);
            Check(Admission::ReadControl(complete, Admission::Complete) == token &&
                  !display->IsScriptExecutionEnabled() && !resources.Loads && !players.Players,
                  "Empty scene bypassed the final ACK");
            downstream.Send(test == Case::StaleComplete ?
                Admission::Control(Admission::Complete, *previous) : complete);
            if (test == Case::StaleResume || test == Case::Reconnect) {
                const auto resume = take(downstream);
                Check(Admission::ReadControl(resume, Admission::ClientSceneReady) == token && executing &&
                      !client.HasControl() && !players.Players, "Empty scene skipped startup");
                upstream.Send(test == Case::StaleResume ?
                    Admission::Control(Admission::ClientSceneReady, *previous) : resume);
                if (test == Case::Reconnect) {
                    downstream.Send(take(upstream));
                    upstream.Send(take(downstream));
                    downstream.Send(take(upstream)); // READY
                    const auto end = Clock::now() + 3s;
                    while (upstream.Gameplay.empty() && Clock::now() < end) tick();
                    Check(!upstream.Gameplay.empty(), "No first player roster");
                    downstream.Send(upstream.Gameplay.front());
                    upstream.Gameplay.pop_front();
                    while (status.State != ClientHostState::Connected && Clock::now() < end) tick();
                    Check(status.State == ClientHostState::Connected && players.Players == 1 &&
                          !client.HasControl() && !view->GetChildCount(),
                          "Empty scene did not complete catch-up or granted invalid control");
                }
            } else {
                bool failed = false;
                const auto end = Clock::now() + 3s;
                while (!failed && Clock::now() < end) {
                    downstream.Link.Pump();
                    failed = !PumpClient(client, status, error);
                    if (test == Case::Disconnect && resources.Pending) downstream.Link.Close();
                    std::this_thread::sleep_for(1ms);
                }
                const auto expected = test == Case::Missing ? "missing local fixture" :
                    test == Case::Disconnect ? "Game UDP" : "unexpected scene Complete";
                Check(failed && resources.Cancelled && !client.NeedsExecution() &&
                      !display->IsScriptExecutionEnabled() && error.find(expected) != error.npos,
                      "Interrupted transfer was not cancelled: " + error);
            }
            previous = token;
            // Retire this relay on the server. Wait for its explicit terminal
            // event before asking the next connection to reuse the same seat.
            if (test != Case::StaleResume) upstream.Send(Frame{0});
            bool dropped = false;
            const auto end = Clock::now() + 3s;
            while (!dropped && Clock::now() < end) {
                upstream.Link.Pump();
                ReliableUdpEvent event;
                while (upstream.Link.Poll(event))
                    if (event.Type == ReliableUdpEventType::Disconnected) dropped = true;
                Check(PumpServer(server, players, error), error);
                if (test != Case::Reconnect) Check(!players.Players, "Invalid peer was admitted");
                std::this_thread::sleep_for(1ms);
            }
            Check(dropped && !players.Players, "Interrupted seat was not retired");
        }
        Check(resources.Cancelled, "Destroyed client retained a resource session");
        if (executing) Check(display->EndExecution(error), error);
    }
    Check(authority->EndExecution(error), error);
    std::cout << "PASS missing resource, paused disconnect, stale Complete and Resume, empty scene reconnect\n";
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
    Resources resources;
    const auto backend = authority->GetProjectSettings().PhysicsBackend;
    const auto simulationHz = authority->GetProjectSettings().SimulationHz;
    auto* hero = scene->CreateGameObject("Hero");
    Check(scene->BindObjectIdentity(hero, 11, error), error);
    constexpr auto controllerType = "f1f170f1f170f1f170f1f170f1f170f2";
    Register<Root>(*authority, "f1f170f1f170f1f170f1f170f1f170f1", "Root", hero);
    Register<Controller>(*authority, controllerType, "Controller", hero);
    Register<Controller>(*display, controllerType, "Controller");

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
              !oldClient.Start(*display, *view, asset, oldJoin, backend, simulationHz, {1, 1001}, &resources, error), "Framework accepted a TCP endpoint");
        constexpr auto invalid = "192.0.2.999";
        LocalReplicationServer rejectedServer;
        LocalReplicationClient rejectedClient;
        Check(rejectedServer.Start(*authority, *scene, asset, launch, invalid).State == ServerHostState::Failed,
              "Bad direct address fell back to a local listener");
        auto invalidJoin = join;
        invalidJoin.Host = invalid;
        Check(!rejectedClient.Start(*display, *view, asset, invalidJoin, backend, simulationHz, {1, 1001}, &resources, error) && !error.empty(),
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
        Check(client.Start(*display, *view, asset, join, backend, simulationHz, {1, 1001}, &resources, error), error);
        Check(authority->BeginExecution(error), error);
        bool executing = false;
        Check(view->GetChildCount() == 0, "Client populated the scene before the first batch");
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
            StartExecution(client, *display, *view, executing, error);
            if (connection.State == ClientHostState::Connected) Advance(*display, 1, &client);
            else Check(client.Send(error), error);
            upstream.Pump();
            downstream.Pump();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        auto receive = [&](Endpoint& end, bool gameplay = false,
                           std::source_location caller = std::source_location::current()) {
            auto& frames = gameplay ? end.Gameplay : end.Frames;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (frames.empty() && std::chrono::steady_clock::now() < until) tick();
            Check(!frames.empty(), std::string(&end == &upstream ? "Server" : "Client") +
                (gameplay ? " missing gameplay frame" : " missing world frame") +
                " at line " + std::to_string(caller.line()));
            auto frame = std::move(frames.front());
            frames.pop_front();
            return frame;
        };
        const auto hello = receive(downstream);
        if (!malformedInput) {
            // Replay the real client's hello on a separate link, changing only
            // its wire version. It must not consume the current login attempt.
            const std::string current(hello.begin(), hello.end());
            Check(current.starts_with("GS.REPL.7 "), "Unexpected client handshake");
            const auto old = "GS.REPL.6" + current.substr(current.find(' '));
            ReliableUdpLink previous;
            Check(previous.Connect(launch.Port), previous.LastError());
            bool sent = false, closed = false;
            const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!closed && std::chrono::steady_clock::now() < until) {
                tick();
                previous.Pump();
                ReliableUdpEvent event;
                while (previous.Poll(event)) {
                    Check(event.Type != ReliableUdpEventType::Frame, "Old wire received an admission frame");
                    if (event.Type == ReliableUdpEventType::Connected) {
                        Check(previous.Send(event.Peer, Frame(old.begin(), old.end())), previous.LastError());
                        sent = true;
                    } else closed = true;
                }
            }
            Check(sent && closed && !players.Players, "Server did not reject GS.REPL.6 before admission");
            // A mismatched copy must leave the real, identical login attempt
            // unused and must not install resources or begin scene reception.
            auto mismatchJoin = join;
            mismatchJoin.Port = launch.Port;
            Resources unused;
            LocalReplicationClient mismatch;
            std::string reason;
            Check(mismatch.Start(*display, *view, asset, mismatchJoin, backend, simulationHz == 30 ? 60 : 30,
                                 {1, 1001}, &unused, reason), reason);
            ClientHostStatus status;
            const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            bool rejected = false;
            while (!rejected && std::chrono::steady_clock::now() < limit) {
                tick();
                rejected = !mismatch.Receive(status, reason);
                if (!rejected) Check(mismatch.Send(reason), reason);
            }
            Check(rejected && reason.find("SIMULATION_HZ_MISMATCH") != reason.npos &&
                !mismatch.JoinProgress() && !unused.Loads && !players.Players && !display->IsExecuting(),
                "A mismatched simulation rate reached admission or lacked a diagnostic");
        }
        upstream.Send(hello);
        downstream.Send(receive(upstream)); // Assigned seat
        const auto firstStart = receive(upstream);
        const auto first = Admission::ReadControl(firstStart, Admission::Start);
        Check(first && first->Sequence == 1, "Missing Start");
        downstream.Send(firstStart);
        const auto original = receive(upstream);
        downstream.Send(original);
        const auto retired = receive(downstream);
        Check(client.JoinProgress() == 1, "Missing first admission progress");
        downstream.Send(original);
        Check(receive(downstream) == retired && client.JoinProgress() == 1,
              "Duplicate batch renewed admission progress or changed the ACK");
        auto* root = hero->GetComponent<Root>();
        Check(root != nullptr, "Missing replication root");
        // Commit a real script ownership change before releasing the held ACK.
        root->RevokeOwner = true;
        Advance(*authority);
        upstream.Send(retired);
        const auto replacementStart = receive(upstream);
        const auto next = Admission::ReadControl(replacementStart, Admission::Start);
        Check(next && next->Epoch > first->Epoch && next->Connection == first->Connection,
              "No new epoch for replacement baseline");
        downstream.Send(replacementStart);
        const auto replacement = receive(upstream);
        Check(!players.Players && !resources.Loads && !view->GetChildCount(),
              "A retired snapshot admitted the player or created a scene");
        upstream.Send(retired); // Must not unlock the replacement or queue another copy.
        downstream.Send(replacement);
        const auto current = receive(downstream);
        Check(current != retired && client.JoinProgress() == 2 && !players.Players &&
              connection.State == ClientHostState::Connecting,
              "Client did not await confirmation of the replacement");
        Check(!client.RoundTripMilliseconds() && downstream.Frames.empty(),
              "RTT traffic started before admission");
        if (malformedInput) client.EnableLatencyMeasurement(false);
        Check(!root->Occupant && upstream.Gameplay.empty() && downstream.Gameplay.empty() &&
              upstream.Calls.empty() && downstream.Calls.empty(),
              "Gameplay started before admission");
        // The initial ACK only unlocks Complete. Keep a later live delta
        // outstanding across the independent input and command checks below.
        hero->SetName("DuringJoin");
        upstream.Send(current);
        upstream.Send(current);
        const auto complete = receive(upstream);
        Check(Admission::ReadControl(complete, Admission::Complete) == next && !resources.Loads &&
              !view->GetChildCount() && !executing && !players.Players, "Incorrect Complete boundary");
        downstream.Send(complete);
        const auto ready = receive(downstream);
        Check(Admission::ReadControl(ready, Admission::ClientSceneReady) == next && resources.Loads &&
              executing && !players.Players && !client.HasControl(), "Client resumed before startup");
        upstream.Send(ready);
        downstream.Send(receive(upstream)); // CatchUp
        const auto caughtUp = receive(downstream);
        auto* replica = display->QuerySceneObjectByFileID(view, 11);
        Check(replica && replica->GetName() == "DuringJoin" && !players.Players &&
              !client.HasControl(), "Missed change or premature admission while catching up");
        hero->SetName("AfterSnapshot");
        upstream.Send(caughtUp);
        upstream.Send(caughtUp);
        const auto admitted = receive(upstream);
        Check(Admission::ReadControl(admitted, Admission::Ready).has_value(), "Missing admission");
        downstream.Send(admitted);
        downstream.Send(receive(upstream)); // Live
        const auto delta = receive(downstream);
        Check(replica->GetName() == "AfterSnapshot" && players.Players == 1 &&
              !client.HasControl() && connection.State == ClientHostState::Connecting,
              "Missed live change or exposed admission before the first roster");
        // Hold the world ACK while control, input and the result of a successful
        // simulation step make a complete round trip. Replay the same jump.
        auto* controller = replica->GetComponent<Controller>();
        Check(controller != nullptr, "Missing controls");
        Check(!controller->Local && !controller->Updated && !controller->Sent &&
              controller->EarlyAttempt && !controller->EarlyAccepted &&
              downstream.Gameplay.empty() && downstream.Calls.empty(), "Client submitted before admission");
        upstream.Send(caughtUp); // A duplicate final ACK cannot release a live frame.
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
        Check(client.HasControl() && root->Occupant && root->Occupant == controller->Local && controller->Sent &&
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
            // Interleave a Live page inside the second eight-reply slice. Older
            // callbacks must still see the old name, newer ones the committed
            // rename, all within one shared per-tick callback budget.
            for (int i = 0; i < BeforeRename; ++i) {
                downstream.Send(upstream.Calls.front());
                upstream.Calls.pop_front();
            }
            downstream.Send(change);
            upstream.ForwardCalls(downstream);
            const auto replied = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while ((downstream.Frames.empty() || controller->Replies < BurstSize) &&
                   std::chrono::steady_clock::now() < replied) {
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
            auto nextData = [&](Endpoint& from, std::source_location caller = std::source_location::current()) {
                for (;;) {
                    auto bytes = receive(from, false, caller);
                    if (!Session::IsClockFrame(bytes)) return bytes;
                    (&from == &upstream ? downstream : upstream).Send(bytes);
                }
            };
            root->SendMarker = true;
            const auto marker = nextData(upstream);
            Check(Session::IsCustomFrame(marker), "Missing script marker");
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
            // Hold events in the relay first. An unacknowledged scene change
            // can prevent the authority from publishing object-scoped events.
            std::array<Frame, Signals> signals;
            for (auto& signal : signals) {
                signal = nextData(upstream);
                Check(Session::IsEventFrame(signal), "An ordered signal was skipped");
            }
            // The first signal must see both the marker and the new name.
            hero->SetName("BeforeSignals");
            const auto rename = nextData(upstream);
            downstream.Send(marker);
            downstream.Send(rename);
            for (const auto& signal : signals) {
                // Both sends enqueue complete messages. KCP only suppresses duplicate datagrams.
                downstream.Send(signal);
                downstream.Send(signal);
            }
            for (int i = 0; i < 200 && controller->Received < SignalDeliveries; ++i) tick();
            Check(controller->Markers == 1 && controller->Ordered,
                  "An event crossed an earlier custom callback or uncommitted Live change");
            upstream.Send(nextData(downstream)); // Live acknowledgement
            Check(controller->Received == SignalDeliveries && controller->Snapshot.State.Edges == 12 &&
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
                  controller->Received == SignalDeliveries, "Retired command or state survived re-grant");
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
            bool checking = false;
            while (PumpClient(client, connection, error)) {
                if (client.CheckingReplacement()) checking = true;
                const auto deadline = checking ? stop + std::chrono::seconds(2) : stop;
                Check(!client.Replaced() && std::chrono::steady_clock::now() < deadline,
                      "Client did not observe closed link or classified unknown disconnect as replacement");
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            Check(checking, "Disconnected client skipped independent replacement inquiry");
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

void CheckLifecycle(const char* sdk);
void CheckPressure(const char* sdk);
void CheckPopulation(const char* sdk);

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--lifecycle") {
            CheckLifecycle(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--pressure") {
            CheckPressure(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--population") {
            CheckPopulation(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--interrupted") {
            CheckInterruptedJoin(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--progress") {
            CheckJoinProgress(argv[2]);
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--version-check") {
            CheckModule(argv[2], MultiplayerDriver::Framework);
            CheckModule(argv[3], MultiplayerDriver::VersionMismatch);
            return 0;
        }
        Check(argc == 2 || (argc == 3 && std::string_view(argv[2]).starts_with("--frame-timing=")),
              "Missing Runtime SDK path");
        LaunchArguments();
        Run(argv[1], false);
        Run(argv[1], true);
        std::cout << "PASS replacement, admission, ACKs, input, suspension, request and reply bursts, "
                     "held movement, duplicate input suppression, repeated event delivery, disconnect\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
