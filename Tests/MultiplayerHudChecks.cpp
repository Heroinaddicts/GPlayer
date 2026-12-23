#include "../Client/MultiplayerHud.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
using GPlayer::JoinWait;
using GPlayer::MultiplayerHud;
using GRuntime::RuntimeInputViewportMetrics;
using GRuntime::UIDebugDrawList;

void Check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

void FrameTiming() {
    MultiplayerHud hud, other;
    const auto start = std::chrono::steady_clock::time_point{};
    // Count intervals, not the first presentation. A slow frame must not be
    // truncated to the Player's simulation catch-up limit.
    hud.Presented(start);
    hud.Presented(start + 100ms);
    hud.Presented(start + 300ms);
    Check(!hud.FramesPerSecond(), "FPS reported during warmup");
    hud.Presented(start + 500ms);
    Check(hud.FramesPerSecond() == 6.0, "incorrect elapsed time or interval count");
    for (int i = 1; i <= 30; ++i)
        hud.Presented(start + 500ms + 500ms * i / 30);
    Check(hud.FramesPerSecond() == 60.0 && !other.FramesPerSecond(), "independent FPS windows");
    hud.Reset();
    hud.Presented(start + 1h);
    Check(!hud.FramesPerSecond(), "background interval leaked into FPS");
    hud.Presented(start + 1h + 2s);
    Check(hud.FramesPerSecond() == 0.5, "long presentation interval ignored");
}

// Compare visible geometry, not just the number of triangles. Different
// values may occupy the same number of horizontal runs.
bool Same(const UIDebugDrawList& a, const UIDebugDrawList& b) {
    return std::ranges::equal(a.Triangles, b.Triangles, [](const auto& l, const auto& r) {
        return l.A.X == r.A.X && l.A.Y == r.A.Y && l.B.X == r.B.X && l.B.Y == r.B.Y &&
               l.C.X == r.C.X && l.C.Y == r.C.Y;
    });
}

void Samples(RuntimeInputViewportMetrics metrics) {
    MultiplayerHud hud;
    auto draw = [&](std::optional<double> ms) -> const UIDebugDrawList& {
        const auto* overlay = hud.Draw(metrics, ms);
        Check(overlay && !overlay->Triangles.empty(), "missing HUD");
        return *overlay;
    };
    const auto empty = draw({});
    Check(Same(empty, draw(-1)) && Same(empty, draw(std::numeric_limits<double>::quiet_NaN())) &&
        Same(empty, draw(std::numeric_limits<double>::infinity())), "invalid RTT treated as a value");
    const auto fast = draw(0);
    Check(!Same(fast, empty) && Same(fast, draw(.99)) && !Same(fast, draw(1)), "sub-ms RTT");
    const auto normal = draw(25);
    Check(Same(normal, draw(24.6)) && !Same(normal, draw(25.6)), "changing RTT");
    Check(!Same(normal, draw(1e30)) && Same(empty, draw({})), "stale or unbounded RTT");
    const auto t = std::chrono::steady_clock::time_point{};
    hud.Presented(t);
    hud.Presented(t + 500ms);
    Check(!Same(empty, draw({})), "FPS did not update without an RTT sample");
    hud.Reset();
    Check(Same(empty, draw({})), "stale cached digits after reset");
}

void Placement(RuntimeInputViewportMetrics metrics) {
    MultiplayerHud hud;
    auto verify = [&](int left, int top, int right, int bottom) {
        const auto* overlay = hud.Draw(metrics, 9999);
        Check(overlay && !overlay->Triangles.empty() && overlay->Triangles.size() < 512, "HUD size or cost");
        float x0 = float(right), y0 = float(bottom), x1 = float(left), y1 = float(top);
        for (const auto& t : overlay->Triangles) {
            for (auto p : {t.A, t.B, t.C}) {
                Check(p.X >= left && p.X <= right && p.Y >= top && p.Y <= bottom, "outside safe area");
                x0 = std::min(x0, p.X); x1 = std::max(x1, p.X);
                y0 = std::min(y0, p.Y); y1 = std::max(y1, p.Y);
            }
        }
        Check(right - x1 < x1 - x0 && y0 - top < y1 - y0, "HUD not aligned to upper right");
        return x1 - x0;
    };
    const auto base = verify(0, 0, 1280, 720);
    metrics.ContentRect.Position = {20, 30};
    metrics.SafeArea = {{60, 42}, {1200, 690}};
    metrics.RenderSize = {2560, 1440};
    Check(verify(80, 24, 2480, 1404) == base * 2, "DPI scale or safe area translation");
    metrics.RenderSize = {1280, 720};
    metrics.PixelRatio = 1.5f;
    Check(verify(40, 12, 1240, 702) > base, "logical display scale ignored");
    metrics.SafeArea = {{100, 80}, {160, 30}};
    Check(verify(80, 50, 240, 80) < base, "narrow safe area");
    metrics.SafeArea = {{1310, 30}, {100, 80}};
    Check(!hud.Draw(metrics, 30), "safe area outside viewport");
    metrics.RenderSize = {};
    Check(!hud.Draw(metrics, {}), "zero viewport");
}

