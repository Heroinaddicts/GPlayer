#include "JoinWait.h"
#include "JoinWaitUi.h"
#include <cmath>
#include <utility>

namespace GPlayer {
void JoinWait::Update(Time now, std::uint64_t progress) {
    if (!_Since || progress > _Progress) {
        _Since = now;
        _Progress = progress;
    }
    // Progress while open cannot create another prompt or change the choice.
    if (now - *_Since >= std::chrono::seconds(15)) _Visible = true;
}

JoinWait::Action JoinWait::Choose(Action action, Time now) {
    _Visible = false;
    _Since = now;
    _Focus = Action::Continue;
    _Pressed = Action::None;
    return action;
}

JoinWait::Action JoinWait::HandleEvent(const SDL_Event& event, SDL_WindowID window,
    const GRuntime::RuntimeInputViewportMetrics& metrics, Time now) {
    if (!_Visible) return Action::None;
    switch (event.type) {
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_HIDDEN:
    case SDL_EVENT_WINDOW_MINIMIZED:
        if (event.window.windowID != window) break;
        [[fallthrough]];
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
    case SDL_EVENT_DID_ENTER_BACKGROUND:
        _Pressed = Action::None;
        _Focus = Action::Continue;
        break;
    case SDL_EVENT_KEY_DOWN:
        if (event.key.windowID != window || event.key.repeat) break;
        switch (event.key.scancode) {
        case SDL_SCANCODE_TAB: _Focus = _Focus == Action::Continue ? Action::Exit : Action::Continue; break;
        case SDL_SCANCODE_LEFT: _Focus = Action::Continue; break;
        case SDL_SCANCODE_RIGHT: _Focus = Action::Exit; break;
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_SPACE: return Choose(_Focus, now);
        default: break;
        }
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP: {
        const auto& button = event.button;
        if (button.windowID != window || button.button != SDL_BUTTON_LEFT) break;
        if (_Pressed != Action::None && _Mouse != button.which) break;
        const auto layout = Place(metrics);
        if (layout.Scale <= 0) {
            _Pressed = Action::None;
            break;
        }
        // SDL reports logical window coordinates. Drawing uses physical pixels.
        const auto& content = metrics.ContentRect;
        const float x = (button.x - content.Position.X) * metrics.RenderSize.X / content.Size.X;
        const float y = (button.y - content.Position.Y) * metrics.RenderSize.Y / content.Size.Y;
        const auto inside = [&](const JoinWaitUi::Widget& w) {
            return x >= std::round(layout.X + w.X * layout.Scale) &&
                   x < std::round(layout.X + (w.X + w.Width) * layout.Scale) &&
                   y >= std::round(layout.Y + w.Y * layout.Scale) &&
                   y < std::round(layout.Y + (w.Y + w.Height) * layout.Scale);
        };
        const Action hit = inside(JoinWaitUi::ContinueButton) ? Action::Continue :
            inside(JoinWaitUi::ExitButton) ? Action::Exit : Action::None;
        if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) {
            _Mouse = button.which;
            _Pressed = hit;
        } else if (std::exchange(_Pressed, Action::None) == hit && hit != Action::None) {
            return Choose(hit, now);
        }
        break;
    }
    }
    return Action::None;
}
}
