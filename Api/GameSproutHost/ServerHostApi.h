#pragma once

#include "GRuntimeApi.h"
#include <cstdint>
#include <span>
#include <string_view>

// Optional project export in GameLogic, independent of ScriptModuleAPI.
// Export with C linkage and the same C++20 SDK, architecture and CRT as Player.
#if defined(_WIN32)
#define GAMESPROUT_SERVER_HOST_EXPORT __declspec(dllexport)
#else
#define GAMESPROUT_SERVER_HOST_EXPORT __attribute__((visibility("default")))
#endif

namespace GameSproutHost {
inline constexpr std::uint32_t ServerHostABIVersion = 1;
inline constexpr const char* ServerHostEntryName = "GetGameSproutServerHost";

struct ServerHostContextEntry {
    std::string_view Key;
    std::string_view Value; // v1 business string, 1..256 UTF-8 bytes.
};

// UTF-8 views borrowed only for Start. Copy needed values into project state.
// Only validated business context is forwarded. Control endpoints, envelopes
// and credentials stay private to Player.
struct ServerHostLaunch {
    std::string_view InstanceID;
    std::string_view AllocationID;
    std::string_view ProfileID;
    std::string_view BuildID;
    std::string_view LaunchID;
    std::uint64_t Generation = 0;
    std::uint32_t HostProtocol = 0;
    std::string_view ListenHost;
    std::uint16_t Port = 0; // Host byte order, nonzero. Bind exactly this endpoint.
    std::string_view Transport; // "tcp" or "udp"
    std::span<const ServerHostContextEntry> Context; // At most 16 approved keys in v1.
};

// Player supplies a phase on every Tick. Only Serving permits new players,
// and only during this call. Draining is irreversible, even with zero players.
enum class ServerHostPhase : std::uint8_t { Starting, Serving, Draining };
enum class ServerHostState : std::uint8_t { Starting, Ready, Draining, Drained, Failed };

struct ServerHostStatus {
    ServerHostState State = ServerHostState::Failed;
    std::uint32_t Players = 0; // Current connections. Must be zero during Starting and once Drained.
    // On Failed only. UTF-8, valid until the next callback, copy before Stop.
    std::string_view Stage; // "bind", "load", "init", "run" or "drain"
    std::string_view Code; // Stable identifier, 1..96 ASCII letters, digits or _ . -
    std::string_view Message; // Sanitized, at most 512 bytes. No launch data.
};

// All callbacks are serialized on the Runtime owner thread, outside Runtime
// callbacks. Runtime is borrowed for this call only. Never block the host loop,
// throw across the DLL boundary or defer access to host-owned views.
// Start once after BeginExecution, with a null project state. The project owns
// binding, initialization and all allocation/deallocation of the opaque state.
// Start and Starting ticks report Starting or Ready. Ready means bound and
// initialized, never authorization. Keep reporting Ready while awaiting approval.
// Serving ticks require a valid lease and report Ready. Draining ticks reject
// new clients immediately, report Draining until safe to exit, then Drained
// with zero players. Every stage may report Failed. No ticks after terminal
// status. Player passes a fresh status to each call and fails closed on errors.
// Pair every entered Start (even failed or null state) with exactly one Stop
// before EndExecution and library unload, including cancellation or lease loss.
// Stop releases the listener, waits for project workers and frees project state.
struct ServerHostAPI {
    std::uint32_t Version = ServerHostABIVersion;
    void (*Start)(GRuntime::IGRuntime*, const ServerHostLaunch&, void*& state, ServerHostStatus&) noexcept = nullptr;
    void (*Tick)(GRuntime::IGRuntime*, void* state, ServerHostPhase, ServerHostStatus&) noexcept = nullptr;
    void (*Stop)(GRuntime::IGRuntime*, void* state) noexcept = nullptr;
};

// extern "C" GAMESPROUT_SERVER_HOST_EXPORT const ServerHostAPI* GetGameSproutServerHost() noexcept
// The immutable table lives until DLL unload. Check Version before the three callbacks.
using fGetServerHost = const ServerHostAPI* (*)() noexcept;
}
