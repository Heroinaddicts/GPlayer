#pragma once
#include "Api/GameSproutHost/ClientHostApi.h"
#include "RuntimeRenderApi.h"
#include <array>
#include <chrono>
#include <optional>
#include <thread>

namespace GPlayer {
// Event and link servicing between presentations is independent of simulation.
inline constexpr int PumpHz = 60;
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

class FrameSmoother;

class FramePolicy final : public GameSproutHost::Application, public GameSproutHost::IFramePacingControl {
public:
    // Unknown keys are left for the other launch option parsers.
    bool Parse(std::string_view key, std::string_view value, std::string& error);
    GameSproutHost::FrameSettings GetSettings() const override { return _Settings; }
    bool SetRunInBackground(bool enabled) override;
    bool SetTargetFrameRate(int fps) override;
    bool SetBackgroundFrameRate(int fps) override;
    bool SetVSyncCount(int count) override;
    bool SetFrameSmoothing(bool enabled) override;
    bool GetFrameSmoothing() const override;
    FrameSmoother* BeginSmoothingFrame(FrameSmoother& history);
    FramePlan Decide(bool focused, bool hidden, bool suspended, float refreshHz = 0) const;
    bool RequestWindowPerformance(bool multiplayer, const FramePlan& plan) const;

private:
    GameSproutHost::FrameSettings _Settings;
    bool _RunLocked = false, _TargetLocked = false, _BackgroundLocked = false, _VSyncLocked = false;
    std::thread::id _Owner = std::this_thread::get_id();
    bool _Smooth = false, _Restart = false;
};

// The caller owns the window. Prefer a compositor-managed nonblocking
// presentation mode before permitting tearing, then keep the VSync default.
GRuntime::PresentationMode ChoosePresentation(GRuntime::IPresentationControl* control,
    bool vsync, std::string& diagnostic);

class FixedStepAccumulator {
public:
    // Validated project rate, fixed for this execution. A 100 ms frame can
    // cross ceil(Hz / 10) boundaries including the previous partial step.
    explicit constexpr FixedStepAccumulator(std::uint32_t simulationHz)
        : StepSeconds(1.0 / simulationHz), _MaxSteps((simulationHz + 9) / 10) {}
    const double StepSeconds;
    struct Frame {
        float Elapsed;
        unsigned Steps;
        float Interpolation;
    };
    void Reset() { _Remainder = 0; }
    Frame Advance(double elapsed, double predictionRate = 1.0);

private:
    const double _MaxSteps;
    double _Remainder = 0;
};

class FrameSchedule {
public:
    using Time = std::chrono::steady_clock::time_point;
    explicit FrameSchedule(std::uint32_t simulationHz) : _SimulationHz(static_cast<int>(simulationHz)) {}
    // True means one presentation is due. The Player continues to service
    // events, the game link and fixed steps while waiting for lower rates.
    bool Begin(Time start, int fps);
    std::chrono::nanoseconds Remaining(Time now) const;
    Time Deadline() const { return _WakeAt; }

private:
    friend class FrameSmoother;
    std::chrono::nanoseconds AdvanceWake(Time sample, float interpolation, Time end);
    const int _SimulationHz;
    int _Fps = -1;
    unsigned _PhaseAdvances = 0;
    Time _PresentAt{}, _WakeAt{};
};

// Redistribute part of the existing software wait. Only FrameSchedule owns
// deadlines. All timestamps come from the caller, including actual wake-ups.
class FrameSmoother {
    using Time = FrameSchedule::Time;
    using Ns = std::chrono::nanoseconds;
    static constexpr Ns MinimumRequest = std::chrono::microseconds{175};
public:
    struct Decision {
        Ns Wait{}, MissedWake{};
        // Either wait before drawing, or pass one absolute target to the
        // renderer. No target is retained for the next frame.
        std::optional<Time> EarliestSubmit;
        Ns RequestAfter(Ns elapsed) const;
    };

    void Reset() { ResetHistory(); _SubmissionSamples = 0; }
    void InvalidateSubmission() { if (_TimedSubmission) Reset(); }
    bool Configure(const FramePlan& plan, bool render, bool admitted, bool vsync, GRuntime::PresentationMode mode);
    Decision BeforeRender(Time start, Time now, const FrameSchedule& schedule,
        bool supportsSubmissionTiming = false, bool focused = true);
    // Include the complete tail through EndFrame and the project tick.
    Ns Finish(Time draw, Time end, std::uint32_t width, std::uint32_t height);
    // Once per successful Finish, before querying the actual remaining wait.
    Ns AdvanceWake(FrameSchedule& schedule, Time sample, float interpolation, double predictionRate, Time end);

private:
    void ResetHistory() { _Samples = 0; _PhasePending = false; _UnitRate = false; }
    std::array<Ns, 8> _Before{}, _Tail{};
    std::size_t _Samples = 0;
    static constexpr unsigned SubmissionWarmup = 8;
    unsigned _SubmissionSamples = 0;
    bool _PhasePending = false, _UnitRate = false, _MixedCadence = false;
    bool _TimedSubmission = false, _Focused = false;
    Time _Start{}, _Ready{}, _Deadline{};
    int _Fps = 0;
    GRuntime::PresentationMode _Mode = GRuntime::PresentationMode::Unavailable;
    std::uint32_t _Width = 0, _Height = 0;
};
}
