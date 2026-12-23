#include "FramePacing.h"
#include <algorithm>
#include <charconv>
#include <limits>

namespace GPlayer {
bool FramePolicy::SetRunInBackground(bool enabled) {
    if (_RunLocked) return false;
    _Settings.RunInBackground = enabled;
    return true;
}

bool FramePolicy::SetTargetFrameRate(int fps) {
    if (_TargetLocked || fps < 1 || fps > 360) return false;
    _Settings.TargetFrameRate = fps;
    return true;
}

bool FramePolicy::SetBackgroundFrameRate(int fps) {
    if (_BackgroundLocked || (fps != -1 && (fps < 1 || fps > 360))) return false;
    _Settings.BackgroundFrameRate = fps;
    return true;
}

bool FramePolicy::SetVSyncCount(int count) {
    if (_VSyncLocked || (count != 0 && count != 1)) return false;
    _Settings.VSyncCount = count;
    return true;
}

bool FramePolicy::Parse(std::string_view key, std::string_view value, std::string& error) {
    if (key != "--target-fps" && key != "--background-fps" && key != "--run-in-background" && key != "--vsync")
        return false;
    int number = 0;
    if (!value.empty()) {
        const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
        if (result.ec == std::errc{} && result.ptr == value.data() + value.size()) {
            if (key == "--target-fps" && SetTargetFrameRate(number)) return _TargetLocked = true;
            if (key == "--background-fps" && SetBackgroundFrameRate(number)) return _BackgroundLocked = true;
            if (key == "--vsync" && (value == "0" || value == "1") && SetVSyncCount(number)) return _VSyncLocked = true;
            if (key == "--run-in-background" && (value == "0" || value == "1") && SetRunInBackground(number != 0))
                return _RunLocked = true;
        }
    }
    error = "Missing, invalid or duplicate Player argument: " + std::string(key);
    return false;
}

FramePlan FramePolicy::Decide(bool focused, bool hidden, bool suspended, float refreshHz) const {
    const bool active = focused && !hidden;
    const bool advance = !suspended && (active || _Settings.RunInBackground);
    if (!advance || hidden) return {advance, false, 60};
    const int limit = !active ? _Settings.BackgroundFrameRate : -1;
    // A 60 FPS cap adds no restriction to a 59.94/60 Hz synchronized window.
    // Retain an explicit background cap on faster displays and if Hz is unknown.
    const bool extraLimit = limit > 0 && !(_Settings.VSyncCount && refreshHz > 0 && refreshHz <= limit);
    const int fps = extraLimit ? limit : (_Settings.VSyncCount ? 0 : _Settings.TargetFrameRate);
    return {true, true, fps};
}

bool FramePolicy::RequestWindowPerformance(bool multiplayer, const FramePlan& plan) const {
    // SDL keyboard focus can differ from the OS scheduling classification.
    // All visible clients with the same explicit pacing policy share one hint.
    return multiplayer && plan.Visible && plan.Advance && _RunLocked && _BackgroundLocked && _TargetLocked &&
        _VSyncLocked && _Settings.RunInBackground && (_Settings.BackgroundFrameRate == -1 ||
        _Settings.BackgroundFrameRate == _Settings.TargetFrameRate);
}

GRuntime::PresentationMode ChoosePresentation(GRuntime::IPresentationControl* control,
    bool vsync, std::string& diagnostic) {
    using Mode = GRuntime::PresentationMode;
    diagnostic.clear();
    if (!control) return Mode::VSync;
    for (const auto mode : {Mode::Mailbox, Mode::Immediate, Mode::VSync}) {
        if (vsync && mode != Mode::VSync) continue;
        if (control->GetPresentationMode() == mode) return mode;
        if (!control->SupportsPresentationMode(mode)) continue;
        std::string error;
        if (control->SetPresentationMode(mode, error) && control->GetPresentationMode() == mode) return mode;
        diagnostic = error.empty() ? "Failed to change the window presentation mode" : error;
    }
    return control->GetPresentationMode();
}

FixedStepAccumulator::Frame FixedStepAccumulator::Advance(double elapsed, double predictionRate) {
    elapsed = std::clamp(elapsed, 0.0, 0.1);
    if (!(predictionRate > 0 && predictionRate <= 1)) predictionRate = 1;
    // Only new fixed-step time follows the server. The frame delta, step
    // duration and any partial step already earned keep their original units.
    _Remainder += elapsed * predictionRate;
    // A fractional rate can leave a complete step a few ulps short.
    const double tolerance = predictionRate < 1 ? std::numeric_limits<double>::epsilon() : 0.0;
    const auto steps = static_cast<unsigned>(std::min(6.0, (_Remainder + tolerance) / StepSeconds));
    _Remainder = std::max(0.0, _Remainder - steps * StepSeconds);
    return {static_cast<float>(elapsed), steps, static_cast<float>(std::clamp(_Remainder / StepSeconds, 0.0, 1.0))};
}

bool FrameSchedule::Begin(Time start, int fps) {
    using namespace std::chrono;
    if (_Fps != fps) {
        _Fps = fps;
        _PresentAt = start;
    }
    if (!fps) {
        _WakeAt = start;
        return true;
    }
    const auto interval = duration_cast<Time::duration>(seconds(1)) / fps;
    const bool due = start >= _PresentAt;
    if (due) {
        // Anchor to the previous deadline to absorb small timer overshoots.
        // Abandon a missed interval instead of rendering catch-up frames.
        _PresentAt = start >= _PresentAt + interval ? start + interval : _PresentAt + interval;
    }
    _WakeAt = std::min(_PresentAt, start + duration_cast<Time::duration>(seconds(1)) / 60);
    return due;
}

std::chrono::nanoseconds FrameSchedule::Remaining(Time now) const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::max(Time::duration::zero(), _WakeAt - now));
}
}