void Waiting(RuntimeInputViewportMetrics metrics) {
    using Action = JoinWait::Action;
    MultiplayerHud hud, other;
    auto& wait = hud.Wait;
    auto now = JoinWait::Time{};
    auto key = [&](SDL_Scancode code, bool repeat = false, SDL_WindowID window = 7) {
        SDL_Event event{};
        event.type = SDL_EVENT_KEY_DOWN;
        event.key.windowID = window;
        event.key.scancode = code;
        event.key.repeat = repeat;
        return wait.HandleEvent(event, 7, metrics, now);
    };
    auto draw = [&]() {
        const auto* list = hud.Draw(metrics, {});
        Check(list && !list->Triangles.empty(), "missing wait HUD");
        return *list;
    };
    const auto normal = draw();
    wait.Update(now, 0);
    wait.Update(now += 14999ms, 0);
    Check(!wait.Visible() && key(SDL_SCANCODE_RETURN) == Action::None, "premature reminder");
    wait.Update(now, 3);
    wait.Update(now += 14s, 3);
    wait.Update(now, 2);
    Check(!wait.Visible(), "new progress did not postpone reminder");
    wait.Update(now += 1s, 3);
    Check(wait.Visible() && !other.Wait.Visible(), "deadline or per-client isolation");
    const auto prompt = draw();
    Check(!Same(normal, prompt) && prompt.Triangles.size() < 16384, "missing or oversized reminder");
    // Independent checks for all four labels, in physical pixels.
    auto ink = [&](int x, int y, int width, int height) {
        return std::ranges::count_if(prompt.Triangles, [&](const auto& triangle) {
            const auto p = triangle.A;
            return p.X >= x && p.X < x + width && p.Y >= y && p.Y < y + height;
        });
    };
    Check(ink(436, 284, 408, 36) > 40 && ink(436, 332, 408, 27) > 180 &&
          ink(604, 390, 128, 42) > 40 && ink(744, 390, 100, 42) > 20, "missing reminder text");
    hud.Reset();
    for (int i = 0; i < 1000; ++i) wait.Update(now += 1min, 3);
    wait.Update(now, 4);
    Check(wait.Visible() && Same(prompt, draw()), "idle, suspension or progress stacked/dismissed reminder");
    Check(key(SDL_SCANCODE_ESCAPE) == Action::None && key(SDL_SCANCODE_RETURN, true) == Action::None &&
          key(SDL_SCANCODE_SPACE, false, 8) == Action::None && wait.Visible(), "unintended keyboard choice");
    Check(key(SDL_SCANCODE_RETURN) == Action::Continue && !wait.Visible() && Same(normal, draw()),
        "default choice did not restore HUD");
    wait.Update(now += 14999ms, 4);
    Check(!wait.Visible(), "continue did not reset reminder");
    wait.Update(now += 1ms, 4);
    Check(wait.Visible() && key(SDL_SCANCODE_RIGHT) == Action::None && !Same(prompt, draw()),
        "missing focus indication");
    key(SDL_SCANCODE_LEFT);
    key(SDL_SCANCODE_TAB);
    Check(key(SDL_SCANCODE_SPACE) == Action::Exit && !wait.Visible() &&
        key(SDL_SCANCODE_RETURN) == Action::None, "explicit keyboard exit");
}

