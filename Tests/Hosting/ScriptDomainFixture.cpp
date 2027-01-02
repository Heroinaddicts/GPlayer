// Two independently built GameLogic images exercise the same custom-host
// lifecycle, including a disconnected Client and an intentional startup error.
#include "../GameLogicTarget.h"
#include <GameSproutHost/ServerHostApi.h>
#include <GFrameworkApi.h>
#include <GameSproutFramework/ConfigData.hpp>
#include <RuntimeScriptApi.h>
#include <array>
#include <iostream>

namespace {
using namespace GameSproutHost;
using namespace GRuntime;

#if defined(TEST_SERVER_TARGET)
constexpr auto Role = ScriptTarget::Server;
#else
constexpr auto Role = ScriptTarget::Client;
#endif

bool ServicesReady(IGRuntime* runtime) {
    if (const auto data = GFramework::AcquireConfigData(runtime)) {
        if (data->size() != 45 || data->back() != 'Q') return false;
        std::cout << "CONFIG snapshot" << std::endl;
    }
    auto* services = GFramework::GetServices(runtime);
    if (!services || !services->GetLogService() || !services->GetPlayers() ||
        services->GetPlayers()->QueryPlayer(1)) return false;
    auto* client = services->GetClientService();
    if (Role == ScriptTarget::Server)
        return runtime->GetScriptExecutionDomain() == ScriptExecutionDomain::Server && !client &&
               services->GetServerService() && services->GetDBService() && services->GetRedisService();
    return runtime->GetScriptExecutionDomain() == ScriptExecutionDomain::Client && client &&
           !client->GetLocalPlayer() && !services->GetServerService() && !services->GetDBService() &&
           !services->GetRedisService();
}

template<ScriptTarget Target>
class Probe final : public IModule {
public:
    static constexpr auto Name = Target == ScriptTarget::Any ? "Common" :
                                 Target == ScriptTarget::Server ? "Server" : "Client";
    Probe() { Trace("construct"); }
    bool Initialize(IGRuntime* runtime) override {
        if (!ServicesReady(runtime)) return false;
        Trace("initialize");
        if constexpr (Target != ScriptTarget::Any) {
            auto* log = GFramework::GetServices(runtime)->GetLogService();
            log->LogSync(37, "host-init");
            log->LogAsync(38, "host-pump");
        }
        return true;
    }
    bool Launch(IGRuntime*) override { return true; }
    void Release(IGRuntime* runtime) override {
        if (ServicesReady(runtime)) std::cout << "SERVICES " << Name << " release" << std::endl;
        Trace("release");
    }
    static void Trace(const char* phase) { std::cout << "PROBE " << Name << ' ' << phase << std::endl; }
};

template<ScriptTarget Target>
GameModuleRegistration Registration(const char* guid) {
    using Type = Probe<Target>;
    return {Type::Name, guid, "ScriptDomainFixture.cpp",
            [](IGRuntime*) -> IModule* { return new Type; },
            [](IModule* module) { delete module; }, Target};
}
}

extern "C" MARKER_EXPORT const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
    static const std::array modules{
        Registration<Role>("00000000000000000000000000000001"),
        Registration<ScriptTarget::Any>("00000000000000000000000000000002")
    };
    static const ScriptModuleAPI api{ScriptModuleABIVersion, nullptr, 0, nullptr, modules.data(), modules.size()};
    return &api;
}

#if defined(TEST_SERVER_TARGET)
extern "C" MARKER_EXPORT const GameSproutHost::ServerHostAPI* GetGameSproutServerHost() noexcept {
    static constexpr ServerHostAPI api{ServerHostABIVersion,
        [](IGRuntime*, const ServerHostLaunch&, void*&, ServerHostStatus& out) noexcept {
            out = {ServerHostState::Failed, 0, "init", "DOMAIN_PROBE_DONE"};
        },
        [](IGRuntime*, void*, ServerHostPhase, ServerHostStatus&) noexcept {},
        [](IGRuntime*, void*) noexcept {}
    };
    return &api;
}
#endif
