// No native window or input injection. This project queues one close event on
// the real headless Player's own SDL event queue, then checks shutdown order.
#include <GameSproutHost/ClientHostApi.h>
#include <SDL3/SDL_events.h>
#include <iostream>

namespace {
using namespace GameSproutHost;
using namespace GRuntime;
bool Started = false;
bool Ticked = false;
bool FailEnd = false;

void Start(IGRuntime* runtime, const ClientHostLaunch& launch, void*& state, ClientHostStatus& out) noexcept {
    if (state || !runtime->IsScriptExecutionEnabled() || Started) return;
    Started = true;
    FailEnd = launch.ClientIndex == 3 || launch.ClientIndex == 4;
    if (launch.ClientIndex == 2 || launch.ClientIndex == 4) {
        out = {ClientHostState::Failed, "INIT_FAILED", "Test of a failed Start with no allocated state"};
        return;
    }
    state = &Started;
    out = {ClientHostState::Connecting};
}

void Tick(IGRuntime*, void* state, ClientHostStatus& out) noexcept {
    if (state != &Started || Ticked) return;
    Ticked = true;
    SDL_Event close{};
    close.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    if (SDL_PushEvent(&close)) out = {ClientHostState::Connected};
}

void Stop(IGRuntime* runtime, void* state) noexcept {
    const bool valid = Started && runtime->IsScriptExecutionEnabled() && (Ticked ? state == &Started : state == nullptr);
    std::cout << (valid ? "STOP_BEFORE_END" : "INVALID_STOP") << std::endl;
    if (FailEnd) {
        // Simulate a project leaking a construction scope. EndExecution must
        // refuse it, and Runtime teardown must still release the scripts.
        std::string error;
        if (!runtime->BeginConstruction(error)) std::cout << "INVALID_STOP" << std::endl;
    }
    Started = false;
}
}

extern "C" GAMESPROUT_CLIENT_HOST_EXPORT
const GameSproutHost::ClientHostAPI* GetGameSproutClientHost() noexcept {
    static constexpr GameSproutHost::ClientHostAPI api{GameSproutHost::ClientHostABIVersion, Start, Tick, Stop};
    return &api;
}
