#include "PlayerInput.h"
#include "PlayerPackage.h"
#include "PhysicsLaunch.h"
#include "FramePacing.h"
#include "../Tools/FrameTiming.h"
#include "PlatformInput/SdlInputDevices.h"
#include "GRuntimeExport.h"
#include "RuntimeRenderApi.h"
#include <RuntimeSubmissionTiming.h>
#include "PackagedGameLogic.h"
#include <SDL3/SDL_platform_defines.h>
#if !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_ANDROID) && !defined(GPLAYER_HARMONYOS)
#define SDL_MAIN_HANDLED
#endif
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <csignal>
#include <exception>
#include <iostream>
#include <optional>
#include <utility>
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
#include "Client/JoinResources.h"
#include "Client/LocalMultiplayer.h"
#include "Client/MultiplayerHud.h"
#if defined(_WIN32)
#include "Platforms/Windows/WindowPower.h"
#include "Client/WindowsArguments.h"
#endif
#endif
#if defined(SDL_PLATFORM_MACOS)
#include "Platforms/macOS/GameLogic.h"
#elif !defined(_WIN32)
#include <dlfcn.h>
#endif

#if defined(SDL_PLATFORM_ANDROID) || defined(GPLAYER_HARMONYOS)
namespace GPlayer {
bool MobilePaths(std::filesystem::path& binary, std::filesystem::path& directory, std::string& error);
}
#endif

namespace {
using GRuntime::IGRuntime;
using GRuntime::InputViewportOrientation;
using GRuntime::IScene;
volatile std::sig_atomic_t Interrupted = 0;
void OnSignal(int) { Interrupted = 1; }

class PlayerLog final : public GRuntime::IRuntimeLogListener {
public:
    void OnRuntimeLog(const GRuntime::RuntimeLogRecord& record) override {
        constexpr const char* levels[]{"Debug", "Trace", "Warning", "Error"};
        const auto level = static_cast<unsigned>(record.Level);
        std::cerr << (level < 4 ? levels[level] : "Log") << ' ';
        if (!record.File.empty()) std::cerr << record.File << ':' << record.Line << ' ';
        std::cerr << record.Message << '\n';
    }
};

// Owns host objects in shutdown order. Runtime may invoke script Release while
// destroying the live scene, so GameLogic stays mapped until Runtime is gone.
struct PlayerSession {
    PlayerLog Log;
    GPlayer::Package Package;
    IGRuntime* Runtime = nullptr;
    GRuntime::IRuntimeViewport* Viewport = nullptr;
    GPlayer::FramePolicy Pacing;
    GRuntime::IRuntimeServiceRegistry* Services = nullptr;
    SDL_Window* Window = nullptr;
    GPlayer::PlayerInput WindowInput;
    GameSproutPlatform::SdlInputDevices InputDevices;
    GRuntime::RuntimeInputViewportMetrics InputViewport;
    float RefreshHz = 0;
    std::uint64_t InputViewportSceneID = 0;
    void* GameLogic = nullptr;
    std::string RenderDiagnostic;
    bool Executing = false;
    bool Closed = false;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    std::optional<GPlayer::JoinResources> Resources;
    GPlayer::LocalMultiplayer Multiplayer;
    std::optional<GPlayer::MultiplayerHud> Hud;
    float HudScale = 1.f;

    GRuntime::RuntimeInputViewportMetrics HudMetrics() const {
        // Desktop scaling affects the overlay, not SDL's logical coordinates.
        auto metrics = InputViewport;
        metrics.PixelRatio = std::max(metrics.PixelRatio, HudScale);
        return metrics;
    }
#endif

    ~PlayerSession() { Shutdown(); }

    bool Shutdown() noexcept {
        if (std::exchange(Closed, true)) return true;
        bool success = true;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        Hud.reset();
        Multiplayer.Stop(Runtime);
#endif
        if (Runtime && Executing) {
            // Keep releasing the Runtime and its script library on failure,
            // including when unwinding an earlier error from the game loop.
            try {
                std::string error;
                success = Runtime->EndExecution(error);
                if (!success) std::cerr << "Cannot stop gameplay: " << error << '\n';
            } catch (const std::exception& failure) {
                success = false;
                std::cerr << "Cannot stop gameplay: " << failure.what() << '\n';
            } catch (...) {
                success = false;
                std::cerr << "Cannot stop gameplay: unknown exception\n";
            }
        }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        Resources.reset();
#endif
        if (Services) Services->UnregisterRuntimeService(Pacing.ServiceName, &Pacing);
        if (Runtime && Window) {
            Runtime->SetInputOutputHandler(GRuntime::InputOutputTarget::Window, nullptr, nullptr);
            Runtime->SetInputOutputHandler(GRuntime::InputOutputTarget::Device, nullptr, nullptr);
        }
        InputDevices.Shutdown();
        delete Viewport;
        if (Runtime) Runtime->UnregisterLogListener(&Log);
        delete Runtime;
#if defined(_WIN32)
        if (GameLogic) ::FreeLibrary(reinterpret_cast<HMODULE>(GameLogic));
#else
        if (GameLogic) ::dlclose(GameLogic);
#endif
        WindowInput.SetWindow(nullptr);
        if (Window) SDL_DestroyWindow(Window);
        SDL_Quit();
        return success;
    }

