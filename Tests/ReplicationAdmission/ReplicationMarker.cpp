#include <GameSproutFramework/ReplicationApi.h>
#include "RuntimeScriptApi.h"
#if defined(_WIN32)
#define MARKER_EXPORT __declspec(dllexport)
#else
#define MARKER_EXPORT __attribute__((visibility("default")))
#endif

extern "C" MARKER_EXPORT unsigned GetGameSproutFrameworkReplicationVersion() noexcept {
#if defined(GAMESPROUT_INVALID_TEST_MARKER)
    return GameSproutFramework::ReplicationModuleVersion + 1u;
#else
    return GameSproutFramework::ReplicationModuleVersion;
#endif
}

extern "C" MARKER_EXPORT const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
    static constexpr GRuntime::ScriptModuleAPI empty{};
    return &empty;
}
