#pragma once
#include <GameSproutHost/ClientHostApi.h>
#include <GameSproutHost/ServerHostApi.h>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace GPlayer {

// Both executables make the same choice. A DLL that supplies project entry
// points retains control of its transport. Never combine two host protocols.
enum class MultiplayerDriver { Project, Framework, Invalid, VersionMismatch };
MultiplayerDriver ResolveMultiplayerDriver(void* gameLogic);

// Check client destinations and server bind addresses before loading game code.
bool IsGameIPv4(std::string_view address);

class LocalReplicationServer final {
public:
    LocalReplicationServer();
    ~LocalReplicationServer();
    GameSproutHost::ServerHostStatus Start(GRuntime::IGRuntime&, GRuntime::IScene&,
        const GRuntime::ResourceReference&, const GameSproutHost::ServerHostLaunch&,
        std::string_view directIPv4);
    // Receive at a callback-free boundary before simulation. Capture the
    // resulting world once, after EndFrame, including the startup baseline.
    bool Receive(GameSproutHost::ServerHostPhase, std::string& error);
    bool Send(GameSproutHost::ServerHostPhase, GameSproutHost::ServerHostStatus&, std::string& error);
private:
    struct Impl;
    std::unique_ptr<Impl> _Impl;
};

class LocalReplicationClient final {
public:
    LocalReplicationClient();
    ~LocalReplicationClient();
    bool Start(GRuntime::IGRuntime&, GRuntime::IScene&,
               const GRuntime::ResourceReference&, const GameSproutHost::ClientHostLaunch&,
               std::string& error);
    void CancelInput();
    // Disabled by default. Measures an admitted, application-level round trip
    // across the full game link, including both host ticks.
    void EnableLatencyMeasurement(bool enabled) noexcept;
    std::optional<double> RoundTripMilliseconds() const noexcept;
    // Apply updates before scripts. Drain submitted commands before rendering.
    bool Receive(GameSproutHost::ClientHostStatus&, std::string& error);
    bool Send(std::string& error);
private:
    struct Impl;
    std::unique_ptr<Impl> _Impl;
};
}