    bool Begin(IScene& scene, bool input, std::string& error) {
        scene.SetSimulationEnabled(true);
        if (!Runtime->BeginExecution(error)) return false;
        Executing = true;
        Runtime->SetInputEnabled(input);
        return true;
    }

    bool OpenGameLogic(const std::filesystem::path& directory, std::string& error) {
        if (!Package.HasGameLogic()) return true;
#if defined(_WIN32)
        const auto path = directory / "GameLogic.dll";
        const auto library = ::LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        GameLogic = reinterpret_cast<void*>(library);
        if (!library) { error = "Cannot load packaged GameLogic"; return false; }
#else
#if defined(SDL_PLATFORM_IOS)
        const auto path = directory / "Frameworks/GameLogic.framework/GameLogic";
#elif defined(SDL_PLATFORM_MACOS)
        const auto path = directory / "libGameLogic.dylib";
#else
        const auto path = directory / "libGameLogic.so";
#endif
#if defined(SDL_PLATFORM_MACOS)
        GameLogic = GPlayer::OpenMacGameLogic(path.c_str());
#else
        GameLogic = ::dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
#endif
        if (!GameLogic) {
            const char* detail = ::dlerror();
            error = "Cannot load packaged GameLogic";
            if (detail) error += std::string(": ") + detail;
            return false;
        }
#endif
        return true;
    }
};

struct LaunchOptions {
    bool Headless = false;
    std::optional<GRuntime::PhysicsBackend> Physics;
    unsigned Frames = 0;
    GPlayer::FramePolicy Pacing;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    GPlayer::LocalClientOptions Client;
#endif
};

bool ParseLaunchOptions(int argc, char** argv, LaunchOptions& options, std::string& error) {
#if defined(_WIN32)
    if (!GameSproutFrameTiming::Prefix()) {
        error = "Expected a single --frame-timing=<absolute file prefix>";
        return false;
    }
#endif
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
#if defined(_WIN32)
        if (argument.starts_with("--frame-timing=")) continue;
#endif
        if (GPlayer::IsPhysicsOption(argument)) {
            if (!GPlayer::ParsePhysicsOption(index, argc, argv, options.Physics, error)) return false;
        } else if (argument == "--headless" && !options.Headless) options.Headless = true;
        else if (argument.starts_with("--frames=") && !options.Frames) {
            const auto number = argument.substr(9);
            const auto result = std::from_chars(number.data(), number.data() + number.size(), options.Frames);
            if (result.ec != std::errc{} || result.ptr != number.data() + number.size() || !options.Frames) {
                error = "Expected a positive frame count in --frames";
                return false;
            }
        } else {
            const auto equal = argument.find('=');
            const auto value = equal != std::string_view::npos ? argument.substr(equal + 1) :
                (index + 1 < argc ? std::string_view(argv[index + 1]) : std::string_view{});
            if (options.Pacing.Parse(argument.substr(0, equal), value, error)) {
                if (equal == std::string_view::npos) ++index;
                continue;
            }
            if (!error.empty()) return false;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
            if (!options.Client.Parse(argument, error)) return false;
#else
            error = "Unknown Player argument: " + std::string(argument);
            return false;
#endif
        }
    }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    return options.Client.Validate(options.Headless, error);
#else
    return true;
#endif
}

InputViewportOrientation GetInputOrientation(SDL_DisplayID display) {
    if (!display) return InputViewportOrientation::Unknown;
    switch (SDL_GetCurrentDisplayOrientation(display)) {
    case SDL_ORIENTATION_LANDSCAPE: return InputViewportOrientation::Landscape;
    case SDL_ORIENTATION_LANDSCAPE_FLIPPED: return InputViewportOrientation::LandscapeFlipped;
    case SDL_ORIENTATION_PORTRAIT: return InputViewportOrientation::Portrait;
    case SDL_ORIENTATION_PORTRAIT_FLIPPED: return InputViewportOrientation::PortraitFlipped;
    default: return InputViewportOrientation::Unknown;
    }
}

bool IsViewportChange(const SDL_Event& event, SDL_Window* window) {
    switch (event.type) {
    case SDL_EVENT_WINDOW_RESIZED:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_METAL_VIEW_RESIZED:
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
    case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
    case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
    case SDL_EVENT_WINDOW_SHOWN:
    case SDL_EVENT_WINDOW_RESTORED:
        return event.window.windowID == SDL_GetWindowID(window);
    case SDL_EVENT_DISPLAY_ORIENTATION:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
    case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
        return event.display.displayID == SDL_GetDisplayForWindow(window);
    case SDL_EVENT_DID_ENTER_FOREGROUND:
        return true;
    default:
        return false;
    }
}

