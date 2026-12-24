#include "../FramePacing.h"
#if defined(_WIN32)
#include "../Platforms/Windows/WindowPower.h"
#endif
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace GPlayer;
using namespace GRuntime;
using namespace std::chrono_literals;

void Check(bool passed, const char* reason) {
    if (!passed) throw std::runtime_error(reason);
}

void Options() {
    FramePolicy policy;
    std::string error;
    Check(!policy.Parse("--host", "x", error) && error.empty(), "Captured an unrelated option");
    Check(policy.Parse("--target-fps", "60", error) && policy.Parse("--background-fps", "-1", error) &&
        policy.Parse("--run-in-background", "1", error) && policy.Parse("--vsync", "0", error), "Valid settings");
    GameSproutHost::Application& app = policy;
    Check(!app.SetTargetFrameRate(120) && !app.SetBackgroundFrameRate(30) && !app.SetRunInBackground(false)
        && !app.SetVSyncCount(1), "Script overrode explicit client settings");
    Check(policy.Decide(true, false, false).Fps == 60 && policy.Decide(false, false, false).Fps == 60,
        "Focus changed the inherited target");
    const auto request = [&](bool multiplayer, bool focus, bool hidden, bool suspended) {
        return policy.RequestWindowPerformance(multiplayer, policy.Decide(focus, hidden, suspended));
    };
    for (bool focused : {false, true, false}) {
        Check(request(true, focused, false, false) && !request(false, focused, false, false) &&
            !request(true, focused, true, false) && !request(true, focused, false, true),
            "Matching visible clients must retain the same hint across focus changes");
    }
    FramePolicy separate;
    Check(separate.Parse("--target-fps", "60", error) && separate.Parse("--background-fps", "30", error) &&
        separate.Parse("--run-in-background", "1", error) && separate.Parse("--vsync", "0", error) &&
        !separate.RequestWindowPerformance(true, separate.Decide(false, false, false)) &&
        !separate.RequestWindowPerformance(true, separate.Decide(true, false, false)), "Explicit cap requested HighQoS");
    Check(!policy.Parse("--target-fps", "120", error) && !error.empty(), "Duplicate option");
    for (auto [key, value] : {std::pair{"--target-fps", "-1"}, {"--background-fps", "0"},
             {"--target-fps", "361"}, {"--background-fps", "361"}, {"--run-in-background", "true"},
             {"--vsync", "2"}, {"--target-fps", "60 "}, {"--vsync", ""}}) {
        FramePolicy bad;
        error.clear();
        Check(!bad.Parse(key, value, error) && !error.empty(), "Accepted invalid frame setting");
    }
}

void ExplicitMatchingRate() {
    for (const char* vsync : {"0", "1"}) {
        FramePolicy policy;
        std::string error;
        Check(policy.Parse("--target-fps", "60", error) && policy.Parse("--background-fps", "60", error) &&
            policy.Parse("--run-in-background", "1", error) && policy.Parse("--vsync", vsync, error), "Explicit 60/60");
        for (const bool focused : {true, false, true}) {
            const auto plan = policy.Decide(focused, false, false);
            Check(policy.RequestWindowPerformance(true, plan), "Explicit 60/60 lost the performance hint");
            Check(!policy.RequestWindowPerformance(false, plan) &&
                !policy.RequestWindowPerformance(true, policy.Decide(focused, true, false)) &&
                !policy.RequestWindowPerformance(true, policy.Decide(focused, false, true)), "Hint leaked out of scope");
        }
        const bool sync = policy.GetSettings().VSyncCount != 0;
        for (float refresh : {59.94f, 60.f, 120.f, 0.f, 144.f, 60.f}) {
            Check(policy.Decide(true, false, false, refresh).Fps == (sync ? 0 : 60), "Foreground VSync policy changed");
            const auto background = policy.Decide(false, false, false, refresh);
            const int expected = sync && refresh > 0 && refresh <= 60 ? 0 : 60;
            Check(background.Fps == expected, "Explicit cap ignored or double-paced on a synchronized display");
        }
    }
    FramePolicy capped;
    Check(capped.SetBackgroundFrameRate(30) && capped.Decide(false, false, false, 60.f).Fps == 30 &&
        capped.SetBackgroundFrameRate(-1) && capped.Decide(false, false, false, 120.f).Fps == 0,
        "Lost the distinction between an explicit lower cap and following the display");
}

