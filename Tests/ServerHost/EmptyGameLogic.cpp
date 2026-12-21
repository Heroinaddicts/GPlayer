// Standalone DLL only. A real project gets this entry from GameSproutScriptBuild.
#include <GameSproutHost/ServerHostApi.h>

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
    static constexpr GRuntime::ScriptModuleAPI empty{};
    return &empty;
}