void PublishInputViewport(PlayerSession& player, IScene* scene) {
    player.InputViewportSceneID = scene ? scene->GetInstanceID() : 0;
    player.Runtime->SetInputViewportMetrics(scene, player.InputViewport);
}

void RefreshInputViewport(PlayerSession& player, IScene* scene) {
    const auto display = SDL_GetDisplayForWindow(player.Window);
    const auto* mode = display ? SDL_GetCurrentDisplayMode(display) : nullptr;
    player.RefreshHz = mode ? mode->refresh_rate : 0.f;
    int logicalWidth = 0, logicalHeight = 0, pixelWidth = 0, pixelHeight = 0;
    if (SDL_GetWindowSize(player.Window, &logicalWidth, &logicalHeight) && logicalWidth > 0 && logicalHeight > 0 &&
        SDL_GetWindowSizeInPixels(player.Window, &pixelWidth, &pixelHeight) && pixelWidth > 0 && pixelHeight > 0) {
        auto& metrics = player.InputViewport;
        metrics.ContentRect.Size = {float(logicalWidth), float(logicalHeight)};
        metrics.RenderSize = {float(pixelWidth), float(pixelHeight)};
        metrics.PixelRatio = float(pixelWidth) / float(logicalWidth);
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (player.Hud) player.HudScale = SDL_GetWindowDisplayScale(player.Window);
#endif
        metrics.Orientation = GetInputOrientation(display);
        metrics.SafeArea = {};
#if !defined(GPLAYER_HARMONYOS)
        SDL_Rect bounds{0, 0, logicalWidth, logicalHeight}, safeArea{}, intersection{};
        if (SDL_GetWindowSafeArea(player.Window, &safeArea) && SDL_GetRectIntersection(&bounds, &safeArea, &intersection))
            metrics.SafeArea = {{float(intersection.x), float(intersection.y)}, {float(intersection.w), float(intersection.h)}};
#endif
        // SDL supplies pixel density separately. It does not report physical display DPI.
    }
    PublishInputViewport(player, scene);
}

IScene* FindActiveScene(const PlayerSession& player, std::uint64_t startupSceneID) {
    auto* startupRoot = player.Runtime->QueryGameObject(startupSceneID);
    return startupRoot ? startupRoot->GetScene() : player.Runtime->GetScene(0);
}

void BindInputScene(PlayerSession& player, IScene* scene) {
    if (player.InputViewportSceneID != (scene ? scene->GetInstanceID() : 0)) PublishInputViewport(player, scene);
}

std::optional<GPlayer::FrameSchedule::Time> PrepareRenderTiming(GPlayer::FrameSmoother& smoothing,
    GPlayer::FrameSchedule::Time start, const GPlayer::FrameSchedule& schedule,
    bool supportsSubmissionTiming, bool focused) {
    using namespace std::chrono;
    const auto now = steady_clock::now();
    const auto decision = smoothing.BeforeRender(start, now, schedule, supportsSubmissionTiming, focused);
    if (decision.MissedWake.count() > 0) {
        GAMESPROUT_CSV_FRAME_COUNT(Player, "player/smoothing_missed_wake_ns", decision.MissedWake.count());
    }
    if (decision.EarliestSubmit) {
        GAMESPROUT_CSV_FRAME_COUNT(Player, "player/scheduled_submit", 1);
        return decision.EarliestSubmit;
    }
    if (decision.Wait.count() <= 0) return {};
    const auto request = decision.RequestAfter(duration_cast<nanoseconds>(steady_clock::now() - now));
    if (request.count() <= 0) return {};
    {
        GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/smoothing_wait");
        SDL_DelayNS(static_cast<Uint64>(request.count()));
    }
    GAMESPROUT_CSV_FRAME_COUNT(Player, "player/smoothing_request_ns", request.count());
    return {};
}