void Focus() {
    FramePolicy p;
    const auto defaults = p.GetSettings();
    Check(defaults.VSyncCount == 1 && defaults.RunInBackground && defaults.TargetFrameRate == 60 &&
        defaults.BackgroundFrameRate == -1 && p.Decide(false, false, false).Fps == 0,
        "Default Player settings or VSync wait changed");
    Check(!p.Decide(false, true, false).Visible && p.Decide(false, false, false).Visible &&
        p.Decide(false, false, false).Advance, "Default window failed to resume visible background playback");
    Check(!p.SetTargetFrameRate(0) && !p.SetBackgroundFrameRate(-2) && !p.SetVSyncCount(2), "Bad setting");
    Check(p.SetVSyncCount(0) && p.SetTargetFrameRate(120) && p.SetBackgroundFrameRate(30), "Script settings");
    auto fg = p.Decide(true, false, false);
    auto bg = p.Decide(false, false, false);
    Check(fg.Advance && fg.Visible && fg.Fps == 120 && bg.Advance && bg.Visible && bg.Fps == 30,
        "Visible focus transition");
    auto hidden = p.Decide(false, true, false);
    Check(hidden.Advance && !hidden.Visible, "Minimized window rendered");
    Check(!p.Decide(true, false, true).Advance, "OS lifecycle suspension bypassed");
    Check(p.SetRunInBackground(false) && !p.Decide(false, false, false).Advance &&
        !p.Decide(true, true, false).Advance && p.Decide(true, false, false).Advance, "Pause/resume policy");
    Check(p.SetRunInBackground(true) && p.SetBackgroundFrameRate(-1) && p.Decide(false, false, false).Fps == 120,
        "Background no longer tracks foreground");
    Check(!p.RequestWindowPerformance(true, p.Decide(false, false, false)) &&
        !p.RequestWindowPerformance(true, p.Decide(true, false, false)), "Script implicitly changed process QoS");
}

#if defined(_WIN32)
void PowerHints() {
    constexpr auto timer = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
    constexpr auto speed = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    struct FakePower {
        PROCESS_POWER_THROTTLING_STATE Current{PROCESS_POWER_THROTTLING_CURRENT_VERSION, timer, timer};
        int Reads = 0, Writes = 0;
        bool Fail = false;
        bool Read(PROCESS_POWER_THROTTLING_STATE& state) { ++Reads; state = Current; return true; }
        bool Write(PROCESS_POWER_THROTTLING_STATE state) {
            ++Writes;
            if (Fail) return false;
            Current = state;
            return true;
        }
    } power;
    using Change = WindowPowerChange;
    {
        WindowPowerGuard guard(power);
        Check(guard.Update(false) == Change::None && !power.Reads, "Read policy on normal launch");
        Check(guard.Update(true) == Change::Applied && power.Current.ControlMask == (speed | timer) &&
            power.Current.StateMask == timer, "Timer policy was changed");
        Check(guard.Update(true) == Change::None && power.Reads == 1 && power.Writes == 1, "Polled every frame");
        power.Current.StateMask = 0;
        Check(guard.Update(false) == Change::Restored && power.Current.ControlMask == timer &&
            !power.Current.StateMask, "Restore clobbered an independent timer setting");
        power.Current.ControlMask = speed;
        Check(guard.Update(true) == Change::ExistingHigh && guard.Update(false) == Change::None, "Inherited HighQoS");
        power.Current.StateMask = speed;
        Check(guard.Update(true) == Change::ExistingEco && guard.Update(false) == Change::None &&
            power.Writes == 2, "Explicit EcoQoS overwritten");
        power.Current.ControlMask = power.Current.StateMask = 0;
        power.Fail = true;
        Check(guard.Update(true) == Change::Failed && guard.Update(true) == Change::None &&
            guard.Update(false) == Change::None && power.Writes == 3, "Retried failure every frame");
        power.Fail = false;
        Check(guard.Update(true) == Change::Applied, "Could not reapply after restore");
        power.Current.StateMask = speed;
        Check(guard.Update(false) == Change::Superseded && power.Current.StateMask == speed,
            "Restore overrode another owner's change");
        power.Current.ControlMask = power.Current.StateMask = 0;
        Check(guard.Update(true) == Change::Applied, "Last transition");
    }
    Check(!power.Current.ControlMask && !power.Current.StateMask, "Guard did not restore on exit");
}
#endif

