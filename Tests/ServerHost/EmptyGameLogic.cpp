// Standalone DLL only. A real project gets this entry from GameSproutScriptBuild.
#include <GameSproutHost/ServerHostApi.h>

extern "C" GAMESPROUT_SERVER_HOST_EXPORT
const GRuntime::ScriptModuleAPI* GetGameSproutGameLogic() noexcept {
#if defined(GPLAYER_TEST_WRONG_SCRIPT_ABI)
    static constexpr GRuntime::ScriptModuleAPI empty{GRuntime::ScriptModuleABIVersion + 1};
#else
    static constexpr GRuntime::ScriptModuleAPI empty{};
#endif
    return &empty;
}