bool RenderFrame(PlayerSession& player, GRuntime::IScene* scene, bool skipBusy, bool& presented, std::string& error,
    GRuntime::IRuntimeSubmissionTiming* timing, std::optional<GPlayer::FrameSchedule::Time> earliestSubmit) {
    GRuntime::RenderView view;
    view.Scene = scene;
    view.DrawGrid = false;
    view.DrawScene = false;
    view.DrawUI = scene != nullptr;
    // Admission has no scene to display. A busy presentation queue must
    // never hold up transport acknowledgements or the next assembly slice.
    view.WaitForSurface = scene != nullptr && !skipBusy;
    view.EnableTexturePrefetch = true;
    if (auto* camera = scene ? scene->GetMainCamera() : nullptr; camera && camera->GetGameObject()->IsActiveInHierarchy() &&
        camera->GetPresentationViewMatrix(view.Camera.View)) {
        view.DrawScene = true;
        view.Camera.Projection = camera->GetSettings();
        view.Camera.Position = camera->GetGameObject()->GetTransform()->GetPresentationWorldMatrix().Translation();
    }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    if (player.Hud)
        view.UIScreenDebugDraw = player.Hud->Draw(player.HudMetrics(), player.Multiplayer.RoundTripMilliseconds());
#endif
    // Never retry a failed scheduled render as a second draw.
    const bool success = timing && earliestSubmit ? timing->RenderScheduled(view, *earliestSubmit)
                                                 : player.Viewport->Render(view);
    if (!success) {
        error = player.Viewport->GetLastError();
        return false;
    }
    const auto& diagnostic = player.Viewport->GetLastError();
    if (diagnostic != player.RenderDiagnostic) {
        player.RenderDiagnostic = diagnostic;
        if (!diagnostic.empty()) std::cerr << "Player rendering: " << diagnostic << '\n';
    }
    const auto& stats = player.Viewport->GetStatistics();
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    if (player.Hud) {
        if (stats.Width && stats.Height) player.Hud->Presented(std::chrono::steady_clock::now());
        // A skipped opportunity extends the interval between real presents.
        // Losing visibility resets the window in the main loop instead.
        else if (!skipBusy) player.Hud->Reset();
    }
#endif
    if (stats.Width && stats.Height) {
        if (!presented) std::cout << "Presented first frame: " << stats.Width << 'x' << stats.Height
            << " (" << stats.DrawCalls << " draws)" << std::endl;
        presented = true;
        const GRuntime::Vector2 renderedSize{float(stats.Width), float(stats.Height)};
        if (player.InputViewport.RenderSize.X != renderedSize.X || player.InputViewport.RenderSize.Y != renderedSize.Y) {
            player.InputViewport.RenderSize = renderedSize;
            PublishInputViewport(player, scene);
        }
    }
    return true;
}