struct Surface final : IPresentationControl {
    PresentationMode Mode = PresentationMode::VSync;
    bool Mailbox = false, Immediate = false;
    int Changes = 0;
    bool SupportsPresentationMode(PresentationMode mode) const override {
        return mode == PresentationMode::VSync || (Mailbox && mode == PresentationMode::Mailbox) ||
            (Immediate && mode == PresentationMode::Immediate);
    }
    PresentationMode GetPresentationMode() const override { return Mode; }
    bool SetPresentationMode(PresentationMode mode, std::string&) override {
        ++Changes;
        if (!SupportsPresentationMode(mode)) return false;
        Mode = mode;
        return true;
    }
};

void Presentation() {
    Surface surface;
    std::string error;
    Check(ChoosePresentation(&surface, false, error) == PresentationMode::VSync && !surface.Changes, "VSync fallback");
    surface.Immediate = true;
    Check(ChoosePresentation(&surface, false, error) == PresentationMode::Immediate, "Immediate fallback");
    surface.Mailbox = true;
    Check(ChoosePresentation(&surface, false, error) == PresentationMode::Mailbox, "Mailbox preference");
    Check(ChoosePresentation(&surface, false, error) == PresentationMode::Mailbox && surface.Changes == 2, "Changed unnecessarily");
    Check(ChoosePresentation(&surface, true, error) == PresentationMode::VSync, "Restore VSync");
    Check(ChoosePresentation(nullptr, false, error) == PresentationMode::VSync, "Missing optional extension");
}

void PredictionSteps() {
    constexpr double step = FixedStepAccumulator::StepSeconds;
    static_assert(step == 1.0 / 60.0);
    FixedStepAccumulator clock;
    // Same five seconds of wall time, irrespective of the presentation rate.
    for (int fps : {60, 20, 120}) {
        clock.Reset();
        for (int hz : {60, 50, 40, 60}) {
            unsigned steps = 0;
            for (int i = 0; i < 5 * fps; ++i) {
                const auto frame = clock.Advance(1.0 / fps, hz / 60.0);
                Check(frame.Elapsed == static_cast<float>(1.0 / fps), "Prediction scaled the frame delta");
                Check(frame.Steps <= 6 && frame.Interpolation >= 0 && frame.Interpolation <= 1, "Frame bounds");
                steps += frame.Steps;
                Check(std::abs(steps + double(frame.Interpolation) - (i + 1.0) * hz / fps) < 1e-5,
                    "Prediction lost fractional steps or replayed a backlog");
            }
            Check(steps == 5u * hz, "Wrong number of prediction steps over five seconds");
        }
    }

    clock.Reset();
    const auto slow = clock.Advance(1., 40. / 60.);
    Check(slow.Elapsed == .1f && slow.Steps == 4, "Clamp elapsed time before scaling prediction");
    Check(clock.Advance(1.).Steps == 6, "Default frame catch-up limit");
    Check(clock.Advance(0.).Steps == 0, "Deferred work after a stalled frame");
    clock.Reset();
    for (double invalid : {0., -1., 1.1, std::numeric_limits<double>::quiet_NaN()}) {
        const auto frame = clock.Advance(step, invalid);
        Check(frame.Steps == 1 && frame.Interpolation == 0, "Invalid prediction rate poisoned the clock");
    }

    Check(clock.Advance(step, .5).Interpolation == .5f, "Lost partial step");
    Check(clock.Advance(step * .5).Steps == 1, "Rate change discarded the prior fractional step");
    clock.Advance(step, .5);
    clock.Reset(); // Paused or awaiting admission.
    Check(clock.Advance(step * .5).Steps == 0, "Resumed with a partial step from before the pause");
    FixedStepAccumulator nextSession;
    Check(nextSession.Advance(step).Steps == 1 && nextSession.Advance(0).Interpolation == 0,
        "A new session inherited timing from the last session");
}

