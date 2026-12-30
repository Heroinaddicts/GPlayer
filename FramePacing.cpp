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

bool FramePolicy::SetFrameSmoothing(bool enabled) {
    if (std::this_thread::get_id() != _Owner) return false;
    if (_Smooth != enabled) {
        _Smooth = enabled;
        _Restart = true;
    }
    return true;
}

bool FramePolicy::GetFrameSmoothing() const {
    return std::this_thread::get_id() == _Owner && _Smooth;
}

FrameSmoother* FramePolicy::BeginSmoothingFrame(FrameSmoother& history) {
    // Latch before any callbacks. Even an off/on pair starts a fresh window.
    if (_Restart) {
        history.Reset();
        _Restart = false;
    }
    return _Smooth ? &history : nullptr;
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
    if (!advance || hidden) return {advance, false, PumpHz};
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
    const auto steps = static_cast<unsigned>(std::min(_MaxSteps, (_Remainder + tolerance) / StepSeconds));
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
        if (start >= _PresentAt + interval) {
            _PresentAt = start + interval;
            // Only a genuinely missed cycle renews the allowance. Changing
            // the cap, toggling smoothing or losing the surface cannot do so.
            _PhaseAdvances = 0;
        } else _PresentAt += interval;
    }
    // Round the link tick up to the clock's resolution. Two truncated
    // ticks would wake just before a 30 FPS deadline and run an extra update.
    constexpr auto linkTick = ceil<Time::duration>(duration<int, std::ratio<1, PumpHz>>{1});
    _WakeAt = std::min(_PresentAt, start + linkTick);
    return due;
}

std::chrono::nanoseconds FrameSchedule::Remaining(Time now) const {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::max(Time::duration::zero(), _WakeAt - now));
}

std::chrono::nanoseconds FrameSchedule::AdvanceWake(Time sample, float interpolation, Time end) {
    using namespace std::chrono;
    using Duration = Time::duration;
    // Keep higher display-only caps independent of the pump. At the pump
    // cadence, integral ratios have a common boundary on each slower cycle.
    // At 30 Hz simulation and 60 FPS, both alternating display slots have
    // the same phase modulo one display interval. Leave other ratios alone.
    if (_PhaseAdvances >= 9 || _Fps <= 0 || _SimulationHz <= 0 || _WakeAt != _PresentAt ||
        (_Fps != _SimulationHz && _Fps != PumpHz) ||
        (_Fps % _SimulationHz && _SimulationHz % _Fps)) return nanoseconds::zero();
    constexpr auto second = duration_cast<Duration>(seconds{1});
    const auto tick = second / std::max(_Fps, _SimulationHz);
    const auto shift = std::min(tick / 32, duration_cast<Duration>(microseconds{500}));
    if (shift <= Duration::zero() || sample > end || end >= _WakeAt || sample < _WakeAt - second / _Fps ||
        _WakeAt - end < ceil<Duration>(milliseconds{1}))
        return nanoseconds::zero();

    // Both terms are bounded by a fixed or display period. Subtract timestamps before adding
    // the remainder so even a large steady-clock epoch cannot overflow.
    const auto remainder = duration_cast<Duration>(duration<double>{double(interpolation) / _SimulationHz});
    const auto projected = (remainder + (_WakeAt - sample)) % tick;
    if (projected < tick * 3 / 4) return nanoseconds::zero();
    _PresentAt -= shift;
    _WakeAt = _PresentAt;
    ++_PhaseAdvances;
    return duration_cast<nanoseconds>(shift);
}

bool FrameSmoother::Configure(const FramePlan& plan, bool render, bool admitted, bool vsync,
    GRuntime::PresentationMode mode) {
    using Mode = GRuntime::PresentationMode;
    if (!plan.Visible || !plan.Advance || !render || !admitted || plan.Fps < PumpHz || vsync ||
        (mode != Mode::Mailbox && mode != Mode::Immediate)) {
        Reset();
        return false;
    }
    if (_Fps != plan.Fps || _Mode != mode) Reset();
    _Fps = plan.Fps;
    _Mode = mode;
    return true;
}

std::chrono::nanoseconds FrameSmoother::Decision::RequestAfter(Ns elapsed) const {
    // A preemption while calculating the request consumes the same budget.
    return elapsed >= Ns::zero() && Wait - elapsed > MinimumRequest ? Wait - elapsed : Ns::zero();
}

