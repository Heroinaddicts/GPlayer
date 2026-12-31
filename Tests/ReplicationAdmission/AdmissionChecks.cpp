#include "../../Client/LocalMultiplayer.h"
#include <Transport/ServiceLink.h>
#include <Transport/AdmissionTicket.h>
#include <Transport/StartupResources.h>
#include <Transport/ReliableUdpLink.h>
#include <GFrameworkApi.h>
#include <Session.h>
#include <GRuntimeExport.h>
#include <chrono>
#include <cmath>
#include <deque>
#include <iostream>
#include <memory>
#include <span>
#include <vector>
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

namespace {
using namespace GameSproutHost;
using namespace GRuntime;
using namespace GPlayer;
using Frame = std::vector<std::uint8_t>;
using namespace GFramework::Transport;
using GFramework::Session;

static_assert(std::string_view(ReplicationWireTag) == "GS.REPL.9");
static_assert(Admission::Assigned == "GS.REPL.9 ASSIGNED " && Admission::Ready == "GS.REPL.9 READY ");
static_assert(Admission::ClientReady == "GS.REPL.9 CLIENT_READY ");
static_assert(Admission::Mismatch == "GS.REPL.9 PHYSICS_BACKEND_MISMATCH");
static_assert(Admission::RateMismatch == "GS.REPL.9 SIMULATION_HZ_MISMATCH");

void Check(bool success, const std::string& why) {
    if (!success) throw std::runtime_error(why);
}

void CheckModule(const char* path, MultiplayerDriver expectedClient, MultiplayerDriver expectedServer) {
#if defined(_WIN32)
    auto module = LoadLibraryA(path);
#elif defined(__APPLE__)
    auto module = OpenMacGameLogic(path);
#else
    auto module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
#endif
    Check(module != nullptr, "Cannot load test GameLogic");
    const auto offline = CheckFrameworkMarker(module, GameLogicTarget::Client);
    const auto clientDriver = ResolveMultiplayerDriver(module, GameLogicTarget::Client);
    const auto serverDriver = ResolveMultiplayerDriver(module, GameLogicTarget::Server);
    const auto marker = expectedClient == MultiplayerDriver::VersionMismatch ? FrameworkMarker::VersionMismatch :
                        expectedClient == MultiplayerDriver::TargetMismatch ? FrameworkMarker::TargetMismatch :
                        FrameworkMarker::Current;
    bool rejected = true;
    if (marker != FrameworkMarker::Current) {
        std::string detail;
        LocalMultiplayer client;
        rejected = !client.Resolve(module, {}, detail) &&
            detail == (marker == FrameworkMarker::TargetMismatch ? ClientTargetError : FrameworkVersionError);
    }
#if defined(_WIN32)
    FreeLibrary(module);
#else
    dlclose(module);
#endif
    Check(offline == marker && clientDriver == expectedClient && serverDriver == expectedServer && rejected,
          std::string("Unexpected Framework version, target or driver for ") + path);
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

void CheckTickets() {
    using namespace Admission;
    constexpr Login login{9, 8};
    constexpr Ticket ticket{3, 2, 1, 9};
    Check(Control(Assigned, login, ticket) == "GS.REPL.9 ASSIGNED 9 8 3 2 1", "Wrong ticket order");
    for (const auto kind : {Assigned, ClientReady, Ready}) {
        const auto wire = Control(kind, login, ticket);
        Check(ReadTicket(wire, kind, login) == ticket && !ReadTicket(wire, kind, {8, 8}) &&
              !ReadTicket(wire, kind, {9, 7}), "Ticket not bound to launch");
        constexpr Login last{UINT64_MAX, UINT64_MAX};
        constexpr Ticket full{UINT64_MAX, UINT64_MAX, UINT64_MAX, UINT64_MAX};
        Check(ReadTicket(Control(kind, last, full), kind, last) == full, "Truncated ticket");
        for (auto fields : {"9 8 3 2", "9 8 0 2 1", "9 8 3 0 1", "9 8 3 2 0", "9 8 3 02 1",
                            "9 8 3 2 1 ", "9 8 3 2 1 1", "9 8 3 2 18446744073709551616"})
            Check(!ReadTicket(std::string(kind) + fields, kind, login), "Accepted malformed ticket");
    }
    Check(!ReadTicket(Control(Ready, login, ticket), ClientReady, login) &&
          Control(Assigned, {7, 8}, ticket).empty(), "Wrong stage or player accepted");
}

struct Endpoint {
    ReliableUdpLink Link;
    std::uint32_t Peer = 0;
    std::deque<Frame> Frames;
    bool Gone = false, Probing = false;
    void Pump() {
        Link.Pump();
        ReliableUdpEvent event;
        while (Link.Poll(event)) {
            if (event.Type == ReliableUdpEventType::Disconnected) Gone = true;
            else if (event.Type == ReliableUdpEventType::Connected) Peer = event.Peer;
            else {
                Check(!event.Data.empty(), "Empty host frame");
                if (Probing && Session::IsRosterFrame(event.Data)) continue;
                Frames.push_back(std::move(event.Data));
            }
        }
    }
    void Send(const Frame& bytes) { Check(Link.Send(Peer, bytes), Link.LastError()); }
};

void Advance(IGRuntime& runtime, unsigned steps = 1, ClientTransport* client = nullptr) {
    const float dt = 1.f / runtime.GetProjectSettings().SimulationHz;
    runtime.AdvanceFrame(steps ? dt * steps : dt * .5f, steps, dt, 0);
    runtime.CompleteInputFrame();
    std::string error;
    // The windowed host must flush project bytes before presentation.
    if (client) Check(client->Send(error), error);
    Check(runtime.EndFrame(error), error);
}

bool PumpServer(ServerTransport& server, ServerHostStatus& players, std::string& error) {
    return server.Receive(ServerHostPhase::Serving, error) && server.Send(ServerHostPhase::Serving, players, error);
}

bool PumpClient(ClientTransport& client, ClientHostStatus& connection, std::string& error) {
    return client.Receive(connection, error) && client.Send(error);
}

// No gameplay or simulation advances here. A delay held in the relay must be
// included in RTT even though the client's socket connects to local loopback.
void CheckLatency(ServerTransport& server, ClientTransport& client,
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
    bool Begin(std::span<const ResourceReference> roots, std::string&) override {
        Check(roots.size() == 1 && roots[0].Guid == "abc12345678901234567890123456789" &&
              roots[0].LocalID == 1, "Expected only the local startup scene");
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

void StartExecution(ClientTransport& client, IGRuntime& display, IScene& view,
                    bool& executing, std::string& error) {
    if (!client.NeedsExecution()) return;
    Check(!executing && !GFramework::GetServices(&display), "Repeated startup or premature control");
    Check(!display.IsScriptExecutionEnabled(), "Client execution began before local startup");
    std::string early;
    Check(!client.ExecutionStarted(early) && !early.empty() && client.NeedsExecution(),
          "Accepted readiness before Runtime startup");
    Check(client.BeginClient(error), error);
    Check(!client.ExecutionStarted(early), "Accepted readiness before BeginExecution");
    view.SetSimulationEnabled(true);
    Check(display.BeginExecution(error), error);
    display.SetInputEnabled(false);
    executing = true;
    Check(client.ExecutionStarted(error), error);
    auto* services = GFramework::GetServices(&display);
    Check(!client.NeedsExecution() && services && services->GetClientService() &&
          !services->GetClientService()->GetLocalPlayer(), "Invalid post-execution state");
}

enum class Mode { Normal, Hold, Cancel, Fail, StaleClient, StaleServer };

void Run(const char* sdk, Mode mode) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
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
    Check(hero && view->CreateGameObject("LocalOnly"), "Missing local objects");
    Endpoint upstream, downstream;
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
    if (mode == Mode::Normal) {
        // Both local ports are valid. Silently using either would accept a
        // broken direct configuration and report a misleading later timeout.
        auto oldJoin = join;
        oldJoin.Transport = "tcp";
        auto oldLaunch = launch;
        oldLaunch.Transport = "tcp";
        ServerTransport oldServer;
        ClientTransport oldClient;
        Check(oldServer.Start(*authority, asset, oldLaunch, {}).State == ServerHostState::Failed &&
              !oldClient.Start(*display, asset, oldJoin, backend, simulationHz, {1, 1001}, &resources, error), "Framework accepted a TCP endpoint");
        constexpr auto invalid = "192.0.2.999";
        ServerTransport rejectedServer;
        ClientTransport rejectedClient;
        Check(rejectedServer.Start(*authority, asset, launch, invalid).State == ServerHostState::Failed,
              "Bad direct address fell back to a local listener");
        auto invalidJoin = join;
        invalidJoin.Host = invalid;
        Check(!rejectedClient.Start(*display, asset, invalidJoin, backend, simulationHz, {1, 1001}, &resources, error) && !error.empty(),
              "Bad direct address fell back to a local connection");
        error.clear();
    }
    resources.Hold = mode == Mode::Hold || mode == Mode::Cancel;
    resources.Fail = mode == Mode::Fail;
    constexpr Admission::Login login{1, 1001};
    const auto hello = Admission::Hello(Admission::HelloPrefix(launch.InstanceID, asset.Guid, asset.LocalID),
                                        backend, simulationHz, login);
    {
        ServerTransport server;
        ClientTransport client;
        Check(server.Start(*authority, asset, launch, {}).State == ServerHostState::Starting,
              "Server start failed");
        Check(upstream.Link.Connect(launch.Port), upstream.Link.LastError());
        Check(client.Start(*display, asset, join, backend, simulationHz, login, &resources, error), error);
        Check(authority->BeginExecution(error), error);
        ServerHostStatus players;
        ClientHostStatus connection;
        Check(server.Send(ServerHostPhase::Starting, players, error), error);
        Admission::Ticket ticket;
        bool started = false, assigned = false, executing = false, reported = false, ready = false;
        bool roster = false, finished = false;
        unsigned held = 0, active = 0;
        auto stale = [&](std::string_view kind) {
            auto invalid = ticket;
            ++invalid.Generation;
            const auto text = Admission::Control(kind, login, invalid);
            return Frame(text.begin(), text.end());
        };
        const auto until = Clock::now() + 6s;
        while (!finished && Clock::now() < until) {
            Check(server.Receive(ServerHostPhase::Serving, error), error);
            Advance(*authority);
            Check(server.Send(ServerHostPhase::Serving, players, error), error);
            if (!reported || mode == Mode::StaleClient)
                Check(!players.Players, "Premature admission");
            if (!client.Receive(connection, error)) {
                Check((mode == Mode::Fail && !executing && error.find("missing local fixture") != error.npos) ||
                      (mode == Mode::StaleServer && ready && error.find("stale") != error.npos), error);
                Check(connection.State != ClientHostState::Connected, "Connected on join failure");
                finished = true;
                break;
            }
            if (resources.Pending && resources.Hold) {
                Check(!executing && !reported && !client.NeedsExecution() &&
                      client.JoinProgress() == 1 + resources.Milestones, "Idle load reported progress");
                if (++held == 4) ++resources.Milestones;
                if (held == 12) {
                    if (mode == Mode::Cancel) {
                        finished = true;
                        break;
                    }
                    resources.Hold = false;
                }
            }
            StartExecution(client, *display, *view, executing, error);
            Check(client.Send(error), error);
            downstream.Pump();
            upstream.Pump();
            if (upstream.Gone) {
                Check(mode == Mode::StaleClient && reported && !ready, "Unexpected server disconnect");
                finished = true;
                break;
            }
            Check(!downstream.Gone, "Unexpected client disconnect");
            while (upstream.Peer && !downstream.Frames.empty()) {
                const auto& frame = downstream.Frames.front();
                const std::string_view text(reinterpret_cast<const char*>(frame.data()), frame.size());
                if (!started) {
                    Check(text == hello, "Unexpected hello");
                    started = true;
                } else if (!reported) {
                    Check(executing && assigned && Admission::ReadTicket(text, Admission::ClientReady, login) == ticket,
                          "Unexpected frame before execution");
                    reported = true;
                    if (mode == Mode::StaleClient) {
                        upstream.Send(stale(Admission::ClientReady));
                        downstream.Frames.pop_front();
                        continue;
                    }
                } else throw std::runtime_error("Unexpected automatic client traffic");
                upstream.Send(frame);
                downstream.Frames.pop_front();
            }
            while (!upstream.Frames.empty()) {
                const auto& frame = upstream.Frames.front();
                const std::string_view text(reinterpret_cast<const char*>(frame.data()), frame.size());
                if (!assigned) {
                    auto value = Admission::ReadTicket(text, Admission::Assigned, login);
                    Check(started && value.has_value(), "Missing assignment");
                    ticket = *value;
                    assigned = true;
                } else if (!ready) {
                    Check(reported && Admission::ReadTicket(text, Admission::Ready, login) == ticket,
                          "Unexpected traffic before READY");
                    ready = true;
                    if (mode == Mode::StaleServer) {
                        downstream.Send(stale(Admission::Ready));
                        upstream.Frames.pop_front();
                        continue;
                    }
                } else if (Session::IsRosterFrame(frame)) roster = true;
                else throw std::runtime_error("Unexpected automatic server traffic");
                downstream.Send(frame);
                upstream.Frames.pop_front();
            }
            if (connection.State == ClientHostState::Connected) {
                Check(roster && ready && executing && players.Players == 1, "Connected before admission");
                auto* online = GFramework::GetServices(display.get())->GetClientService()->GetLocalPlayer();
                Check(online && online->Guid() == login.PlayerId, "Wrong local GUID");
                if (!active++) {
                    hero->SetName("ServerOnly");
                    Check(scene->CreateGameObject("NewServerObject"), "Cannot modify server world");
                }
                Advance(*display);
                Check(view->GetChildCount() == 1 && view->FindChild("LocalOnly"), "Changed client local scene");
                if (active == 20) {
                    Check(mode == Mode::Normal || mode == Mode::Hold, "Invalid join succeeded");
                    if (mode == Mode::Normal) {
                        upstream.Probing = downstream.Probing = true;
                        CheckLatency(server, client, upstream, downstream);
                    }
                    finished = true;
                }
            }
            std::this_thread::sleep_for(1ms);
        }
        Check(finished && resources.Loads == 1, "Admission stalled or repeated startup load");
        Check(server.Receive(ServerHostPhase::Draining, error) &&
              server.Send(ServerHostPhase::Draining, players, error) &&
              players.State == ServerHostState::Drained && !players.Players, "Drain failed");
    }
    Check(!GFramework::GetServices(display.get()) && !GFramework::GetServices(authority.get()),
          "Services survived host teardown");
    Check(resources.Cancelled && !resources.Pending, "Leaked local load");
    if (display->IsScriptExecutionEnabled()) Check(display->EndExecution(error), error);
    Check(authority->EndExecution(error), error);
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
            for (auto mode : {Mode::Cancel, Mode::Fail, Mode::StaleClient, Mode::StaleServer}) Run(argv[2], mode);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--progress") {
            Run(argv[2], Mode::Hold);
            return 0;
        }
        if (argc == 15 && std::string_view(argv[1]) == "--version-check") {
            using enum MultiplayerDriver;
            CheckModule(argv[2], Framework, TargetMismatch);
            CheckModule(argv[3], VersionMismatch, VersionMismatch);
            CheckModule(argv[4], Project, TargetMismatch);
            CheckModule(argv[5], VersionMismatch, VersionMismatch);
            CheckModule(argv[6], VersionMismatch, VersionMismatch);
            CheckModule(argv[7], Project, TargetMismatch);
            CheckModule(argv[8], TargetMismatch, Framework);
            CheckModule(argv[9], TargetMismatch, Project);
            CheckModule(argv[10], Invalid, TargetMismatch);
            for (int i = 11; i < argc; ++i) CheckModule(argv[i], TargetMismatch, TargetMismatch);
            return 0;
        }
        Check(argc == 2 || (argc == 3 && std::string_view(argv[2]).starts_with("--frame-timing=")),
              "Missing Runtime SDK path");
        LaunchArguments();
        CheckTickets();
        Run(argv[1], Mode::Normal);
        std::cout << "PASS ticket admission, independent local scenes, roster and RTT\n";
        return 0;
    } catch (const std::exception& failure) {
        std::cerr << failure.what() << '\n';
        return 1;
    }
}
