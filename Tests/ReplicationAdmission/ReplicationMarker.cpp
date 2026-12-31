#include "../GameLogicTarget.h"
#include "RuntimeScriptApi.h"

#if defined(TEST_CLIENT_HOST)
#include <GameSproutHost/ClientHostApi.h>
extern "C" MARKER_EXPORT const GameSproutHost::ClientHostAPI* GetGameSproutClientHost() noexcept {
    using namespace GameSproutHost;
    static constexpr ClientHostAPI host{
        ClientHostABIVersion,
        [](GRuntime::IGRuntime*, const ClientHostLaunch&, void*&, ClientHostStatus&) noexcept {},
        [](GRuntime::IGRuntime*, void*, ClientHostStatus&) noexcept {},
        [](GRuntime::IGRuntime*, void*) noexcept {}};
    return &host;
}
#endif
#if defined(TEST_SERVER_HOST)
#include <GameSproutHost/ServerHostApi.h>
extern "C" MARKER_EXPORT const GameSproutHost::ServerHostAPI* GetGameSproutServerHost() noexcept {
    using namespace GameSproutHost;
    static constexpr ServerHostAPI host{
        ServerHostABIVersion,
        [](GRuntime::IGRuntime*, const ServerHostLaunch&, void*&, ServerHostStatus&) noexcept {},
        [](GRuntime::IGRuntime*, void*, ServerHostPhase, ServerHostStatus&) noexcept {},
        [](GRuntime::IGRuntime*, void*) noexcept {}};
    return &host;
}
#endif

extern "C" MARKER_EXPORT const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
    static constexpr GRuntime::ScriptModuleAPI empty{};
    return &empty;
}
