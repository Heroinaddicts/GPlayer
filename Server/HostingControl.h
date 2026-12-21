#pragma once
#include <GameSproutHost/ServerHostApi.h>
#include <filesystem>
#include <memory>
#include <string>

namespace GPlayer {
// Only the server owns launch credentials and talks to Hosting. The project
// receives borrowed business values and never receives control-plane objects.
class HostingControl final {
public:
    HostingControl();
    ~HostingControl();
    void Open();
    void CheckBuild(const std::filesystem::path& file);
    const GameSproutHost::ServerHostLaunch& Launch() const;
    // Poll on the Runtime owner thread before simulation and before Tick.
    // False means a stop directive. Loss of authorization throws and exits.
    bool Poll();
    GameSproutHost::ServerHostPhase Phase() const;
    void Report(std::uint64_t progress, bool initialized, std::uint32_t players);
    void Drained();
    void Failed(const std::string& stage, const std::string& code);
private:
    struct State;
    std::unique_ptr<State> Session;
};
}
