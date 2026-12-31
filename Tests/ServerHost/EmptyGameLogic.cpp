// A project gets these exports from GameSproutScriptBuild.
#include "../GameLogicTarget.h"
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
