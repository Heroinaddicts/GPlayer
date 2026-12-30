#pragma once

#include <GameSproutHost/ClientHostApi.h>
#include "../Replication/LocalReplication.h"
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
    Admission::Login Login;

    bool Parse(std::string_view argument, std::string& error);
    bool Validate(bool headless, std::string& error) const;
};

class LocalMultiplayer {
    const GameSproutHost::ClientHostAPI* _Api = nullptr;
    std::unique_ptr<LocalReplicationClient> _Replication;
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
    bool Prepare(GRuntime::IGRuntime&, GRuntime::IScene&,
        const GRuntime::ResourceReference&, const GameSproutHost::ClientHostLaunch&,
        GRuntime::PhysicsBackend backend, std::uint32_t simulationHz, Admission::Login login,
        IJoinResources* resources, std::string& error);
    bool CheckingReplacement() const noexcept { return _Replication && _Replication->CheckingReplacement(); }
    bool Replaced() const noexcept { return _Replication && _Replication->Replaced(); }
    bool UsesReplication() const { return _Replication != nullptr; }
    bool Connected() const { return _Connected; }
    bool AdmissionPending() const { return (_Started || _Replication) && !_Connected; }
    std::uint64_t JoinProgress() const noexcept;
    bool NeedsExecution() const noexcept;
    bool ExecutionStarted(std::string& error);
    bool HasControl() const noexcept;
    double ClientPredictionRate();
    void EnableLatencyMeasurement(bool enabled);
    std::optional<double> RoundTripMilliseconds() const;
    void CancelInput();
    bool Start(GRuntime::IGRuntime&, const GameSproutHost::ClientHostLaunch&, std::string& error);
    bool Receive(std::string& error);
    bool Send(std::string& error);
    bool TickProject(GRuntime::IGRuntime&, std::string& error);
    bool PollStop(bool& close, std::string& error);
    void Stop(GRuntime::IGRuntime* runtime);
};
}
