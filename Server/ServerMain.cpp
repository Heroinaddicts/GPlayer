#include "GRuntimeExport.h"
#include "HostingControl.h"
#include "PackagedGameLogic.h"
#include "PlayerPackage.h"
#include "PlayerLog.h"
#include "PhysicsLaunch.h"
#include "Replication/GameLogicDriver.h"
#include <Transport/ServiceLink.h>
#include "Replication/GameLogicSymbol.h"
#include <GameSproutFramework/FrameworkApi.h>
#include <GameSproutFramework/ConfigData.hpp>
#include <Session.h>
#include "../../Tools/FrameTimingOptions.h"
#if defined(_WIN32)
#include "ServerStepWait.h"
#endif
#if defined(__APPLE__)
#include "Platforms/macOS/GameLogic.h"
#include <mach-o/dyld.h>
#endif
#include <algorithm>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <optional>
#include <thread>

GSF_EMBED_FRAMEWORK_VERSION();

namespace {
using namespace GameSproutHost;
using namespace GRuntime;
using GPlayer::HostingControl;
namespace fs = std::filesystem;
volatile std::sig_atomic_t Interrupted = 0;
void Interrupt(int) { Interrupted = 1; }

// Project strings are never used as log messages. Only validated diagnostic
// identifiers can leave this process, copied before Stop invalidates views.
struct Failure {
    std::string Stage, Code;
};

fs::path BinaryDirectory() {
#if defined(__APPLE__)
    std::uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (!size || _NSGetExecutablePath(path.data(), &size)) throw Failure{"load", "BINARY_DIRECTORY"};
    std::error_code error;
    const auto executable = fs::canonical(path.c_str(), error);
    if (error) throw Failure{"load", "BINARY_DIRECTORY"};
    return executable.parent_path();
#elif defined(__linux__)
    std::error_code error;
    const auto executable = fs::read_symlink("/proc/self/exe", error);
    if (error || !executable.is_absolute()) throw Failure{"load", "BINARY_DIRECTORY"};
    return executable.parent_path();
#else
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length == path.size()) throw Failure{"load", "BINARY_DIRECTORY"};
    path.resize(length);
    return fs::path(path).parent_path();
#endif
}

class World {
    GPlayer::PlayerLog Log;
    GPlayer::Package Package;
    std::unique_ptr<IGRuntime> Runtime;
    GFramework::ConfigDataBinding Config;
#if defined(_WIN32)
    HMODULE Library = nullptr;
#else
    void* Library = nullptr;
#endif
    const ServerHostAPI* Host = nullptr;
    std::unique_ptr<GFramework::Transport::ServerTransport> Transport;
    std::optional<GFramework::Session> ProjectServices;
    void* Project = nullptr;
    bool Executing = false, Started = false, Initialized = false;
    std::uint32_t Players = 0;

