#pragma once

#include <GameSproutHost/ClientHostApi.h>
#include "../Replication/GameLogicDriver.h"
#include <Transport/ServiceLink.h>
#include <chrono>
#include <optional>
#include <string>

namespace GPlayer {
// Views refer to argv for the duration of RunPlayer. No management credential
// or authority is passed to the client process.
struct LocalClientOptions {
    bool Enabled = false;
    GameSproutHost::ClientHostLaunch Launch;
    std::string_view ServerName;
    GFramework::Transport::Admission::Login Login;

    bool Parse(std::string_view argument, std::string& error);
    bool Validate(bool headless, std::string& error) const;
};

class LocalMultiplayer {
    const GameSproutHost::ClientHostAPI* _Api = nullptr;
    std::unique_ptr<GFramework::Transport::ClientTransport> _Transport;
    void* _State = nullptr;
#if defined(_WIN32)
    void* _Input = nullptr;
#endif
    bool _Started = false;
    bool _Connected = false;
    bool _MeasureLatency = false;
    std::optional<double> _ProjectRtt;
    std::chrono::steady_clock::time_point _ProjectSampleTime{};
    std::string _Command;
    std::string _ConnectedLine;
    std::string _ReplacementLine;
    std::string _ProgressPrefix;
    std::chrono::steady_clock::time_point _NextProgress{};

    bool Apply(const GameSproutHost::ClientHostStatus&, std::string& error);
public:
    bool Resolve(void* library, const GameSproutHost::ClientHostLaunch&, std::string& error);
    bool Prepare(GRuntime::IGRuntime&,
        const GRuntime::ResourceReference&, const GameSproutHost::ClientHostLaunch&,
        GRuntime::PhysicsBackend backend, std::uint32_t simulationHz, GFramework::Transport::Admission::Login login,
        GFramework::Transport::IJoinResources* resources, std::string& error);
    bool CheckingReplacement() const noexcept { return _Transport && _Transport->CheckingReplacement(); }
    bool Replaced() const noexcept { return _Transport && _Transport->Replaced(); }
    bool UsesFramework() const { return _Transport != nullptr; }
    bool Connected() const { return _Connected; }
    bool AdmissionPending() const { return (_Started || _Transport) && !_Connected; }
    std::uint64_t JoinProgress() const noexcept;
    bool NeedsExecution() const noexcept;
    bool BeginClient(std::string& error);
    bool ExecutionStarted(std::string& error);
    void EnableLatencyMeasurement(bool enabled);
    std::optional<double> RoundTripMilliseconds() const;
    bool Start(GRuntime::IGRuntime&, const GameSproutHost::ClientHostLaunch&, std::string& error);
    bool Receive(std::string& error);
    bool Send(std::string& error);
    bool TickProject(GRuntime::IGRuntime&, std::string& error);
    bool PollStop(bool& close, std::string& error);
    void Stop(GRuntime::IGRuntime* runtime);
};
}