bool RunPlayer(PlayerSession& player, const LaunchOptions& options, std::string& error) {
    std::filesystem::path binary, directory;
#if defined(SDL_PLATFORM_ANDROID) || defined(GPLAYER_HARMONYOS)
    if (!GPlayer::MobilePaths(binary, directory, error)) return false;
#else
    const char* base = SDL_GetBasePath();
    if (!base) { error = SDL_GetError(); return false; }
#if defined(SDL_PLATFORM_MACOS)
    auto resources = std::filesystem::path(base).lexically_normal();
    if (resources.filename().empty()) resources = resources.parent_path();
    binary = resources.parent_path() / "MacOS";
    directory = resources / "Game";
#elif defined(_WIN32)
    const std::string_view utf8Base(base);
    binary = std::filesystem::path(std::u8string(utf8Base.begin(), utf8Base.end()));
    directory = binary / "Game";
#else
    binary = std::filesystem::path(base);
    directory = binary / "Game";
#endif
#endif
    if (!player.Package.Open(directory, error)) return false;
    const bool headless = options.Headless || player.Package.Headless();
    if (!SDL_Init(headless ? SDL_INIT_EVENTS : SDL_INIT_VIDEO)) { error = SDL_GetError(); return false; }

#if defined(GPLAYER_STATIC_RUNTIME)
    player.Runtime = CreateGRuntime();
#elif defined(_WIN32)
    const auto utf8Binary = binary.u8string();
    player.Runtime = Export(std::string(utf8Binary.begin(), utf8Binary.end()));
#else
    player.Runtime = Export(binary.string());
#endif
    if (!player.Runtime) { error = "Cannot load packaged GRuntime"; return false; }
    player.Runtime->RegisterLogListener(&player.Log);
    // Window creation is independent of the gameplay role. The host selects
    // it before registering any modules or loading the first scene.
    auto domain = GRuntime::ScriptExecutionDomain::Standalone;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    if (options.Client.Enabled) domain = GRuntime::ScriptExecutionDomain::Client;
#endif
    if (!player.Runtime->SetScriptExecutionDomain(domain, error)) return false;
    player.Runtime->SetResourceProvider(&player.Package);
    GRuntime::RuntimeProjectSettings settings;
    if (!player.Package.ReadProjectSettings(settings, error, options.Physics)) return false;
    // Replication applies the settings only after admission preparation.
    // Use the validated package value before transferring their ownership.
    const auto simulationHz = settings.SimulationHz;
    bool awaitingAdmission = false;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    const auto backend = settings.PhysicsBackend;
    // Resolve the driver before applying any settings. SetProjectSettings
    // probes physics, even if no simulation step follows.
    if (options.Client.Enabled) {
        if (!player.OpenGameLogic(binary, error) ||
            !player.Multiplayer.Resolve(player.GameLogic, options.Client.Launch, error)) return false;
        awaitingAdmission = player.Multiplayer.UsesReplication();
    }
    if (awaitingAdmission) {
        player.Resources.emplace(player.Package, *player.Runtime, std::move(settings));
    } else
#endif
    {
        if (!GPlayer::Package::ApplyProjectSettings(*player.Runtime, settings, error)) return false;
        if (!player.GameLogic && !player.OpenGameLogic(binary, error)) return false;
    }
    if (player.GameLogic && !GPlayer::RegisterPackagedGameLogic(*player.Runtime, player.GameLogic, error)) return false;

    GRuntime::IScene* scene = nullptr;
    if (awaitingAdmission) {
        // Only the manifest identity participates in the handshake. The
        // authoritative scene tree may differ from any locally authored tree.
        scene = player.Runtime->CreateScene("Multiplayer");
        if (!scene) { error = "Cannot create the empty replication scene"; return false; }
        scene->SetSimulationEnabled(false);
    } else if (!player.Package.LoadFirstScene(*player.Runtime, scene, error)) return false;
    const auto startupSceneID = scene->GetInstanceID();
    const auto startupSceneName = scene->GetName();
    if (!headless) {
        auto title = startupSceneName;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (options.Client.Enabled) {
            title += " - Client " + std::to_string(options.Client.Launch.ClientIndex);
            SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
            player.Hud.emplace();
            // Display the editor's target label independently of the route.
            player.Hud->SetServerName(options.Client.ServerName);
        }
#endif
        player.Window = SDL_CreateWindow(title.c_str(), 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!player.Window) { error = SDL_GetError(); return false; }
        // Rendering and input share the Player's SDL window identity. Wrapping its
        // NSView on macOS creates a second SDL window that can take keyboard focus.
        const GRuntime::NativeWindow nativeWindow{
            GRuntime::NativeWindowSystem::SDL, reinterpret_cast<std::uintptr_t>(player.Window)};
        player.Viewport = player.Runtime->CreateViewport(nativeWindow, &player.Package, error);
        if (!player.Viewport) return false;
        player.Pacing = options.Pacing;
        player.Services = dynamic_cast<GRuntime::IRuntimeServiceRegistry*>(player.Runtime);
        if (!player.Services || !player.Services->RegisterRuntimeService(player.Pacing.ServiceName, &player.Pacing)) {
            error = "Cannot register the windowed Player application service";
            return false;
        }
        player.WindowInput.SetWindow(player.Window);
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (options.Client.Enabled)
            player.WindowInput.EnableMultiplayerEscape([&player] { player.Multiplayer.CancelInput(); });
#endif
        player.InputDevices.Initialize();
        player.Runtime->SetInputOutputHandler(GRuntime::InputOutputTarget::Window, &GPlayer::PlayerInput::Output,
            &player.WindowInput);
        player.Runtime->SetInputOutputHandler(GRuntime::InputOutputTarget::Device, &GameSproutPlatform::SdlInputDevices::Output,
            &player.InputDevices);
        RefreshInputViewport(player, scene);
    }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    if (options.Client.Enabled && !player.Multiplayer.Prepare(*player.Runtime, *scene,
        player.Package.FirstSceneReference(), options.Client.Launch, backend, simulationHz, options.Client.Login,
        player.Resources ? &*player.Resources : nullptr, error)) return false;
#endif
    bool inputEnabled = !headless && !awaitingAdmission;
    if (!awaitingAdmission && !player.Begin(*scene, inputEnabled, error)) return false;
    if (inputEnabled) {
        player.WindowInput.OnVisibilityChanged(*player.Runtime, !player.WindowInput.WindowHidden());
        player.InputDevices.BeginFrame(*player.Runtime);
    }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    if (options.Client.Enabled) {
        if (player.Hud) player.Multiplayer.EnableLatencyMeasurement(true);
        if (!player.Multiplayer.Start(*player.Runtime, options.Client.Launch, error)) return false;
        if (awaitingAdmission && player.Hud)
            player.Hud->Wait.Update(std::chrono::steady_clock::now(), player.Multiplayer.JoinProgress());
    } else
#endif
        std::cout << "Opened startup scene: " << startupSceneName << (headless ? " (headless)" : "") << std::endl;

    using Clock = std::chrono::steady_clock;
    GPlayer::FixedStepAccumulator simulation(simulationHz);
    bool presented = false;
    bool backgrounded = false;
    bool windowVisible = player.Window != nullptr;
    GPlayer::FrameSchedule schedule(simulationHz);
    GPlayer::FrameSmoother history;
    auto* control = dynamic_cast<GRuntime::IPresentationControl*>(player.Viewport);
    auto* const submissionTiming = dynamic_cast<GRuntime::IRuntimeSubmissionTiming*>(player.Viewport);
    auto presentation = GRuntime::PresentationMode::Unavailable;
    int requestedVSync = -1;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
    bool measuring = player.Hud.has_value();
#if defined(_WIN32)
    GPlayer::ProcessPower power;
    GPlayer::WindowPowerGuard powerGuard(power);
    const auto setWindowPerformance = [&](bool requested) {
        const auto change = powerGuard.Update(requested);
        if (change == GPlayer::WindowPowerChange::None) return;
        GAMESPROUT_FRAME_COUNT(Player, "player/high_qos", static_cast<unsigned>(change));
        if (change == GPlayer::WindowPowerChange::Failed)
            std::cerr << "Player: could not update process execution-speed policy\n";
    };
#endif
#endif
    auto previous = Clock::now();
    unsigned frame = 0;
    while (!Interrupted && (!options.Frames || frame < options.Frames)) {
        GAMESPROUT_FRAME_SCOPE(Player, "player/frame");
        const auto start = Clock::now();
        auto* smoothing = player.Pacing.BeginSmoothingFrame(history);
        if (player.Window) BindInputScene(player, FindActiveScene(player, startupSceneID));
        SDL_Event event;
        bool close = false;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (options.Client.Enabled && !player.Multiplayer.PollStop(close, error)) return false;
        if (close) break;
#endif
        while (SDL_PollEvent(&event)) {
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
            if (awaitingAdmission && player.Hud) {
                const auto id = SDL_GetWindowID(player.Window);
                const auto action = player.Hud->Wait.HandleEvent(event, id, player.HudMetrics(), Clock::now());
                if (action == GPlayer::JoinWait::Action::Exit || event.type == SDL_EVENT_QUIT ||
                    (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && event.window.windowID == id)) {
                    // Report this client's choice before session teardown closes the link.
                    const auto& launch = options.Client.Launch;
                    const auto line = "GS_CLIENT_JOIN_EXIT " + std::to_string(launch.ClientIndex) +
                        " " + std::string(launch.InstanceID);
                    if (!(std::cout << line << std::endl)) {
                        error = "Cannot notify multiplayer launcher of join exit";
                        return false;
                    }
                    return true;
                }
            }
#endif
            if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_TERMINATING ||
                event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) close = true;
            if (event.type == SDL_EVENT_WILL_ENTER_BACKGROUND || event.type == SDL_EVENT_DID_ENTER_BACKGROUND) {
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
                if (!backgrounded) player.Multiplayer.CancelInput();
#endif
                backgrounded = true;
            }
            if (event.type == SDL_EVENT_DID_ENTER_FOREGROUND) backgrounded = false;
            if (player.Window) {
                // Lost and regained focus can both arrive in this event batch.
                if (smoothing && event.type == SDL_EVENT_WINDOW_FOCUS_LOST &&
                    event.window.windowID == SDL_GetWindowID(player.Window))
                    smoothing->InvalidateSubmission();
                if (IsViewportChange(event, player.Window)) {
                    if (smoothing) smoothing->Reset();
                    RefreshInputViewport(player, FindActiveScene(player, startupSceneID));
                }
                // Device discovery continues while gameplay input is disabled.
                if (!player.InputDevices.HandleEvent(*player.Runtime, event) && inputEnabled)
                    player.WindowInput.HandleEvent(*player.Runtime, event);
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
                // A suspended application or paused script cannot release its own input.
                if ((event.type == SDL_EVENT_WINDOW_FOCUS_LOST || event.type == SDL_EVENT_WINDOW_MINIMIZED ||
                    event.type == SDL_EVENT_WINDOW_HIDDEN) && event.window.windowID == SDL_GetWindowID(player.Window))
                    player.Multiplayer.CancelInput();
#endif
                if (inputEnabled && (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED || event.type == SDL_EVENT_DID_ENTER_FOREGROUND))
                    player.InputDevices.BeginFrame(*player.Runtime);
            }
        }
        if (close) break;
        const bool hidden = player.Window && player.WindowInput.WindowHidden();
        const bool visible = player.Window && !hidden && !backgrounded;
        if (player.Window && (visible != windowVisible || (!visible && player.Runtime->GetInputState().Focused))) {
            windowVisible = visible;
            player.WindowInput.OnVisibilityChanged(*player.Runtime, visible);
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
            if (!visible) player.Multiplayer.CancelInput();
#endif
        }
        const bool focused = visible && (inputEnabled ? player.WindowInput.WindowFocused(*player.Runtime) :
            (SDL_GetWindowFlags(player.Window) & SDL_WINDOW_INPUT_FOCUS) != 0);
        auto plan = player.Window ? player.Pacing.Decide(focused, hidden, backgrounded, player.RefreshHz) :
            GPlayer::FramePlan{!backgrounded, false, GPlayer::PumpHz};
        // A visible join overlay can still accept clicks if background gameplay
        // is paused. Nonblocking presentation needs its own frame cap.
        if (awaitingAdmission && visible) {
            plan.Visible = true;
            if (!plan.Fps) plan.Fps = GPlayer::PumpHz;
        }
#if defined(_WIN32) && defined(GPLAYER_LOCAL_MULTIPLAYER)
        setWindowPerformance(player.Pacing.RequestWindowPerformance(options.Client.Enabled, plan));
#endif
        const int vsync = player.Pacing.GetSettings().VSyncCount;
        if (plan.Visible && requestedVSync != vsync) {
            std::string diagnostic;
            presentation = GPlayer::ChoosePresentation(control, vsync != 0, diagnostic);
            if (presentation == GRuntime::PresentationMode::Unavailable) {
                error = diagnostic.empty() ? "Window presentation is unavailable" : diagnostic;
                return false;
            }
            if (!diagnostic.empty()) std::cerr << "Player presentation: " << diagnostic << '\n';
            if (!vsync && presentation == GRuntime::PresentationMode::VSync)
                std::cerr << "Player presentation: only VSync is available\n";
            requestedVSync = vsync;
        }
        const bool render = schedule.Begin(start, plan.Fps) && plan.Visible;
        GAMESPROUT_FRAME_COUNT(Player, "player/focus", focused);
        GAMESPROUT_FRAME_COUNT(Player, "player/target_fps", plan.Fps);
        GAMESPROUT_FRAME_COUNT(Player, "player/present_mode", static_cast<unsigned>(presentation));
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (player.Hud && measuring != plan.Visible) {
            measuring = plan.Visible;
            player.Hud->Reset();
            player.Multiplayer.EnableLatencyMeasurement(measuring);
        }
        // Apply incoming state before the scripts that sample it, outside
        // Runtime traversal. Background clients still process the game link.
        if (player.Multiplayer.UsesReplication()) {
            if (!player.Multiplayer.Receive(error)) return false;
            if (player.Multiplayer.Replaced()) return true;
            if (player.Multiplayer.CheckingReplacement()) {
                // No more gameplay on the retired session. Continue servicing
                // window and launcher input while the owner polls the status.
                if (smoothing) smoothing->Reset();
                SDL_Delay(1);
                continue;
            }
            if (player.Multiplayer.NeedsExecution()) {
                auto* assembled = FindActiveScene(player, startupSceneID);
                if (!awaitingAdmission || player.Executing || !assembled || assembled->GetInstanceID() != startupSceneID) {
                    error = "Invalid replication scene at execution start";
                    return false;
                }
                if (!player.Begin(*assembled, false, error) || !player.Multiplayer.ExecutionStarted(error)) return false;
            }
            if (awaitingAdmission && player.Multiplayer.Connected()) {
                awaitingAdmission = false;
                if (player.Hud) player.Hud->Wait.Finish();
                previous = Clock::now();
            } else if (awaitingAdmission && player.Hud) {
                auto& wait = player.Hud->Wait;
                const bool wasVisible = wait.Visible();
                wait.Update(Clock::now(), player.Multiplayer.JoinProgress());
                if (!wasVisible && wait.Visible()) {
                    SDL_SetWindowRelativeMouseMode(player.Window, false);
                    SDL_SetWindowMouseGrab(player.Window, false);
                    SDL_ShowCursor();
                }
            }
            const bool allow = player.Window && player.Multiplayer.Connected() && player.Multiplayer.HasControl();
            if (allow != inputEnabled) {
                inputEnabled = allow;
                if (!allow) player.Multiplayer.CancelInput();
                player.Runtime->SetInputEnabled(allow);
                player.WindowInput.OnVisibilityChanged(*player.Runtime, allow && visible);
                player.InputDevices.BeginFrame(*player.Runtime);
            }
        }
#endif
        // Pump the link and present the HUD during admission. Do not simulate
        // or expose partial trees, or replay the time spent waiting at join.
        const bool advance = plan.Advance && !awaitingAdmission;
        double predictionRate = 1.0;
        // Keep the real update sample for the tail. Paused, reversed and
        // clamped intervals have no usable phase for the next wake-up.
        float phaseInterpolation = -1.f;
        if (!advance) {
            simulation.Reset();
            previous = Clock::now();
        } else {
            GAMESPROUT_FRAME_SCOPE(Player, "player/update");
            if (inputEnabled) player.InputDevices.BeginFrame(*player.Runtime);
            const auto now = Clock::now();
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
            predictionRate = player.Multiplayer.ClientPredictionRate();
#endif
            const auto update = simulation.Advance(std::chrono::duration<double>(now - previous).count(), predictionRate);
            GAMESPROUT_CSV_FRAME_COUNT(Player, "player/fixed_steps", update.Steps);
            if (smoothing && now >= previous && update.Elapsed < .1f) phaseInterpolation = update.Interpolation;
            previous = now;
            player.Runtime->AdvanceFrame(update.Elapsed, update.Steps,
                static_cast<float>(simulation.StepSeconds), update.Interpolation);
            player.Runtime->CompleteInputFrame();
        }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        // Drain the frozen commands now, before rendering or swapchain waits.
        if (player.Multiplayer.UsesReplication() && !player.Multiplayer.Send(error)) {
            std::string cleanupError;
            if (advance) player.Runtime->EndFrame(cleanupError);
            return false;
        }
#endif
        bool skipBusy = false;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        skipBusy = plan.SkipBusySurface(player.Multiplayer.UsesReplication() &&
            player.Multiplayer.Connected(), presentation);
#endif
        Clock::time_point drawStart;
        std::optional<Clock::time_point> earliestSubmit;
        if (smoothing) {
            bool admitted = !awaitingAdmission;
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
            // Custom hosts can already be simulating during admission.
            admitted = admitted && !player.Multiplayer.AdmissionPending();
#endif
            const auto mode = render && control ? control->GetPresentationMode() : GRuntime::PresentationMode::Unavailable;
            if (smoothing->Configure(plan, render, admitted, vsync != 0, mode)) {
                earliestSubmit = PrepareRenderTiming(*smoothing, start, schedule, submissionTiming != nullptr, focused);
                drawStart = Clock::now();
            } else smoothing = nullptr;
        }
        if (render) {
            GAMESPROUT_FRAME_SCOPE(Player, "player/render");
            auto* activeScene = awaitingAdmission ? nullptr : FindActiveScene(player, startupSceneID);
            if (!awaitingAdmission) BindInputScene(player, activeScene);
            if (!RenderFrame(player, activeScene, skipBusy, presented, error, submissionTiming, earliestSubmit)) return false;
        }
        const auto width = render ? player.Viewport->GetStatistics().Width : 0;
        const auto height = render ? player.Viewport->GetStatistics().Height : 0;
        GAMESPROUT_FRAME_COUNT(Player, "player/width", width);
        GAMESPROUT_FRAME_COUNT(Player, "player/height", height);
        if (advance) {
            GAMESPROUT_CSV_FRAME_SCOPE(Player, "player/end_frame");
            if (!player.Runtime->EndFrame(error)) return false;
        }
#if defined(GPLAYER_LOCAL_MULTIPLAYER)
        if (options.Client.Enabled && !player.Multiplayer.UsesReplication() &&
            !player.Multiplayer.TickProject(*player.Runtime, error)) return false;
#endif
        if (advance) ++frame;
        // A zero-sized swapchain did not wait for VSync. Keep pumping without spinning.
        if (render && (!width || !height)) {
            if (skipBusy) {
                GAMESPROUT_CSV_FRAME_COUNT(Player, "player/surface_miss", 1);
            } else schedule.Begin(start, GPlayer::PumpHz);
        }
        if (smoothing) {
            const auto end = Clock::now();
            const auto overrun = smoothing->Finish(drawStart, end, width, height);
            if (overrun.count() > 0) {
                GAMESPROUT_CSV_FRAME_COUNT(Player, "player/smoothing_overrun_ns", overrun.count());
            }
            const auto shift = smoothing->AdvanceWake(schedule, previous, phaseInterpolation, predictionRate, end);
            if (shift.count() > 0) {
                GAMESPROUT_CSV_FRAME_COUNT(Player, "player/smoothing_advance_ns", shift.count());
            }
        }
        const auto remaining = schedule.Remaining(Clock::now());
        if (remaining.count() > 0) {
            GAMESPROUT_FRAME_SCOPE(Player, "player/wait");
            SDL_DelayNS(static_cast<Uint64>(remaining.count()));
        }
    }