FrameSmoother::Decision FrameSmoother::BeforeRender(Time start, Time now, const FrameSchedule& schedule,
    bool supportsSubmissionTiming, bool focused) {
    using namespace std::chrono;
    Decision decision;
    _PhasePending = false;
    const auto interval = duration_cast<Ns>(seconds(1)) / _Fps;
    if (_Samples || _SubmissionSamples) {
        if (start < _Deadline) Reset();
        else if (start - _Deadline >= interval) {
            decision.MissedWake = duration_cast<Ns>(start - _Deadline);
            ResetHistory();
        }
    }
    _Start = start;
    _Ready = now;
    _Deadline = schedule.Deadline();
    _MixedCadence = schedule._SimulationHz < _Fps;
    const bool timed = supportsSubmissionTiming && _MixedCadence;
    if (timed != _TimedSubmission || (timed && focused != _Focused)) Reset();
    _TimedSubmission = timed;
    _Focused = focused;
    if (now < start) {
        Reset();
        return decision;
    }
    if (timed) {
        // Give phase correction an idle tail before timing submissions.
        // The renderer checks this absolute target after scene preparation.
        if (_SubmissionSamples >= SubmissionWarmup)
            decision.EarliestSubmit = _Deadline - ceil<Time::duration>(microseconds{1350});
        return decision;
    }
    const auto remaining = schedule.Remaining(now);
    if (remaining <= Ns::zero()) {
        ResetHistory();
        return decision;
    }
    if (_MixedCadence && _Samples >= 2) {
        // Display-only frames can be much cheaper. Align the end of the
        // work, excluding both waits, even if the tail differs by workload.
        const auto reserve = 2 * std::min(interval / 32, Ns{500000});
        const auto before = duration_cast<Ns>(now - start);
        const auto elapsed = interval - remaining;
        Ns peak{}, second{}, longestTail{}, shortestMatch = Ns::max(), longestMatch{};
        unsigned matches = 0, heavier = 0;
        for (std::size_t i = 0; i < std::min(_Samples, _Before.size()); ++i) {
            const auto work = _Before[i] + _Tail[i];
            second = std::max(second, std::min(peak, work));
            peak = std::max(peak, work);
            longestTail = std::max(longestTail, _Tail[i]);
            if (std::chrono::abs(_Before[i] - before) <= reserve) {
                shortestMatch = std::min(shortestMatch, _Tail[i]);
                longestMatch = std::max(longestMatch, _Tail[i]);
                ++matches;
            } else if (_Before[i] > elapsed + reserve) ++heavier;
        }
        // A recurring light update can also have a shorter draw. Require
        // repeated evidence of both loads, counting late wake-up as work,
        // before excluding the heavier frames from the full-tail reserve.
        const auto tail = matches >= 2 && heavier >= 2 ? longestMatch : longestTail;
        const auto target = std::min(peak, second + reserve) - (matches ? shortestMatch : longestTail);
        const auto limit = matches ? interval / 2 : reserve;
        const auto room = std::min({target - elapsed, remaining - tail - reserve, limit});
        if (room > MinimumRequest) decision.Wait = room;
    } else if (_Samples >= _Before.size()) {
        auto ordered = _Before;
        std::sort(ordered.begin(), ordered.end());
        const auto margin = std::min(interval / 32, Ns{500000});
        const auto target = std::min(ordered[4] + margin, ordered[7]);
        const auto tail = *std::max_element(_Tail.begin(), _Tail.end());
        // Use the anchored deadline, so a late wake already counts as work.
        const auto room = std::min({target - (interval - remaining), remaining - tail - margin, 2 * margin});
        if (room > MinimumRequest) decision.Wait = room;
    }
    return decision;
}

std::chrono::nanoseconds FrameSmoother::Finish(Time draw, Time end, std::uint32_t width, std::uint32_t height) {
    const auto overrun = end > _Deadline ? std::chrono::duration_cast<Ns>(end - _Deadline) : Ns::zero();
    if (_Ready < _Start || draw < _Ready || end < draw || !width || !height ||
        ((_Samples || _SubmissionSamples) && (width != _Width || height != _Height))) {
        Reset();
        return overrun;
    }
    _Width = width;
    _Height = height;
    if (_TimedSubmission) {
        // A successful frame counts even if the submission finished late.
        // Its wait must never train the fallback estimator.
        if (_SubmissionSamples < SubmissionWarmup) ++_SubmissionSamples;
    } else if (overrun > Ns::zero() && (!_MixedCadence || _Ready >= _Deadline)) {
        ResetHistory();
        return overrun;
    } else {
        _Before[_Samples % _Before.size()] = std::chrono::duration_cast<Ns>(_Ready - _Start);
        _Tail[_Samples % _Tail.size()] = std::chrono::duration_cast<Ns>(end - draw);
        ++_Samples;
    }
    _PhasePending = overrun == Ns::zero();
    return overrun;
}

std::chrono::nanoseconds FrameSmoother::AdvanceWake(FrameSchedule& schedule, Time sample, float interpolation,
    double predictionRate, Time end) {
    const bool wasUnitRate = _UnitRate;
    _UnitRate = predictionRate == 1.0 && interpolation >= 0 && interpolation <= 1 &&
        _Fps == schedule._Fps &&
        _Start <= sample && sample <= _Ready && _Ready <= end;
    if (!_PhasePending) return Ns::zero();
    _PhasePending = false;
    if (!wasUnitRate || !_UnitRate || schedule.Deadline() != _Deadline) return Ns::zero();
    const auto shift = schedule.AdvanceWake(sample, interpolation, end);
    if (_TimedSubmission && shift > Ns::zero()) _SubmissionSamples = 0;
    _Deadline = schedule.Deadline();
    return shift;
}
}
