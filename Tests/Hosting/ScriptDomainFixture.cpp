// One GameLogic artifact for the three real launch paths. Attach both script
// types before Runtime constructs its first gameplay instance.
#include <GameSproutHost/ServerHostApi.h>
#include "RuntimeScriptApi.h"
#include <array>
#include <iostream>

namespace {
using namespace GameSproutHost;
using namespace GRuntime;

template<ScriptTarget Target>
class Probe final : public IScript {
public:
    static constexpr auto Name = Target == ScriptTarget::Server ? "Server" : "Client";
    explicit Probe(IGameObject* owner) : IScript(owner) { Trace("construct"); }
    const std::type_info& GetComponentType() const override { return typeid(Probe); }
    const char* GetTypeName() const override { return Name; }
    void OnInitialized(IGRuntime*) override { Trace("initialize"); }
    void OnRelease(IGRuntime*) override { Trace("release"); }
    static void Trace(const char* phase) { std::cout << "PROBE " << Name << ' ' << phase << std::endl; }
};

template<ScriptTarget Target>
ScriptTypeRegistration Registration(const char* guid) {
    using Type = Probe<Target>;
    ScriptTypeRegistration reg;
    reg.Info.TypeID = reg.Info.Name = Type::Name;
    reg.Info.Target = Target;
    reg.CppType = &typeid(Type);
    reg.Source = {guid, 1};
    reg.Create = [](IGameObject* owner, IGRuntime*) -> IScript* { return new Type(owner); };
    reg.Destroy = [](IScript* instance) { delete instance; };
    return reg;
}

const std::array Types{
    Registration<ScriptTarget::Server>("00000000000000000000000000000001"),
    Registration<ScriptTarget::Client>("00000000000000000000000000000002")
};

class Bootstrap final : public IModule {
    bool Initialize(IGRuntime* runtime) override {
        auto* scene = runtime->GetScene(0);
        auto* object = scene ? scene->CreateGameObject("Domain test") : nullptr;
        if (!object) return false;
        std::string error;
        for (const auto& type : Types)
            if (!runtime->AddScriptComponent(object, type.Info.TypeID, type.Source, 0, error)) return false;
        return true;
    }
    bool Launch(IGRuntime*) override { return true; }
};
}

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
    static const GameModuleRegistration module{
        "DomainBootstrap", "00000000000000000000000000000003", "ScriptDomainFixture.cpp",
        [](IGRuntime*) -> IModule* { return new Bootstrap; },
        [](IModule* instance) { delete instance; }
    };
    static const ScriptModuleAPI api{ScriptModuleABIVersion, Types.data(), Types.size(), nullptr, &module, 1};
    return &api;
}

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GameSproutHost::ServerHostAPI* GetGameSproutServerHost() noexcept {
    // Stop after script initialization. No project listener is needed to check
    // execution domains, and intentional failure also exercises teardown.
    static constexpr ServerHostAPI api{ServerHostABIVersion,
        [](IGRuntime*, const ServerHostLaunch&, void*&, ServerHostStatus& out) noexcept {
            out = {ServerHostState::Failed, 0, "init", "DOMAIN_PROBE_DONE"};
        },
        [](IGRuntime*, void*, ServerHostPhase, ServerHostStatus&) noexcept {},
        [](IGRuntime*, void*) noexcept {}
    };
    return &api;
}
