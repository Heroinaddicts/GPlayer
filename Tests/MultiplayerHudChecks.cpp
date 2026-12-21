#include "../Client/MultiplayerHud.h"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace std::chrono_literals;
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
#if defined(_WIN32) || defined(__APPLE__)
        Name(metrics);
#endif
        std::cout << "PASS multiplayer HUD timing, samples, reset, scale, placement\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "FAIL " << e.what() << '\n';
        return 1;
    }
}
