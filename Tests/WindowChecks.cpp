#include "../Client/MultiplayerHud.h"
#include "../FramePacing.h"
#include "../PlatformInput/SdlInputDevices.h"
#include "../PlayerInput.h"
#include "GRuntimeExport.h"
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

extern "C" bool ConfigureWindow(GRuntime::IGRuntime* runtime);

namespace {
using namespace GPlayer;
using namespace GRuntime;
using namespace std::chrono_literals;

void Check(bool passed, const std::string& reason) {
    if (!passed) throw std::runtime_error(reason);
}

void CheckCapture(const char* directory, SDL_Window* window) {
    int cancellations = 0;
    PlayerInput input;
    input.SetWindow(window);
    std::unique_ptr<IGRuntime> runtime(Export(directory));
    std::string error;
    Check(runtime && runtime->BeginExecution(error), error);
    runtime->SetInputOutputHandler(InputOutputTarget::Window, &PlayerInput::Output, &input);
    const auto& state = runtime->GetInputState();
    const auto id = SDL_GetWindowID(window);
    auto focus = [&](SDL_EventType type) {
        SDL_Event e{};
        e.type = type;
        e.window.windowID = id;
        input.HandleEvent(*runtime, e);
    };
    auto key = [&](SDL_Scancode code, bool down, bool repeat = false, bool foreign = false) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
        e.key.windowID = foreign ? id + 1 : id;
        e.key.scancode = code;
        e.key.repeat = repeat;
        input.HandleEvent(*runtime, e);
    };
    auto button = [&](bool down, SDL_MouseID mouse = 1, bool foreign = false) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.windowID = foreign ? id + 1 : id;
        e.button.which = mouse;
        e.button.button = SDL_BUTTON_LEFT;
        input.HandleEvent(*runtime, e);
    };
    auto ordinaryEscape = [&](InputCursorMode mode) {
        Check(runtime->SetCursorMode(mode), "Cannot set test cursor mode");
        key(SDL_SCANCODE_ESCAPE, true);
        Check(state.Focused && state.GetKey(InputKey::Escape).Pressed && state.CursorMode == mode &&
            !cancellations, "Esc was intercepted outside multiplayer capture");
        key(SDL_SCANCODE_ESCAPE, false);
        runtime->CompleteInputFrame();
    };
    Check(SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "0"), "Cannot prepare click-through hint");
    auto clickThrough = [] { return SDL_GetHintBoolean(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, false); };
    focus(SDL_EVENT_WINDOW_FOCUS_GAINED);
    ordinaryEscape(InputCursorMode::Locked);
    input.EnableMultiplayerEscape([&] { ++cancellations; });
    ordinaryEscape(InputCursorMode::Normal);
    ordinaryEscape(InputCursorMode::Hidden);
    Check(runtime->SetCursorMode(InputCursorMode::Locked) && SDL_SetWindowRelativeMouseMode(window, false),
        "Cannot simulate a dropped SDL lock");
    key(SDL_SCANCODE_ESCAPE, true);
    Check(state.GetKey(InputKey::Escape).Pressed && !cancellations, "Stale lock intercepted Esc");
    key(SDL_SCANCODE_ESCAPE, false);
    focus(SDL_EVENT_DID_ENTER_BACKGROUND);
    focus(SDL_EVENT_DID_ENTER_FOREGROUND);
    Check(state.Focused, "Ordinary foreground restore lost keyboard focus");
    runtime->CompleteInputFrame();

    FramePolicy policy;
    Check(policy.SetRunInBackground(false), "Cannot configure foreground-only simulation");
    for (auto mode : {InputCursorMode::Locked, InputCursorMode::Confined}) {
        const int before = cancellations;
        Check(runtime->SetCursorMode(mode), "Cannot capture dummy mouse");
        key(SDL_SCANCODE_W, true);
        button(true);
        key(SDL_SCANCODE_ESCAPE, true, true);
        key(SDL_SCANCODE_ESCAPE, true, false, true);
        Check(state.Focused && state.GetKey(InputKey::W).Held && state.GetMouseButton(InputMouseButton::Left).Held &&
            cancellations == before, "Repeated or foreign Esc cancelled the game");
        runtime->CompleteInputFrame();
        key(SDL_SCANCODE_ESCAPE, true);
        Check(!state.Focused && state.FocusLostThisFrame && !state.GetKey(InputKey::Escape).Pressed &&
            state.GetKey(InputKey::W).Released && state.GetMouseButton(InputMouseButton::Left).Released &&
            cancellations == before + 1, "Captured Esc did not release gameplay and cancel pending input");
        Check(clickThrough() && state.CursorMode == InputCursorMode::Normal && SDL_CursorVisible() &&
            !SDL_GetWindowRelativeMouseMode(window) && !SDL_GetWindowMouseGrab(window),
            "Esc left the SDL cursor captured");
        auto plan = [&] { return policy.Decide(input.WindowFocused(*runtime), input.WindowHidden(), false); };
        Check(plan().Advance && plan().Visible, "Esc paused a foreground multiplayer window");
        key(SDL_SCANCODE_ESCAPE, false);
        button(false);
        runtime->CompleteInputFrame();
        focus(SDL_EVENT_WINDOW_FOCUS_LOST);
        Check(!plan().Advance, "Real focus loss did not pause an unlocked window");
        button(true);
        Check(!state.Focused, "A background click acquired game focus");
        focus(SDL_EVENT_WINDOW_FOCUS_GAINED);
        Check(!state.Focused && plan().Advance, "Window focus automatically recaptured input");
        focus(SDL_EVENT_WILL_ENTER_BACKGROUND);
        focus(SDL_EVENT_DID_ENTER_BACKGROUND);
        focus(SDL_EVENT_DID_ENTER_FOREGROUND);
        Check(!state.Focused && plan().Advance, "Foreground transition automatically recaptured input");
        focus(SDL_EVENT_WINDOW_MINIMIZED);
        input.OnVisibilityChanged(*runtime, false);
        Check(!plan().Advance, "Minimized window kept advancing");
        input.OnVisibilityChanged(*runtime, true);
        button(true, SDL_TOUCH_MOUSEID);
        button(true, SDL_PEN_MOUSEID);
        button(true, 1, true);
        key(SDL_SCANCODE_W, true);
        Check(plan().Advance && !state.Focused && !state.GetKey(InputKey::W).Held && !runtime->SetCursorMode(mode) &&
            cancellations == before + 1, "Focus, visibility or synthetic input stole the cursor");
        button(true);
        Check(state.Focused && !clickThrough() && state.CursorMode == InputCursorMode::Normal &&
            !state.GetMouseButton(InputMouseButton::Left).Pressed && !state.GetMouseButton(InputMouseButton::Left).Held,
            "Resume click fired an action or forced a lock");
        runtime->CompleteInputFrame();
        Check(runtime->SetCursorMode(mode), "The project could not recapture after a real click");
        button(false);
        Check(!state.GetMouseButton(InputMouseButton::Left).Released && !state.HasMousePosition,
            "Resume button-up leaked into gameplay");
        button(true);
        Check(state.GetMouseButton(InputMouseButton::Left).Pressed, "The next gameplay click was lost");
        button(false);
        runtime->CompleteInputFrame();
    }
    // Esc and the resume click can arrive before the next simulation step.
    key(SDL_SCANCODE_ESCAPE, true);
    button(true);
    button(false);
    Check(state.Focused && state.FocusLostThisFrame && !state.GetMouseButton(InputMouseButton::Left).Pressed &&
        cancellations == 3, "Same-pump resume swallowed cancellation or leaked a click");
    runtime->SetInputOutputHandler(InputOutputTarget::Window, nullptr, nullptr);
    for (const bool detach : {true, false}) {
        {
            PlayerInput pending;
            pending.SetWindow(window);
            pending.EnableMultiplayerEscape([&] { ++cancellations; });
            runtime->SetInputOutputHandler(InputOutputTarget::Window, &PlayerInput::Output, &pending);
            runtime->SubmitInputEvent({InputEventType::FocusGained});
            Check(runtime->SetCursorMode(InputCursorMode::Locked), "Cannot capture before shutdown");
            SDL_Event escape{};
            escape.type = SDL_EVENT_KEY_DOWN;
            escape.key.windowID = id;
            escape.key.scancode = SDL_SCANCODE_ESCAPE;
            pending.HandleEvent(*runtime, escape);
            runtime->SetInputOutputHandler(InputOutputTarget::Window, nullptr, nullptr);
            Check(clickThrough(), "Missing focus-click delivery while waiting");
            if (detach) {
                pending.SetWindow(nullptr);
                Check(!clickThrough(), "Detached window leaked click-through");
            }
        }
        Check(!clickThrough(), "Input teardown leaked click-through");
    }
    SDL_ResetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH);
    Check(runtime->EndExecution(error), error);
}

