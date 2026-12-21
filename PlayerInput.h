#pragma once

#include "GRuntimeApi.h"
#include <SDL3/SDL.h>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>

namespace GPlayer {
class PlayerInput final {
public:
    PlayerInput() = default;
    ~PlayerInput() { EndRelease(); }
    PlayerInput(const PlayerInput&) = delete;
    PlayerInput& operator=(const PlayerInput&) = delete;
    void SetWindow(SDL_Window* window);
    void EnableMultiplayerEscape(std::function<void()> cancel) { _CancelInput = std::move(cancel); }
    // Esc suspends gameplay input without sending a visible foreground window
    // through the background frame policy.
    bool WindowFocused(const GRuntime::IGRuntime& runtime) const {
        return _Release == Release::Foreground || runtime.GetInputState().Focused;
    }
    bool WindowHidden() const { return (SDL_GetWindowFlags(_Window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0; }
    void OnVisibilityChanged(GRuntime::IGRuntime&, bool visible);
    bool HandleEvent(GRuntime::IGRuntime&, const SDL_Event&);
    static bool Output(void*, const GRuntime::InputOutputCommand&);

private:
    struct PenAxes { float Pressure = 0, TiltX = 0, TiltY = 0, Twist = 0; };
    struct PendingWarp { float X, Y; std::uint64_t Timestamp; };
    enum class Release { None, Foreground, Background };
    bool MatchWindow(SDL_WindowID id) const { return !id || id == _WindowId; }
    bool Focus(GRuntime::IGRuntime&, bool focused, Uint64 timestamp = 0);
    bool ReleaseCapture(GRuntime::IGRuntime&, Uint64 timestamp);
    void EndRelease();
    bool HandlePen(GRuntime::IGRuntime&, const SDL_Event&);
    bool ApplyOutput(const GRuntime::InputOutputCommand&);
    bool SetCursorMode(GRuntime::InputCursorMode);

    SDL_Window* _Window = nullptr;
    SDL_WindowID _WindowId = 0;
    std::map<SDL_PenID, PenAxes> _PenAxes;
    std::optional<PendingWarp> _Warp;
    std::function<void()> _CancelInput;
    Release _Release = Release::None;
    std::optional<std::pair<SDL_MouseID, Uint8>> _ResumeButton;
    std::optional<std::string> _OldClickThrough;
    bool _ChangedClickThrough = false;
};
}
