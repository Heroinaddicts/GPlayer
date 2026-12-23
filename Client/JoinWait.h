#pragma once

#include "RuntimeInputApi.h"
#include <SDL3/SDL_events.h>
#include <chrono>
#include <optional>

namespace GPlayer {
// One window, one admission. The owner pumps the link independently of the
// prompt and stops updating it on admission, cancellation or failure.
class JoinWait {
public:
    using Time = std::chrono::steady_clock::time_point;
    enum class Action { None, Continue, Exit };

    void Update(Time now, std::uint64_t progress);
    void Finish() { *this = {}; }
    bool Visible() const { return _Visible; }
    Action HandleEvent(const SDL_Event&, SDL_WindowID, const GRuntime::RuntimeInputViewportMetrics&, Time now);

private:
    friend class MultiplayerHud;
    struct Layout {
        float X = 0, Y = 0, Scale = 0;
        bool operator==(const Layout&) const = default;
    };
    static Layout Place(const GRuntime::RuntimeInputViewportMetrics&);
    Action Choose(Action, Time now);

    std::optional<Time> _Since;
    std::uint64_t _Progress = 0;
    bool _Visible = false;
    Action _Focus = Action::Continue;
    Action _Pressed = Action::None;
    SDL_MouseID _Mouse = 0;
};
}
