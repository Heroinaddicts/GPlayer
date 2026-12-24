#pragma once
#include "Api/GameSproutHost/ClientHostApi.h"
#include "RuntimeRenderApi.h"
#include <chrono>

namespace GPlayer {
struct FramePlan {
    bool Advance;
    bool Visible;
    int Fps; // 0 uses the swapchain clock only.

    // A busy surface must not block a running multiplayer link. Only skip
    // when the host already owns the next wake-up, including after a miss.
    bool SkipBusySurface(bool replicated, GRuntime::PresentationMode mode) const {
        return replicated && Visible && Advance && Fps > 0 &&
            (mode == GRuntime::PresentationMode::Mailbox || mode == GRuntime::PresentationMode::Immediate);
    }
};

class FramePolicy final : public GameSproutHost::Application {
public:
    // Unknown keys are left for the other launch option parsers.
    bool Parse(std::string_view key, std::string_view value, std::string& error);
    GameSproutHost::FrameSettings GetSettings() const override { return _Settings; }
    bool SetRunInBackground(bool enabled) override;
    bool SetTargetFrameRate(int fps) override;
    bool SetBackgroundFrameRate(int fps) override;
    bool SetVSyncCount(int count) override;
    FramePlan Decide(bool focused, bool hidden, bool suspended, float refreshHz = 0) const;
    bool RequestWindowPerformance(bool multiplayer, const FramePlan& plan) const;

private:
    GameSproutHost::FrameSettings _Settings;
    bool _RunLocked = false, _TargetLocked = false, _BackgroundLocked = false, _VSyncLocked = false;
};

// The caller owns the window. Prefer a compositor-managed nonblocking
// presentation mode before permitting tearing, then keep the VSync default.
GRuntime::PresentationMode ChoosePresentation(GRuntime::IPresentationControl* control,
    bool vsync, std::string& diagnostic);

class FixedStepAccumulator {
public:
    static constexpr double StepSeconds = 1.0 / 60.0;
    struct Frame {
        float Elapsed;
        unsigned Steps;
        float Interpolation;
    };
    void Reset() { _Remainder = 0; }
    Frame Advance(double elapsed, double predictionRate = 1.0);

private:
    double _Remainder = 0;
};

class FrameSchedule {
public:
    using Time = std::chrono::steady_clock::time_point;
    // True means one presentation is due. The Player continues to service
    // events, the game link and fixed steps while waiting for lower rates.
    bool Begin(Time start, int fps);
    std::chrono::nanoseconds Remaining(Time now) const;

private:
    int _Fps = -1;
    Time _PresentAt{}, _WakeAt{};
};
}