    bool Apply(const ServerHostStatus& status, ServerHostPhase phase) {
        using State = ServerHostState;
        using Phase = ServerHostPhase;
        if (status.State == State::Failed) {
            const auto stage = status.Stage;
            const auto code = status.Code;
            if ((stage == "bind" || stage == "load" || stage == "init" || stage == "run" || stage == "drain") &&
                !code.empty() && code.size() <= 96 && code.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-") == std::string_view::npos)
                throw Failure{std::string(stage), std::string(code)};
            throw Failure{"run", "INVALID_PROJECT_FAILURE"};
        }
        Players = status.Players;
        switch (phase) {
        case Phase::Starting:
            if (Players || (status.State != State::Ready && (Initialized || status.State != State::Starting)))
                throw Failure{"init", "INVALID_START_STATUS"};
            Initialized = status.State == State::Ready;
            break;
        case Phase::Serving:
            if (status.State != State::Ready) throw Failure{"run", "INVALID_SERVING_STATUS"};
            break;
        case Phase::Draining:
            if (status.State == State::Drained && !Players) return true;
            if (status.State != State::Draining) throw Failure{"drain", "INVALID_DRAIN_STATUS"};
            break;
        }
        return false;
    }

public:
    ~World() { Shutdown(); }

    void Open(const fs::path& root, HostingControl& control, std::string_view directIPv4,
              std::optional<PhysicsBackend> physics) {
        std::string error;
        if (!Package.Open(root / "Game", error)) {
            std::cerr << "Game/Player.json: " << error << '\n';
            throw Failure{"load", "INVALID_PLAYER_MANIFEST"};
        }
        if (!Package.Headless() || !Package.HasGameLogic()) throw Failure{"load", "SERVER_PROFILE_REQUIRED"};
        const auto utf8 = root.u8string();
        Runtime.reset(Export(std::string(utf8.begin(), utf8.end())));
        if (!Runtime) throw Failure{"load", "RUNTIME_LOAD_FAILED"};
        if (!Runtime->RegisterLogListener(&Log)) throw Failure{"init", "RUNTIME_LOG_LISTENER_FAILED"};
        if (!Runtime->SetScriptExecutionDomain(ScriptExecutionDomain::Server, error))
            throw Failure{"init", "SCRIPT_DOMAIN_FAILED"};
        Runtime->SetResourceProvider(&Package);
        if (!Config.Publish(Runtime.get(), Package.ConfigData(), error))
            throw Failure{"init", "CONFIG_SERVICE_FAILED"};
        Runtime->SetInputEnabled(false);
        if (!Package.LoadProjectSettings(*Runtime, error, physics)) {
            // Keep the failure report stable. Do not echo project values or
            // parser text into the hosted process log.
            std::cerr << "Game/ProjectSettings.json: "
                      << (error.find("PhysicsBackend") != std::string::npos ? "expected PhysicsBackend Jolt or PhysX" :
                          error.find("SimulationHz") != std::string::npos ? "expected SimulationHz integer 15..120" :
                          "cannot load project settings") << '\n';
            throw Failure{"load", "INVALID_PROJECT_SETTINGS"};
        }

#if defined(__APPLE__)
        Library = GPlayer::OpenMacGameLogic((root / "libGameLogic.dylib").c_str());
#elif defined(__linux__)
        Library = ::dlopen((root / "libGameLogic.so").c_str(), RTLD_NOW | RTLD_LOCAL);
#else
        const auto path = root / "GameLogic.dll";
        Library = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
#endif
        if (!Library) throw Failure{"load", "GAME_LOGIC_LOAD_FAILED"};
        const auto driver = GPlayer::ResolveMultiplayerDriver(Library, GPlayer::GameLogicTarget::Server);
        if (driver == GPlayer::MultiplayerDriver::VersionMismatch)
            throw Failure{"load", "FRAMEWORK_VERSION_MISMATCH"};
        if (driver == GPlayer::MultiplayerDriver::TargetMismatch)
            throw Failure{"load", "FRAMEWORK_TARGET_MISMATCH"};
        if (!directIPv4.empty() && driver != GPlayer::MultiplayerDriver::Framework)
            throw Failure{"init", "DIRECT_GAME_REQUIRES_FRAMEWORK"};
        if (driver == GPlayer::MultiplayerDriver::Invalid)
            throw Failure{"load", "FRAMEWORK_HOST_ABI"};
        if (driver == GPlayer::MultiplayerDriver::Framework) {
            Transport = std::make_unique<GFramework::Transport::ServerTransport>();
        } else {
            const auto host = reinterpret_cast<fGetServerHost>(GPlayer::GameLogicSymbol(Library, ServerHostEntryName));
            Host = host ? host() : nullptr;
            if (!Host || Host->Version != ServerHostABIVersion || !Host->Start || !Host->Tick || !Host->Stop)
                throw Failure{"load", "SERVER_HOST_ABI"};
            if (!ProjectServices.emplace().BeginServer(*Runtime, error)) throw Failure{"init", "FRAMEWORK_START_FAILED"};
        }
        if (!GPlayer::RegisterPackagedGameLogic(*Runtime, Library, error))
            throw Failure{"load", "GAME_LOGIC_ABI"};

        IScene* scene = nullptr;
        if (!Package.LoadFirstScene(*Runtime, scene, error) || !scene) throw Failure{"load", "SCENE_LOAD_FAILED"};
        scene->SetSimulationEnabled(true);
        if (Transport)
            Apply(Transport->Start(*Runtime, Package.FirstSceneReference(), control.Launch(), directIPv4),
                  ServerHostPhase::Starting);
        if (!control.Poll() || !Runtime->BeginExecution(error)) throw Failure{"init", "BEGIN_EXECUTION_FAILED"};
        Executing = true;
        if (!control.Poll()) throw Failure{"init", "START_CANCELLED"};
        ServerHostStatus status;
        if (Transport) {
            // Script instances now exist, and no simulation step has run yet.
            if (!Transport->Send(ServerHostPhase::Starting, status, error))
                throw Failure{"init", "REPLICATION_START_FAILED"};
        } else {
            Started = true;
            Host->Start(Runtime.get(), control.Launch(), Project, status);
        }
        Apply(status, ServerHostPhase::Starting);
        std::cout << "Opened headless world" << std::endl;
    }

    // No control worker is allowed to advance the progress counter or invoke
    // project callbacks. A completed fixed step gates the first ready report.
    bool Simulate(HostingControl& control) {
        using Clock = std::chrono::steady_clock;
        const auto simulationHz = Runtime->GetProjectSettings().SimulationHz;
        const auto step = static_cast<float>(1.0 / simulationHz);
        const auto interval = std::chrono::duration_cast<Clock::duration>(std::chrono::seconds{1}) / simulationHz;
#if defined(_WIN32)
        GPlayer::ServerStepTimer timer;
#endif
        auto next = Clock::now();
        std::uint64_t progress = 0;
        std::string error;
        while (!Interrupted && control.Poll()) {
            // Only a project host needs a local service pump. The built-in link owns its session.
            if (ProjectServices && !ProjectServices->Pump(error)) throw Failure{"run", "FRAMEWORK_PUMP_FAILED"};
            if (Transport && !Transport->Receive(control.Phase(), error))
                throw Failure{"run", error == "REPLICATION_LISTENER_FAILED" ? error : "REPLICATION_RECEIVE_FAILED"};
            Runtime->AdvanceFrame(step, 1, step, 0);
            Runtime->CompleteInputFrame();
            if (!Runtime->EndFrame(error)) throw Failure{"run", "END_FRAME_FAILED"};
            ++progress;
            if (!control.Poll()) return false;
            ServerHostStatus status;
            if (Transport) {
                if (!Transport->Send(control.Phase(), status, error)) throw Failure{"run", "REPLICATION_SEND_FAILED"};
            } else {
                Host->Tick(Runtime.get(), Project, control.Phase(), status);
            }
            if (Apply(status, control.Phase())) return true;
            control.Report(progress, Initialized, Players);
            // Do not run unbounded catch-up bursts after a stall.
            next = std::max(next + interval, Clock::now());
#if defined(_WIN32)
            GPlayer::WaitForServerStep(timer, next);
#else
            std::this_thread::sleep_until(next);
#endif
        }
        if (Interrupted) throw Failure{"run", "INTERRUPTED"};
        return false;
    }

    bool Shutdown() {
        bool success = true;
        Transport.reset();
        if (Started) {
            Started = false;
            Host->Stop(Runtime.get(), Project);
            Project = nullptr;
        }
        if (Executing) {
            Executing = false;
            std::string error;
            success = Runtime->EndExecution(error);
        }
        ProjectServices.reset();
        Config.Reset();
        // Scene destruction can still call GameLogic's script Release methods.
        if (Runtime) Runtime->UnregisterLogListener(&Log);
        Runtime.reset();
        if (Library) {
#if defined(_WIN32)
            FreeLibrary(Library);
#else
            ::dlclose(Library);
#endif
            Library = nullptr;
        }
        return success;
    }
};

int Run(std::string_view directIPv4, std::optional<PhysicsBackend> physics) {
    HostingControl control;
    control.Open();
    try {
        const auto root = BinaryDirectory();
        try {
            control.CheckBuild(root / "Game" / "Server.json");
        } catch (const std::exception&) {
            throw Failure{"init", "BUILD_MISMATCH"};
        }
        World world;
        world.Open(root, control, directIPv4, physics);
        const bool drained = world.Simulate(control);
        if (!world.Shutdown()) throw Failure{"drain", "END_EXECUTION_FAILED"};
        if (drained) control.Drained();
        return 0;
    } catch (const Failure& failure) {
        std::cerr << "GameSproutServer: " << failure.Stage << " " << failure.Code << '\n';
        control.Failed(failure.Stage, failure.Code);
        return 1;
    }
}
}

