#pragma once

#include "JoinWait.h"
#include "RuntimeRenderApi.h"
#include <chrono>
#include <optional>
#include <string>
#include <string_view>

namespace GPlayer {
// Owned by one windowed test client. No scene objects, input or project assets.
class MultiplayerHud {
public:
    JoinWait Wait;
    void SetServerName(std::string_view utf8);
    void Presented(std::chrono::steady_clock::time_point now);
    void Reset();
    std::optional<double> FramesPerSecond() const { return _Fps; }

    // Borrowed until the next Draw. Pass nullopt for unknown or stale RTT.
    const GRuntime::UIDebugDrawList* Draw(const GRuntime::RuntimeInputViewportMetrics& metrics,
        std::optional<double> rttMs);

private:
    std::optional<std::chrono::steady_clock::time_point> _Start;
    unsigned _Intervals = 0;
    std::optional<double> _Fps;

    struct Layout {
        float X = 0, Y = 0, Scale = 0;
        float NameSpace = 0;
        bool Stacked = false;
        JoinWait::Layout Prompt;
        bool operator==(const Layout&) const = default;
    } _Last;
    std::string _ServerName;
    std::size_t _StaticTriangles = 0;
    int _FpsLabel = -1, _RttLabel = -1;
    JoinWait::Action _Highlight = JoinWait::Action::None;
    GRuntime::UIDebugDrawList _DrawList;
};
}