void WaitClicks(RuntimeInputViewportMetrics metrics) {
    using Action = JoinWait::Action;
    MultiplayerHud hud;
    auto& wait = hud.Wait;
    auto now = JoinWait::Time{};
    wait.Update(now, 0);
    wait.Update(now += 15s, 0);
    metrics.ContentRect.Position = {20, 30};
    metrics.SafeArea = {{60, 70}, {960, 540}};
    metrics.RenderSize = {2560, 1440};
    metrics.PixelRatio = 2.5f;
    const auto* overlay = hud.Draw(metrics, {});
    Check(overlay && overlay->Triangles.size() < 32768, "DPI reminder draw cost");
    for (const auto& t : overlay->Triangles)
        for (const auto p : {t.A, t.B, t.C})
            Check(p.X >= 80 && p.X <= 2000 && p.Y >= 80 && p.Y <= 1160, "prompt outside safe area");
    // Safe center (540,340), 1.25 logical pixels per UI unit.
    auto mouse = [&](SDL_EventType type, float x, Uint8 button = SDL_BUTTON_LEFT, SDL_MouseID id = 1) {
        SDL_Event e{};
        e.type = type;
        e.button.windowID = 7;
        e.button.which = id;
        e.button.button = button;
        e.button.x = x;
        e.button.y = 404;
        return wait.HandleEvent(e, 7, metrics, now);
    };
    constexpr auto down = SDL_EVENT_MOUSE_BUTTON_DOWN, up = SDL_EVENT_MOUSE_BUTTON_UP;
    constexpr float keep = 575, exit = 733;
    Check(mouse(up, exit) == Action::None && mouse(down, exit, SDL_BUTTON_RIGHT) == Action::None &&
          mouse(up, exit, SDL_BUTTON_RIGHT) == Action::None, "unpaired release or secondary click");
    mouse(down, 100);
    Check(mouse(up, exit) == Action::None, "outside click");
    mouse(down, keep);
    Check(mouse(up, exit) == Action::None, "drag between actions");
    mouse(down, exit);
    SDL_Event lost{};
    lost.type = SDL_EVENT_WINDOW_FOCUS_LOST;
    lost.window.windowID = 7;
    wait.HandleEvent(lost, 7, metrics, now);
    Check(mouse(up, exit) == Action::None, "lost focus retained pending click");
    mouse(down, keep);
    Check(mouse(up, keep, SDL_BUTTON_LEFT, 2) == Action::None && mouse(up, keep) == Action::Continue &&
          !wait.Visible(), "DPI continue click or mixed pointers");
    wait.Update(now += 15s, 0);
    mouse(down, exit);
    wait.Finish();
    Check(!wait.Visible() && mouse(up, exit) == Action::None, "late click survived admission");
    wait.Update(now, 0);
    wait.Update(now += 15s, 0);
    mouse(down, exit);
    Check(mouse(up, exit) == Action::Exit && !wait.Visible(), "DPI exit click");
}

#if defined(_WIN32) || defined(__APPLE__)
void Name(RuntimeInputViewportMetrics metrics) {
    MultiplayerHud hud;
    auto draw = [&]() -> const UIDebugDrawList& {
        const auto* result = hud.Draw(metrics, 14.2);
        Check(result && result->Triangles.size() < 4096, "name geometry budget");
        return *result;
    };
    const auto empty = draw();
    hud.SetServerName("局域网测试服");
    const auto lan = draw();
    Check(lan.Triangles.size() > empty.Triangles.size() + 40, "name not drawn");
    hud.Reset();
    Check(Same(lan, draw()), "name lost after suspension");
    hud.SetServerName("本地服务器");
    Check(!Same(lan, draw()), "name not updated");
    hud.SetServerName("127.0.0.1");
    Check(!Same(empty, draw()), "IP not drawn");
    hud.SetServerName(std::string(200, 'M'));
    metrics.SafeArea = {{7, 8}, {210, 90}};
    for (const auto& t : draw().Triangles)
        for (const auto p : {t.A, t.B, t.C})
            Check(p.X >= 7 && p.X <= 217 && p.Y >= 8 && p.Y <= 98, "long name escaped narrow area");
    hud.SetServerName({});
    metrics.SafeArea = {};
    Check(Same(empty, draw()), "old name visible after clearing");
}
#endif
}

int main() {
    try {
        RuntimeInputViewportMetrics metrics;
        metrics.ContentRect.Size = metrics.RenderSize = {1280, 720};
        FrameTiming();
        Samples(metrics);
        Placement(metrics);
        Waiting(metrics);
        WaitClicks(metrics);
#if defined(_WIN32) || defined(__APPLE__)
        Name(metrics);
#endif
        std::cout << "PASS multiplayer HUD timing, samples, placement, join reminder, keyboard and clicks\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