int main(int argc, char** argv) {
    std::string_view directIPv4;
    std::optional<GRuntime::PhysicsBackend> physics;
    bool valid = argc >= 2 && std::string_view(argv[1]) == "--hosted";
#if defined(_WIN32)
    if (!GameSproutFrameTiming::Prefix()) {
        std::cerr << "GameSproutServer expected a single --frame-timing=<absolute file prefix>\n";
        return 1;
    }
#endif
    for (int index = 2; valid && index < argc; ++index) {
        const std::string_view arg(argv[index]);
#if defined(_WIN32)
        if (arg.starts_with("--frame-timing=")) continue;
#endif
        if (GPlayer::IsPhysicsOption(arg)) {
            std::string error;
            if (!GPlayer::ParsePhysicsOption(index, argc, argv, physics, error)) {
                std::cerr << "GameSproutServer: " << error << '\n';
                return 1;
            }
            continue;
        }
        constexpr std::string_view prefix = "--direct-ipv4=";
        if (!directIPv4.empty() || !arg.starts_with(prefix)) {
            valid = false;
            break;
        }
        directIPv4 = arg.substr(prefix.size());
        // The wildcard is a bind address only. Client destinations and the
        // private Hosting control endpoint retain their own validation.
        valid = directIPv4 == "0.0.0.0" || GFramework::Transport::IsGameIPv4(directIPv4);
    }
    if (!valid) {
        std::cerr << "GameSproutServer requires --hosted [--direct-ipv4=A.B.C.D] [--physics-backend Jolt|PhysX]\n";
        return 1;
    }
    std::signal(SIGINT, Interrupt);
    std::signal(SIGTERM, Interrupt);
    try {
        return Run(directIPv4, physics);
    } catch (...) {
        // Do not log launch JSON, credentials, project context or transport bodies.
        std::cerr << "GameSproutServer: launch or control authorization failed\n";
        return 1;
    }
}