void Exercise(const char* directory) {
    FramePolicy policy;
    std::string error;
    Check(policy.Parse("--target-fps", "120", error), error);
    std::unique_ptr<IGRuntime> runtime(Export(directory)), other(Export(directory));
    auto* registry = dynamic_cast<IRuntimeServiceRegistry*>(runtime.get());
    Check(registry && other && !ConfigureWindow(runtime.get()), "Missing Runtime, or stale service");
    Check(registry->RegisterRuntimeService(policy.ServiceName, &policy) && !ConfigureWindow(other.get()),
        "Window settings leaked between Runtime instances");
    Check(runtime->BeginExecution(error), error);
    Check(ConfigureWindow(runtime.get()), "GameLogic could not update the unlocked window settings");
    Check(policy.GetFrameSmoothing(), "GameLogic did not reach this window's optional pacing control");
    Check(policy.GetSettings().TargetFrameRate == 120 && policy.GetSettings().BackgroundFrameRate == 30,
        "Wrong application received frame settings");

    // An isolated dummy backend exercises the actual SDL-to-Runtime event
    // adapter without creating a desktop window or requesting system focus.
    Check(SDL_SetHintWithPriority(SDL_HINT_VIDEO_DRIVER, "dummy", SDL_HINT_OVERRIDE) && SDL_Init(SDL_INIT_VIDEO),
        "Cannot initialize the SDL dummy driver");
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Frame schedule", 64, 64, SDL_WINDOW_HIDDEN), SDL_DestroyWindow);
    Check(window != nullptr, SDL_GetError());
    PlayerInput input;
    input.SetWindow(window.get());
    SDL_Event event{};
    const auto windowID = SDL_GetWindowID(window.get());
    auto send = [&](SDL_EventType type) {
        event = {};
        event.type = type;
        event.window.windowID = windowID;
        Check(input.HandleEvent(*runtime, event), "Missing focus transition");
    };
    const auto& state = runtime->GetInputState();
    GameSproutPlatform::SdlInputDevices devices;
    RuntimeInputEvent pad{InputEventType::GamepadAdded};
    pad.DeviceId = 7;
    Check(runtime->SubmitInputEvent(pad), "Cannot register test gamepad");
    SDL_Event button{};
    button.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    button.gbutton.which = 7;
    button.gbutton.button = SDL_GAMEPAD_BUTTON_SOUTH;
    const auto pressed = [&] { return state.GetGamepad(7)->GetButton(InputGamepadButton::South).Held; };
    Check(policy.SetRunInBackground(false) && !policy.Decide(state.Focused, false, false).Advance,
        "Unfocused window did not pause");
    for (auto loss : {SDL_EVENT_WINDOW_FOCUS_LOST, SDL_EVENT_WINDOW_MINIMIZED, SDL_EVENT_WINDOW_HIDDEN}) {
        // No AdvanceFrame occurs between losing and regaining focus.
        send(SDL_EVENT_WINDOW_FOCUS_GAINED);
        auto foreground = policy.Decide(state.Focused, false, false);
        Check(state.Focused && foreground.Advance && foreground.Fps == 120, "Pause blocked focus regain");
        Check(devices.HandleEvent(*runtime, button) && pressed(), "Focused gamepad input was lost");
        event = {};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.windowID = windowID;
        event.key.scancode = SDL_SCANCODE_W;
        Check(input.HandleEvent(*runtime, event) && state.GetKey(InputKey::W).Held, "W was not pressed");
        runtime->CompleteInputFrame();
        event = {};
        event.type = loss;
        event.window.windowID = windowID + 1;
        Check(!input.HandleEvent(*runtime, event) && state.Focused, "A different window released input");
        send(loss);
        Check(!state.Focused && state.FocusLostThisFrame && !state.GetKey(InputKey::W).Held &&
            state.GetKey(InputKey::W).Released, "Stuck movement after losing window focus");
        Check(!pressed() && devices.HandleEvent(*runtime, button) && !pressed(), "Unfocused gamepad moved the player");
        Check(!policy.Decide(state.Focused, false, false).Advance, "Unfocused window resumed itself");
        runtime->CompleteInputFrame();
    }
    // Visibility and keyboard focus can change independently. Only show
    // windows owned by the isolated dummy backend.
    Check(input.WindowHidden() && std::string_view(SDL_GetCurrentVideoDriver()) == "dummy", "Dummy visibility setup");
    send(SDL_EVENT_WINDOW_FOCUS_GAINED);
    input.OnVisibilityChanged(*runtime, false);
    Check(!state.Focused, "Hidden window kept input");
    Check(SDL_ShowWindow(window.get()) && !input.WindowHidden(), "Visibility was not restored");
    CheckCapture(directory, window.get());
    input.OnVisibilityChanged(*runtime, true);
    Check(state.Focused == ((SDL_GetWindowFlags(window.get()) & SDL_WINDOW_INPUT_FOCUS) != 0),
        "Restoring visibility changed keyboard focus");
    send(SDL_EVENT_WINDOW_FOCUS_LOST);
    Check(policy.SetRunInBackground(true), "Cannot enable background updates");
    auto plan = policy.Decide(state.Focused, false, false);
    Check(plan.Advance && plan.Visible && plan.Fps == 30, "Unfocused window did not keep running");
    MultiplayerHud hud;
    FrameSchedule schedule{runtime->GetProjectSettings().SimulationHz};
    FrameSchedule::Time now{};
    int updates = 0, frames = 0;
    while (now <= FrameSchedule::Time{} + 1s) {
        if (schedule.Begin(now, plan.Fps)) {
            hud.Presented(now);
            ++frames;
        }
        ++updates;
        const auto wait = schedule.Remaining(now);
        Check(wait > 0ns && updates < 150, "Unbounded window loop");
        now += wait;
    }
    Check(updates >= 60 && frames == 31 && hud.FramesPerSecond() &&
        std::abs(*hud.FramesPerSecond() - 30) < .01, "HUD counted updates instead of presentation intervals");
    Check(runtime->EndExecution(error), error);
    registry->UnregisterRuntimeService(policy.ServiceName, &policy);
    Check(!ConfigureWindow(runtime.get()), "Window service outlived the host");
}
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        Exercise(argv[1]);
        SDL_Quit();
        std::cout << "PASS application service across DLLs, SDL focus and input, update and HUD rates\n";
    } catch (const std::exception& error) {
        SDL_Quit();
        std::cerr << error.what() << '\n';
        return 1;
    }
}
