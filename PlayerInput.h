#pragma once

#include "GRuntimeApi.h"
#include <SDL3/SDL.h>
#include <map>
#include <optional>

namespace GPlayer {
class PlayerInput final {
public:
    void SetWindow(SDL_Window* window) { _Window = window; _WindowId = SDL_GetWindowID(window); }
    bool WindowHidden() const { return (SDL_GetWindowFlags(_Window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) != 0; }
    void OnVisibilityChanged(GRuntime::IGRuntime&, bool visible);
    bool HandleEvent(GRuntime::IGRuntime&, const SDL_Event&);
    static bool Output(void*, const GRuntime::InputOutputCommand&);

private:
    struct PenAxes { float Pressure = 0, TiltX = 0, TiltY = 0, Twist = 0; };
    struct PendingWarp { float X, Y; std::uint64_t Timestamp; };
    bool MatchWindow(SDL_WindowID id) const { return !id || id == _WindowId; }
    bool HandlePen(GRuntime::IGRuntime&, const SDL_Event&);
    bool ApplyOutput(const GRuntime::InputOutputCommand&);
    bool SetCursorMode(GRuntime::InputCursorMode);

    SDL_Window* _Window = nullptr;
    SDL_WindowID _WindowId = 0;
    std::map<SDL_PenID, PenAxes> _PenAxes;
    std::optional<PendingWarp> _Warp;
};
}
