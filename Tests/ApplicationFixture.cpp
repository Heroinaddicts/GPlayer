// Compile against the public SDK in a separate module, as GameLogic would.
#include <GameSproutHost/ClientHostApi.h>

extern "C" GAMESPROUT_CLIENT_HOST_EXPORT
bool ConfigureWindow(GRuntime::IGRuntime* runtime) {
    auto* app = GameSproutHost::Application::Find(runtime);
    auto* pacing = dynamic_cast<GameSproutHost::IFramePacingControl*>(app);
    return pacing && pacing->SetFrameSmoothing(true) &&
        pacing->GetFrameSmoothing() && app->SetVSyncCount(0) && !app->SetTargetFrameRate(90) &&
        app->SetBackgroundFrameRate(30) && app->SetRunInBackground(true) &&
        app->GetSettings().TargetFrameRate == 120;
}
