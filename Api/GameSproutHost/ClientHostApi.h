#pragma once

#include "GRuntimeApi.h"
#include <cstdint>
#include <string_view>

// Optional export from GameLogic. Use the same C++20 SDK, architecture and
// runtime library as Player. Ordinary launches do not require this entry.
#if defined(_WIN32)
#define GAMESPROUT_CLIENT_HOST_EXPORT __declspec(dllexport)
#else
#define GAMESPROUT_CLIENT_HOST_EXPORT __attribute__((visibility("default")))
#endif

namespace GameSproutHost {
// Requested window settings. VSyncCount=1 uses the display cadence, 0 uses
// TargetFrameRate (1..360). BackgroundFrameRate=-1 inherits the foreground
// policy; a positive value (1..360) limits presentation while unfocused.
struct FrameSettings {
    int TargetFrameRate = 60;
    int BackgroundFrameRate = -1;
    bool RunInBackground = true;
    int VSyncCount = 1;
};

// Optional windowed Player service, independent of the multiplayer exports.
// Borrow for the current owner-thread callback only. Find returns null for
// headless runs or other hosts without a window policy. Changes take effect
// between frames. A setter returns false for an invalid value or an explicit
// launcher override. A requested rate is a budget, not a hardware guarantee.
class GRUNTIME_PUBLIC_TYPE Application : public GRuntime::IRuntimeService {
public:
    static constexpr std::string_view ServiceName = "GameSproutHost.Application.1";
    static Application* Find(GRuntime::IGRuntime* runtime) {
        auto* registry = dynamic_cast<GRuntime::IRuntimeServiceRegistry*>(runtime);
        return registry ? dynamic_cast<Application*>(registry->FindRuntimeService(ServiceName)) : nullptr;
    }
    virtual FrameSettings GetSettings() const = 0;
    virtual bool SetRunInBackground(bool enabled) = 0;
    virtual bool SetTargetFrameRate(int fps) = 0;
    virtual bool SetBackgroundFrameRate(int fps) = 0;
    virtual bool SetVSyncCount(int count) = 0;
};

// Optional window service extension. Cross-cast Application::Find(runtime)
// with dynamic_cast<IFramePacingControl*> and borrow only for this callback.
// Missing services and older Players return nullptr. Both methods are for the
// owner thread only and return false on other threads without changing state.
class GRUNTIME_PUBLIC_TYPE IFramePacingControl {
public:
    virtual ~IFramePacingControl() = default;
    // Off by default. The request takes effect at the next frame boundary.
    // A software-capped Player with spare time may wait before rendering
    // for steadier presentation at the cost of some input-to-display latency.
    virtual bool SetFrameSmoothing(bool enabled) = 0;
    // Returns the request even when the current presentation mode prevents it.
    virtual bool GetFrameSmoothing() const = 0;
};

inline constexpr std::uint32_t ClientHostABIVersion = 2;
inline constexpr const char* ClientHostEntryName = "GetGameSproutClientHost";

// Game endpoint and intended instance only. All strings are UTF-8 views
// borrowed during Start only. Copy data needed after it returns.
struct ClientHostLaunch {
    std::string_view Host; // Numeric IPv4. Custom Host callbacks only receive 127.0.0.1.
    std::uint16_t Port = 0; // Assigned game port, host byte order, nonzero.
    std::string_view Transport; // "udp" or "tcp"
    std::string_view InstanceID;
    std::uint32_t ClientIndex = 0; // One-based within this local launch.
};

enum class ClientHostState : std::uint8_t { Connecting, Connected, Failed };

struct ClientHostStatus {
    ClientHostState State = ClientHostState::Failed;
    // On Failed only. Copy before the next callback, including Stop.
    std::string_view Code; // Stable identifier, 1..96 ASCII letters, digits or _ . -
    std::string_view Message; // Sanitized UTF-8, at most 512 bytes.
    // Optional on Connected. Report one fresh, matched game round trip in ms
    // (finite, nonnegative). Leave negative on ticks without a new sample.
    // Player owns the display lifetime. Do not repeat a cached measurement.
    double RoundTripMilliseconds = -1.0;
};

// Player calls Start once after BeginExecution, with null project state, then
// Tick once per host frame while connecting and connected. Use a fresh status
// each time. Connected requires acceptance by the requested game instance.
// Failed is terminal. Pair every entered Start (including failure or null
// state) with exactly one Stop before EndExecution and DLL unload. Stop sends
// the project leave notification, ends workers and frees all project state.
// Callbacks are serialized on the Runtime owner thread, outside Runtime work.
// Runtime is borrowed only for each call. Never block the frame loop, retain
// host-owned views or throw across this boundary.
struct ClientHostAPI {
    std::uint32_t Version = ClientHostABIVersion;
    void (*Start)(GRuntime::IGRuntime*, const ClientHostLaunch&, void*& state, ClientHostStatus&) noexcept = nullptr;
    void (*Tick)(GRuntime::IGRuntime*, void* state, ClientHostStatus&) noexcept = nullptr;
    void (*Stop)(GRuntime::IGRuntime*, void* state) noexcept = nullptr;
};

// extern "C" GAMESPROUT_CLIENT_HOST_EXPORT const ClientHostAPI* GetGameSproutClientHost() noexcept
// Validate the table version and all callbacks before Start. Valid until DLL unload.
using fGetClientHost = const ClientHostAPI* (*)() noexcept;
}