#if defined(_WIN32) && defined(GPLAYER_LOCAL_MULTIPLAYER)
    setWindowPerformance(false);
#endif
    if (options.Frames && player.Viewport && !presented) {
        error = "No frame was presented within the requested frame count";
        return false;
    }
    return true;
}
}

#if defined(_WIN32) && defined(GPLAYER_LOCAL_MULTIPLAYER)
int wmain(int argc, wchar_t** wide) {
#else
int main(int argc, char** argv) {
#endif
#if defined(SDL_MAIN_HANDLED)
    SDL_SetMainReady();
#endif
    std::signal(SIGINT, OnSignal);
    std::signal(SIGTERM, OnSignal);
    try {
#if defined(_WIN32) && defined(GPLAYER_LOCAL_MULTIPLAYER)
        GPlayer::WindowsArguments arguments;
        char** argv = arguments.Read(argc, wide);
        if (!argv) {
            std::cerr << "GameSprout Player: invalid Unicode launch argument\n";
            return 1;
        }
#endif
        std::string error;
        LaunchOptions options;
        if (ParseLaunchOptions(argc, argv, options, error)) {
            PlayerSession player;
            if (RunPlayer(player, options, error)) return player.Shutdown() ? 0 : 1;
        }
        std::cerr << "GameSprout Player: " << error << '\n';
    } catch (const std::exception& failure) {
        std::cerr << "GameSprout Player: " << failure.what() << '\n';
    }
    return 1;
}