void PredictionBetweenPresents() {
    const FrameSchedule::Time start{};
    // A headless client wakes at 60 Hz. A capped window pumps the link
    // between presentations. Neither path waits for a render to predict.
    for (const auto plan : {FramePlan{true, false, 60}, FramePlan{true, true, 15}}) {
        FixedStepAccumulator simulation;
        FrameSchedule schedule;
        auto now = start;
        unsigned steps = 0, skippedSteps = 0;
        for (int i = 0; i < 400 && now < start + 5s; ++i) {
            const bool render = schedule.Begin(now, plan.Fps) && plan.Visible;
            const auto next = std::min(now + schedule.Remaining(now), start + 5s);
            const auto frame = simulation.Advance(std::chrono::duration<double>(next - now).count(), 40. / 60.);
            steps += frame.Steps;
            if (!render) skippedSteps += frame.Steps;
            now = next;
        }
        Check(steps == 200 && skippedSteps > 0 && (plan.Visible || skippedSteps == steps),
            "Non-rendered frames lost prediction time");
    }
}

void Scheduling() {
    FrameSchedule timer;
    const FrameSchedule::Time first{};
    Check(timer.Begin(first, 60), "First frame not due");
    auto wait = timer.Remaining(first + 10ms);
    Check(wait > 6ms && wait < 7ms && timer.Remaining(first + 20ms) == 0ns, "Work budget ignored");
    Check(timer.Begin(first + 20ms, 60) && timer.Remaining(first + 21ms) < 13ms, "Late wake drift");
    Check(timer.Begin(first + 1s, 60) && timer.Remaining(first + 1s) > 16ms, "Replayed late deadlines");
    Check(timer.Begin(first + 2s, 0) && timer.Remaining(first + 2s) == 0ns, "Waited twice for VSync");
    for (int fps : {1, 15, 29, 30, 59, 60, 120, 360}) {
        FrameSchedule schedule;
        auto now = first;
        int presented = 0, pumped = 0;
        while (now < first + 1s - 1us) {
            if (schedule.Begin(now, fps)) ++presented;
            ++pumped;
            auto delay = schedule.Remaining(now);
            Check(delay > 0ns && delay < 17ms && pumped < 400, "Starved link or busy spin");
            now += delay;
        }
        Check(presented == fps && pumped >= 60, "Update count leaked into presentation rate");
    }
}

void BusyWindow() {
    const FramePlan capped{true, true, 60};
    for (const auto mode : {PresentationMode::Mailbox, PresentationMode::Immediate}) {
        Check(capped.SkipBusySurface(true, mode), "Visible replicated simulation waited for a busy surface");
        Check(!capped.SkipBusySurface(false, mode) &&
              !FramePlan{true, true, 0}.SkipBusySurface(true, mode) &&
              !FramePlan{false, true, 60}.SkipBusySurface(true, mode) &&
              !FramePlan{true, false, 60}.SkipBusySurface(true, mode),
              "Nonblocking policy escaped a running, paced multiplayer window");
    }
    Check(!capped.SkipBusySurface(true, PresentationMode::VSync) &&
          !capped.SkipBusySurface(true, PresentationMode::Unavailable), "Lost swapchain pacing");

    // A miss consumes a scheduled opportunity, not another game step or
    // a presentation. Keep pumping at 60 Hz under a lower presentation cap.
    const FramePlan background{true, true, 15};
    FrameSchedule schedule;
    FixedStepAccumulator simulation;
    auto now = FrameSchedule::Time{};
    unsigned frames = 0, polls = 0, draws = 0, steps = 0;
    while (now < FrameSchedule::Time{} + 1s - 1us) {
        ++polls;
        if (schedule.Begin(now, background.Fps)) {
            ++draws;
            if (draws > 10 || !background.SkipBusySurface(true, PresentationMode::Mailbox)) ++frames;
        }
        const auto elapsed = schedule.Remaining(now);
        Check(elapsed > 0ns && elapsed <= 17ms && polls < 80, "Missed surface busy loop");
        now += elapsed;
        steps += simulation.Advance(std::chrono::duration<double>(elapsed).count()).Steps;
    }
    Check(polls >= 60 && draws == 15 && frames == 5 && (steps == 59 || steps == 60),
          "Busy surface changed timeout, presentation or simulation cadence");
}
}

int main() {
    try {
        Options();
        ExplicitMatchingRate();
        Focus();
        Presentation();
        Scheduling();
        BusyWindow();
        PredictionSteps();
        PredictionBetweenPresents();
#if defined(_WIN32)
        PowerHints();
#endif
        std::cout << "PASS launch overrides, focus, present modes, independent update and render cadence\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
