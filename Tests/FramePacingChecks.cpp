#include "../FramePacing.h"
#if defined(_WIN32)
#include "../Platforms/Windows/WindowPower.h"
#endif
#include <algorithm>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {
using namespace GPlayer;
using namespace GRuntime;
using namespace std::chrono_literals;

void Check(bool passed, const char* reason) {
    if (!passed) throw std::runtime_error(reason);
}

void SmoothingService() {
    struct BasicWindow final : GameSproutHost::Application {
        GameSproutHost::FrameSettings GetSettings() const override { return {}; }
        bool SetRunInBackground(bool) override { return false; }
        bool SetTargetFrameRate(int) override { return false; }
        bool SetBackgroundFrameRate(int) override { return false; }
        bool SetVSyncCount(int) override { return false; }
    } basic;
    const auto find = [](GameSproutHost::Application* app) {
        return dynamic_cast<GameSproutHost::IFramePacingControl*>(app);
    };
    Check(!find(GameSproutHost::Application::Find(nullptr)) && !find(&basic), "Required a pacing extension");
    FramePolicy window, other;
    FrameSmoother history;
    auto* control = find(&window);
    Check(control && !control->GetFrameSmoothing() && !window.BeginSmoothingFrame(history),
        "Smoothing missing or enabled by default");
    Check(control->SetFrameSmoothing(true) && control->GetFrameSmoothing() && !other.GetFrameSmoothing(),
        "Request leaked across windows");
    bool read = true, wrote = true;
    std::thread worker([&] {
        read = control->GetFrameSmoothing();
        wrote = control->SetFrameSmoothing(false);
    });
    worker.join();
    Check(!read && !wrote && control->GetFrameSmoothing(), "Foreign thread read or changed the request");
    auto* current = window.BeginSmoothingFrame(history);
    Check(current == &history && control->SetFrameSmoothing(false) && !control->GetFrameSmoothing() &&
        !window.BeginSmoothingFrame(history), "Failed to latch request at the next frame boundary");
    Check(window.GetSettings().VSyncCount == 1 && window.GetSettings().TargetFrameRate == 60,
        "Smoothing modified a window setting");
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
    constexpr double step = FixedStepAccumulator(60).StepSeconds;
    static_assert(step == 1.0 / 60.0);
    FixedStepAccumulator clock{60};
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
    FixedStepAccumulator nextSession{60};
    Check(nextSession.Advance(step).Steps == 1 && nextSession.Advance(0).Interpolation == 0,
        "A new session inherited timing from the last session");
}

void ProjectSimulationRates() {
    for (unsigned hz = 15; hz <= 120; ++hz) {
        FixedStepAccumulator simulation(hz);
        Check(simulation.StepSeconds == 1. / hz, "Wrong fixed dt for the project");
        unsigned total = 0;
        double earned = 0;
        for (int i = 0; i < 600; ++i) {
            const auto rate = i < 240 || i >= 480 ? 1. : 5. / 6.;
            const auto frame = simulation.Advance(1. / 60., rate);
            earned += rate * hz / 60.;
            total += frame.Steps;
            Check(frame.Elapsed == static_cast<float>(1. / 60.) &&
                std::abs(total + double(frame.Interpolation) - earned) < 1e-5,
                "Project rate scaled display time or discarded fractional prediction");
            if (hz == 30 && i < 240)
                Check(frame.Steps == unsigned(i % 2) && frame.Interpolation == (i % 2 ? 0.f : .5f),
                    "30 Hz prediction did not alternate on a 60 FPS display");
        }
        simulation.Reset();
        Check(simulation.Advance(.75 / hz).Steps == 0, "Pause retained old project phase");
        const auto stalled = simulation.Advance(.6);
        Check(stalled.Elapsed == .1f && stalled.Steps == unsigned(std::floor(.75 + .1 * hz)) &&
            std::abs(stalled.Steps + double(stalled.Interpolation) - (.75 + .1 * hz)) < 1e-6 &&
            !simulation.Advance(0).Steps, "100 ms catch-up lost time or left a backlog");
    }
}

void PredictionBetweenPresents() {
    const FrameSchedule::Time start{};
    // A headless client wakes at 60 Hz. A capped window pumps the link
    // between presentations. Neither path waits for a render to predict.
    for (const auto plan : {FramePlan{true, false, 60}, FramePlan{true, true, 15}}) {
        FixedStepAccumulator simulation{60};
        FrameSchedule schedule{60};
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
    FrameSchedule timer{60};
    const FrameSchedule::Time first{};
    Check(timer.Begin(first, 60), "First frame not due");
    auto wait = timer.Remaining(first + 10ms);
    Check(wait > 6ms && wait < 7ms && timer.Remaining(first + 20ms) == 0ns, "Work budget ignored");
    Check(timer.Begin(first + 20ms, 60) && timer.Remaining(first + 21ms) < 13ms, "Late wake drift");
    Check(timer.Begin(first + 1s, 60) && timer.Remaining(first + 1s) > 16ms, "Replayed late deadlines");
    Check(timer.Begin(first + 2s, 0) && timer.Remaining(first + 2s) == 0ns, "Waited twice for VSync");
    for (int fps : {1, 15, 29, 30, 59, 60, 120, 360}) {
        FrameSchedule schedule{60};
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
        if (60 % fps == 0)
            Check(pumped == 60, "Rounded link tick triggered an extra update just before presentation");
    }
}

// Virtual time only. Before includes polling, receive, update and input send.
// Tail includes rendering, EndFrame and the project tick. Oversleep is real
// elapsed time in the model, never added to the next software deadline.
struct SmoothingRun {
    using Ns = std::chrono::nanoseconds;
    FramePolicy Policy;
    FrameSchedule Schedule;
    FrameSmoother History;
    FrameSchedule::Time Now{};
    PresentationMode Mode = PresentationMode::Mailbox;
    bool SupportsTiming = false, Focused = true;
    Ns TailWait{}, Overrun{};

    explicit SmoothingRun(unsigned simulationHz = 60) : Schedule(simulationHz) {
        Check(Policy.SetVSyncCount(0) && Policy.SetFrameSmoothing(true), "Cannot request software pacing");
    }

    FrameSmoother::Decision Step(Ns before, Ns tail = 6ms, Ns oversleep = 0ns, unsigned width = 1280) {
        auto* active = Policy.BeginSmoothingFrame(History);
        const auto plan = Policy.Decide(Focused, false, false);
        const bool due = Schedule.Begin(Now, plan.Fps);
        Check(active && active->Configure(plan, due, true, false, Mode), "Lost an eligible presentation");
        const auto deadline = Schedule.Deadline();
        const auto decision = active->BeforeRender(Now, Now + before, Schedule, SupportsTiming, Focused);
        const auto draw = Now + before + decision.RequestAfter(0ns) + oversleep;
        const auto end = draw + tail;
        Overrun = active->Finish(draw, end, width, 720);
        TailWait = Schedule.Remaining(end);
        Now = end + TailWait;
        Check(Schedule.Deadline() == deadline && Now == std::max(end, deadline),
            "Smoothing changed the deadline or waited twice");
        return decision;
    }

    void Warm() {
        for (int i = 0; i < 8; ++i)
            Check(Step(6ms).Wait == 0ns, "Waited before collecting eight successful frames");
    }
};

void SmoothingBudget() {
    SmoothingRun run;
    run.Warm();
    Check(run.Step(6ms).Wait == 0ns, "Stable workload gained a wait");
    Check(run.Policy.SetFrameSmoothing(true), "Repeated request failed");
    const auto early = run.Step(4ms);
    const auto interval = std::chrono::duration_cast<SmoothingRun::Ns>(1s) / 60;
    Check(early.Wait == 1ms && run.TailWait == interval - 11ms, "Did not borrow exactly 1 ms from the tail");
    Check(early.RequestAfter(100us) == 900us && early.RequestAfter(825us) == 0ns &&
        early.RequestAfter(2ms) == 0ns && early.RequestAfter(-1us) == 0ns, "Used a stale wait after preemption");
    run.Now += 1500us;
    Check(run.Step(4ms).Wait == 500us, "Ignored previous wake-up overshoot");

    SmoothingRun fast;
    Check(fast.Policy.SetTargetFrameRate(120), "Cannot test the shorter software interval");
    for (int i = 0; i < 8; ++i) fast.Step(3ms, 2ms);
    const auto fastInterval = std::chrono::duration_cast<SmoothingRun::Ns>(1s) / 120;
    Check(fast.Step(1ms, 2ms).Wait == 2 * (fastInterval / 32), "Shorter interval kept the 60 Hz wait limit");

    SmoothingRun spike;
    for (int i = 0; i < 8; ++i) spike.Step(i == 7 ? 7ms : 4ms);
    Check(spike.Step(4325us).Wait == 0ns && spike.Step(4ms).Wait == 500us,
        "Followed an outlier or requested a wait of 175 us or less");

    SmoothingRun heavy;
    for (int i = 0; i < 7; ++i) heavy.Step(6ms);
    const auto completeTail = 6ms + 700us + 5ms; // Draw, EndFrame, project tick.
    heavy.Step(4ms, completeTail);
    Check(heavy.Step(4ms).Wait == interval - 4ms - completeTail - 500us,
        "Did not reserve the longest tail plus margin");
    Check(heavy.Step(4500us).Wait == 0ns && heavy.Step(20ms).Wait == 0ns && heavy.TailWait == 0ns,
        "Waited without budget");

    SmoothingRun late;
    late.Warm();
    Check(late.Step(4ms, 6ms, 7ms).Wait == 1ms && late.TailWait == 0ns && late.Overrun == 18ms - interval,
        "Timer overshoot was hidden or followed by another wait");
    Check(late.Step(2ms).Wait == 0ns, "Overrun kept stale history");
    SmoothingRun stalled;
    stalled.Warm();
    stalled.Now += 20ms;
    const auto resumed = stalled.Step(4ms);
    Check(resumed.Wait == 0ns && resumed.MissedWake == 20ms, "Reused history after missing a full interval");
}

void MixedCadence() {
    using Ns = SmoothingRun::Ns;
    for (const auto& [hz, fps] : {std::pair{30u, 60}, {25u, 75}, {40u, 90}, {60u, 120}}) {
        SmoothingRun run{hz};
        Check(run.Policy.SetTargetFrameRate(fps), "Cannot set presentation cadence");
        const auto interval = std::chrono::duration_cast<Ns>(1s) / fps;
        FixedStepAccumulator simulation{hz};
        FrameSchedule::Time previous{}, presented{};
        std::array<Ns, 240> gaps;
        unsigned total = 0;
        for (int i = 0; i < 256; ++i) {
            const auto start = run.Now;
            const auto frame = simulation.Advance(std::chrono::duration<double>(start - previous).count());
            previous = start;
            total += frame.Steps;
            const auto before = frame.Steps ? interval * 7 / 16 : interval * 3 / 16;
            const auto tail = frame.Steps ? interval * 5 / 16 : interval * 9 / 32;
            const auto decision = run.Step(before, tail);
            const auto completion = start + before + decision.Wait + tail;
            Check(run.Now == start + interval && run.TailWait == run.Now - completion &&
                  !run.Overrun.count() && decision.Wait <= interval / 2,
                  "Moved the update anchor or waited twice");
            if (i >= 16) gaps[i - 16] = completion - presented;
            presented = completion;
            Check(std::abs(total + double(frame.Interpolation) -
                std::chrono::duration<double>(start.time_since_epoch()).count() * hz) < 1e-5,
                "Smoothing changed fixed time or interpolation");
        }
        std::sort(gaps.begin(), gaps.end());
        const auto p95 = gaps[gaps.size() * 95 / 100 - 1];
        std::cout << "Mixed " << hz << " Hz at " << fps << " FPS: P95 " << p95.count()
                  << " ns, target " << interval.count() << " ns\n";
        Check(p95 <= interval + 175us && gaps.front() >= interval - 175us,
              "Alternating fixed-step cost leaked into presentation intervals");
    }
}

void MixedCadenceLimits() {
    const auto interval = std::chrono::duration_cast<SmoothingRun::Ns>(1s) / 60;
    SmoothingRun run{30};
    for (int i = 0; i < 4; ++i) {
        run.Step(3ms, 4ms);
        run.Step(7ms, 5ms);
    }
    Check(run.Step(3ms, 4ms).Wait == 5ms && run.Step(7ms, 5ms).Wait == 0ns,
        "Did not align the two completion times or included a prior wait as work");
    run.Now += 8ms;
    Check(run.Step(3ms, 4ms).Wait == 0ns, "Ignored a late start with insufficient budget");
    Check(run.Step(3ms, 4ms, 5ms).Wait == 5ms && run.Overrun == 17ms - interval && run.TailWait == 0ns,
        "Lost a mixed cadence timer overrun");
    Check(run.Step(7ms, 5ms).Wait == 0ns && run.Step(3ms, 4ms).Wait == 5ms,
        "A partial overrun undid cadence history while the anchor was still valid");
    run.Now += 20ms;
    const auto resumed = run.Step(3ms, 4ms);
    Check(resumed.Wait == 0ns && resumed.MissedWake == 20ms, "Kept old timing across a missed cycle");

    SmoothingRun stable{30};
    for (int i = 0; i < 12; ++i)
        Check(stable.Step(3ms, 4ms).Wait == 0ns, "Forced a constant delay on stable work");
    stable.Step(10ms, 4ms);
    Check(stable.Step(3ms, 4ms).Wait <= 1ms, "One isolated spike set the long wait target");

    SmoothingRun budget{30}, bounded{30};
    for (int i = 0; i < 4; ++i) {
        // Retain a long tail for the light workload itself.
        budget.Step(1ms, i == 0 ? 9ms : 4ms);
        budget.Step(5ms, 9ms);
        bounded.Step(1ms, 1ms);
        bounded.Step(11ms, 1ms);
    }
    Check(budget.Step(1ms, 4ms).Wait == interval - 1ms - 9ms - 1ms,
        "Did not preserve the slowest comparable tail and timer allowance");
    Check(bounded.Step(1ms, 1ms).Wait == interval / 2, "Exceeded half a presentation interval");
    bounded.Step(1ms, 1ms, 0ns, 0);
    Check(bounded.Step(1ms, 1ms).Wait == 0ns, "Reused mixed timing after a surface miss");
    Check(!budget.History.Configure({true, true, 60}, true, true, true, PresentationMode::Mailbox) &&
        budget.Step(1ms, 4ms).Wait == 0ns, "Reused mixed timing across VSync");
    Check(stable.Policy.SetTargetFrameRate(90) && stable.Step(3ms, 4ms).Wait == 0ns,
        "Reused mixed timing after a presentation rate change");
}

void MixedCadenceTailBudget() {
    using Ns = SmoothingRun::Ns;
    const auto interval = std::chrono::duration_cast<Ns>(1s) / 60;
    SmoothingRun run{30};
    std::array<Ns, 240> gaps;
    FrameSchedule::Time previous{};
    for (int i = 0; i < 256; ++i) {
        const auto start = run.Now;
        const auto before = i % 2 ? 8ms : 3500us;
        const auto tail = i % 2 ? 8ms : 6ms;
        const auto decision = run.Step(before, tail);
        const auto completion = start + before + decision.Wait + tail;
        Check(run.Now == start + interval && run.Overrun == 0ns && run.TailWait == run.Now - completion,
            "Cadence smoothing moved the simulation deadline or exhausted its budget");
        if (i >= 16) {
            gaps[i - 16] = completion - previous;
            if (i % 2) Check(!decision.Wait.count(), "Delayed an already busy frame");
            else Check(run.TailWait >= 1ms, "Did not reserve the known tail plus timer allowance");
        }
        previous = completion;
    }
    std::sort(gaps.begin(), gaps.end());
    const auto p95 = gaps[gaps.size() * 95 / 100 - 1];
    std::cout << "Alternating tight budget: P95 " << p95.count() << " ns\n";
    Check(p95 <= interval + 500us && gaps.front() >= interval - 500us,
        "Heavy draw costs suppressed smoothing for repeatedly cheaper frames");

    SmoothingRun sparse{30};
    sparse.Step(3500us, 6ms);
    sparse.Step(8ms, 8ms);
    sparse.Step(8ms, 8ms);
    Check(sparse.Step(3500us, 6ms).Wait == interval - 3500us - 8ms - 1ms,
        "One matching draw prematurely relaxed the full tail budget");
    SmoothingRun spike{30};
    spike.Step(7ms, 7ms);
    spike.Step(7ms, 7ms);
    spike.Step(8500us, 8ms);
    Check(spike.Step(7ms, 7ms).Wait == interval - 7ms - 8ms - 1ms,
        "A single heavier update was mistaken for a recurring load");
}

void TimedSubmission() {
    using namespace std::chrono;
    FrameSchedule schedule{30};
    FrameSmoother history;
    FrameSchedule::Time start{};
    unsigned scheduled = 0, late = 0;
    for (int i = 0; i < 8 + 2717; ++i) {
        Check(schedule.Begin(start, 60) &&
            history.Configure({true, true, 60}, true, true, false, PresentationMode::Mailbox),
            "Lost an eligible submission");
        const auto deadline = schedule.Deadline();
        const auto draw = start + (i % 2 ? 7ms : 3ms);
        const auto decision = history.BeforeRender(start, draw, schedule, true);
        Check(decision.Wait == 0ns && decision.RequestAfter(0ns) == 0ns &&
            decision.EarliestSubmit.has_value() == (i >= 8), "Double wait or repeated submission warmup");
        auto submit = draw + 5ms;
        if (decision.EarliestSubmit) {
            ++scheduled;
            Check(*decision.EarliestSubmit == deadline - 1350us, "Submission lost the absolute deadline");
            submit = std::max(submit, *decision.EarliestSubmit);
        }
        const bool overrun = i >= 8 && (i < 128 || i % 4 != 0);
        const auto end = submit + (overrun ? 1584us : 1100us);
        const auto recorded = history.Finish(draw, end, 2560, 1440);
        if (recorded > 0ns) ++late;
        Check(recorded == (overrun ? 234us : 0us) &&
            history.AdvanceWake(schedule, start, .25f, 1., end) == 0ns &&
            schedule.Deadline() == deadline, "Overrun or submission shifted the update deadline");
        start = end + schedule.Remaining(end);
        Check(start == std::max(end, deadline), "Waited twice or skipped a frame");
    }
    Check(scheduled == 2717 && late > 2000, "Missing scheduled draws under recurring small overruns");
    std::cout << "Timed submissions after warmup: " << scheduled << ", late: " << late << '\n';
}

void SubmissionResets() {
    SmoothingRun run{30};
    run.SupportsTiming = true;
    const auto warm = [&] {
        for (int i = 0; i < 8; ++i) {
            const auto decision = run.Step(i % 2 ? 3ms : 6ms, 3ms);
            Check(!decision.EarliestSubmit && decision.Wait == 0ns, "Incomplete submission reset");
        }
        Check(run.Step(3ms, 3ms).EarliestSubmit.has_value(), "Timed submissions never resumed");
    };
    // A genuine phase correction needs its own settling period, even when
    // some valid frames were already counted in the preceding period.
    for (int i = 0; i < 2; ++i) {
        const auto start = run.Now;
        Check(!run.Step(3ms, 3ms).EarliestSubmit, "No room left for acquiring the update phase");
        const auto shift = run.History.AdvanceWake(run.Schedule, start, .45f, 1., start + 6ms);
        Check(shift == (i ? 500us : 0us), "Submission warmup blocked the phase adjustment");
        run.Now = run.Schedule.Deadline();
    }
    warm();
    Check(run.Policy.SetFrameSmoothing(true) && run.Step(3ms).EarliestSubmit,
        "Repeated request reset the submission counter");
    const auto expired = run.Step(18ms, 1ms);
    Check(expired.EarliestSubmit && *expired.EarliestSubmit < run.Now - 1ms &&
        run.Overrun > 0ns && run.Step(3ms).EarliestSubmit, "Late preparation restarted submission warmup");
    run.Now += 20ms;
    const auto stalled = run.Step(3ms);
    Check(stalled.MissedWake == 20ms && stalled.EarliestSubmit, "Timing history lost independent submission readiness");
    run.Focused = false;
    warm();
    run.Focused = true;
    warm();
    run.History.InvalidateSubmission(); // Lost and regained focus before the next snapshot.
    warm();
    run.Mode = PresentationMode::Immediate;
    warm();
    Check(run.Policy.SetTargetFrameRate(75), "Cannot switch submission rate");
    warm();
    for (unsigned width : {0u, 1920u}) {
        run.Step(3ms, 3ms, 0ns, width);
        warm();
    }
    for (const auto plan : {FramePlan{false, true, 75}, FramePlan{true, false, 75}}) {
        Check(!run.History.Configure(plan, true, true, false, run.Mode), "Paused or hidden submission");
        warm();
    }
    Check(!run.History.Configure({true, true, 75}, true, true, true, run.Mode), "Scheduled under VSync");
    warm();
    Check(!run.History.Configure({true, true, 75}, true, false, false, run.Mode), "Scheduled during admission");
    warm();
    Check(!run.History.Configure({true, true, 75}, false, true, false, run.Mode), "Scheduled without a draw");
    warm();
    Check(run.Policy.SetFrameSmoothing(false) && !run.Policy.BeginSmoothingFrame(run.History) &&
        run.Policy.SetFrameSmoothing(true), "Cannot restart smoothing");
    warm();
    run.SupportsTiming = false;
    run.Warm();
    const auto fallback = run.Step(3ms, 3ms);
    Check(!fallback.EarliestSubmit && fallback.Wait > 0ns, "Missing interface lost the original wait");
    run.SupportsTiming = true;
    warm();
    SmoothingRun sameRate;
    sameRate.SupportsTiming = true;
    sameRate.Warm();
    const auto ordinary = sameRate.Step(4ms);
    Check(!ordinary.EarliestSubmit && ordinary.Wait == 1ms, "Timed submission changed same-rate pacing");
}

void SmoothingResets() {
    using Mode = PresentationMode;
    const auto ineligible = [](FramePlan plan, bool due, bool admitted, bool sync, PresentationMode mode) {
        SmoothingRun run;
        run.Warm();
        Check(!run.History.Configure(plan, due, admitted, sync, mode) && run.Policy.GetFrameSmoothing() &&
            run.Step(4ms).Wait == 0ns, "Ineligible frame retained samples or cleared the request");
    };
    const FramePlan visible{true, true, 60};
    for (const auto plan : {FramePlan{true, false, 60}, FramePlan{false, true, 60},
             FramePlan{true, true, 59}, FramePlan{true, true, 0}})
        ineligible(plan, true, true, false, Mode::Immediate);
    ineligible(visible, false, true, false, Mode::Immediate);
    ineligible(visible, true, false, false, Mode::Mailbox);
    ineligible(visible, true, true, true, Mode::Mailbox);
    ineligible(visible, true, true, false, Mode::VSync);
    ineligible(visible, true, true, false, Mode::Unavailable);

    SmoothingRun restart;
    restart.Warm();
    auto* active = restart.Policy.BeginSmoothingFrame(restart.History);
    Check(active && restart.Schedule.Begin(restart.Now, 60) && restart.Policy.SetFrameSmoothing(false) &&
        active->Configure(visible, true, true, false, Mode::Mailbox) &&
        active->BeforeRender(restart.Now, restart.Now + 4ms, restart.Schedule).Wait == 1ms,
        "A request from an update changed the current frame");
    active->Finish(restart.Now + 5ms, restart.Now + 11ms, 1280, 720);
    restart.Now = restart.Schedule.Deadline();
    Check(restart.Policy.SetFrameSmoothing(true) &&
        restart.Step(4ms).Wait == 0ns, "Restart retained samples");
    SmoothingRun change;
    change.Warm();
    change.Mode = Mode::Immediate;
    Check(change.Step(4ms).Wait == 0ns, "Presentation mode change retained samples");
    change.Warm();
    Check(change.Policy.SetTargetFrameRate(120) && change.Step(1ms, 2ms).Wait == 0ns,
        "Rate change retained samples");
    for (unsigned width : {0u, 1920u}) {
        SmoothingRun resize;
        resize.Warm();
        resize.Step(6ms, 6ms, 0ns, width);
        Check(resize.Step(4ms).Wait == 0ns, "Surface miss or viewport size change retained samples");
    }
}

void AlternatingReceivePhase(unsigned simulationHz) {
    using namespace std::chrono;
    const auto tick = duration_cast<FrameSchedule::Time::duration>(1s) / 60;
    for (bool enable : {false, true}) {
        FramePolicy policy;
        Check(policy.SetVSyncCount(0), "Unable to select software pacing");
        FrameSchedule schedule{simulationHz};
        FrameSmoother history;
        FixedStepAccumulator simulation{simulationHz};
        const FrameSchedule::Time origin{};
        auto previous = origin;
        auto start = origin + tick - 960us; // Reproduce an unlucky initial phase only in this fixture.
        unsigned steps = 0, shifts = 0;
        for (int i = 0; i < 512; ++i) {
            if (i == 32 && enable) Check(policy.SetFrameSmoothing(true), "Cannot enable smoothing");
            auto* active = policy.BeginSmoothingFrame(history);
            const auto plan = policy.Decide(true, false, false);
            Check(schedule.Begin(start, plan.Fps) && schedule.Deadline() == start + tick,
                "Moved the wake without moving the presentation anchor");
            const auto deadline = schedule.Deadline();
            // Alternate the delay at successive simulation boundaries, even
            // when two displayed frames share one fixed step.
            const bool slow = simulationHz == 60 ? !(i % 2) : (i % 4 == 1 || i % 4 == 2);
            const auto sample = start + (slow ? 1400us : 200us);
            const auto elapsed = duration<double>(sample - previous).count();
            const auto update = simulation.Advance(elapsed, 1.);
            previous = sample;
            steps += update.Steps;
            const auto consumed = (steps + double(update.Interpolation)) * simulation.StepSeconds;
            Check(update.Elapsed == static_cast<float>(elapsed) && update.Interpolation >= 0 &&
                update.Interpolation <= 1 && std::abs(consumed - duration<double>(sample - origin).count()) < 2e-9,
                "Wake adjustment changed elapsed time or lost simulated time and interpolation");
            if (i && (!enable || i < 32)) {
                const auto expected = simulationHz == 60 ? (i % 2 ? 0u : 2u) : unsigned(i % 4 < 2);
                Check(update.Steps == expected, "Control did not reproduce irregular step spacing");
            }
            if (enable && i >= 48)
                Check(update.Steps == unsigned(simulationHz == 60 || !(i % 2)),
                    "Receive jitter still crossed the step boundary");

            const auto ready = sample + 2ms + 2ms * update.Steps;
            auto draw = ready;
            if (active) {
                Check(active->Configure(plan, true, true, false, PresentationMode::Mailbox), "Lost eligible frame");
                const auto decision = active->BeforeRender(start, ready, schedule);
                Check(decision.MissedWake == 0ns, "Phase correction was mistaken for a missed wake");
                draw += decision.RequestAfter(0ns);
            }
            const auto end = draw + 6ms;
            auto shift = 0ns;
            if (active) {
                Check(active->Finish(draw, end, 1280, 720) == 0ns, "Synthetic frame exhausted its budget");
                shift = active->AdvanceWake(schedule, previous, update.Interpolation, 1., end);
                if (shift > 0ns) {
                    ++shifts;
                    Check(shift == 500us && i < 48, "Continued pulling a settled anchor forward");
                }
            }
            start = end + schedule.Remaining(end);
            Check(start == deadline - shift, "Phase correction was counted twice in the tail wait");
        }
        Check(shifts == (enable ? 7u : 0u), "Unexpected phase correction count");
        start += 109ms;
        Check(schedule.Begin(start, 60) && schedule.Deadline() == start + tick, "Lost the real late anchor");
        const auto late = simulation.Advance(duration<double>(start + 200us - previous).count());
        Check(late.Elapsed == .1f && late.Steps == simulationHz / 10 && simulation.Advance(0.).Steps == 0,
            "A late frame after settling lost catch-up or created a backlog");
    }
}

void WakePhaseLimits() {
    using Ns = std::chrono::nanoseconds;
    const auto probe = [](SmoothingRun& run, float fraction = .9f, double rate = 1., Ns idle = 2ms,
                          unsigned width = 1280, Ns sampleOffset = 0ns) {
        const auto start = run.Now;
        const auto interval = std::chrono::duration_cast<Ns>(1s) / run.Policy.GetSettings().TargetFrameRate;
        run.Step(3ms, interval - 3ms - idle, 0ns, width);
        const auto end = run.Now - run.TailWait;
        const auto deadline = run.Schedule.Deadline();
        const auto shift = run.History.AdvanceWake(run.Schedule, start + sampleOffset, fraction, rate, end);
        Check(run.History.AdvanceWake(run.Schedule, start + sampleOffset, fraction, rate, end) == 0ns &&
            run.Schedule.Deadline() == deadline - shift, "A single frame advanced twice");
        run.Now = end + run.Schedule.Remaining(end);
        return shift;
    };
    SmoothingRun limits;
    Check(probe(limits) == 0ns && probe(limits, .5f) == 0ns && probe(limits, .9f, 1., 999us) == 0ns &&
        probe(limits, .9f, 1., 1ms) == 500us, "Wrong wake phase or idle threshold");
    Check(probe(limits, .9f, .999999) == 0ns && probe(limits) == 0ns && probe(limits) == 500us,
        "Adjusted during a prediction-rate change");
    Check(probe(limits, .9f, 1., 2ms, 0) == 0ns &&
        probe(limits, .9f, 1., 2ms, 1280, -1us) == 0ns &&
        probe(limits, std::numeric_limits<float>::quiet_NaN()) == 0ns &&
        probe(limits, .9f, 1., -1ms) == 0ns, "Adjusted after a miss, invalid clock, bad sample or overload");
    SmoothingRun largeEpoch;
    largeEpoch.Now = FrameSchedule::Time::max() - 35ms;
    Check(probe(largeEpoch) == 0ns && probe(largeEpoch, .75f) == 500us,
        "Large clock epoch overflowed the projection or excluded the quarter boundary");

    SmoothingRun modes;
    Check(modes.Policy.SetTargetFrameRate(120) && probe(modes) == 0ns && probe(modes) == 0ns &&
        modes.Policy.SetTargetFrameRate(60) && probe(modes) == 0ns && probe(modes) == 500us,
        "A higher display-only cap changed the wake phase");
    SmoothingRun nonIntegral{59};
    Check(probe(nonIntegral) == 0ns && probe(nonIntegral) == 0ns,
        "Adjusted a drifting 59 Hz simulation on a 60 FPS display");
    SmoothingRun fasterSimulation{120};
    const auto halfTick = std::chrono::duration_cast<Ns>(1s) / 120;
    Check(probe(fasterSimulation) == 0ns && probe(fasterSimulation) == halfTick / 32,
        "Did not use the shorter simulation period for a 120 Hz project at 60 FPS");
    for (const auto fps : {30, 60}) {
        const FramePlan plan{true, true, fps};
        Check(!modes.History.Configure(plan, true, true, fps == 60, PresentationMode::Mailbox) &&
            modes.History.AdvanceWake(modes.Schedule, modes.Now, .9f, 1., modes.Now) == 0ns,
            "Applied phase correction to a low cap or VSync");
    }

    // Force the projected phase back into the last quarter every time. Even
    // repeated toggles, transient misses and cap changes must not refill it.
    SmoothingRun bounded;
    unsigned moved = 0;
    for (int i = 0; i < 24; ++i) {
        Check(bounded.Policy.SetFrameSmoothing(false) && bounded.Policy.SetFrameSmoothing(true),
            "Could not toggle smoothing");
        Check(bounded.Policy.SetTargetFrameRate(120) && probe(bounded) == 0ns &&
            bounded.Policy.SetTargetFrameRate(60) && probe(bounded, .9f, .5) == 0ns &&
            probe(bounded, .9f, 1., 2ms, 0) == 0ns, "Invalid phase adjustment");
        for (int j = 0; j < 3; ++j) if (probe(bounded) > 0ns) ++moved;
    }
    Check(moved == 9, "Rearmed the phase allowance on a transient change");
    bounded.Now += 109ms;
    Check(probe(bounded) == 0ns && probe(bounded) == 500us, "A genuine missed cycle did not renew the allowance");
}

void ReplicatedFrameBudget() {
    FrameSchedule schedule{60};
    FixedStepAccumulator simulation{60};
    FrameSchedule::Time start{}, previous{};
    constexpr auto receive = 1400us;
    const auto interval = std::chrono::duration_cast<FrameSchedule::Time::duration>(1s) / 60;
    // Sample fixed time after dispatch, as in RunPlayer. Each long frame
    // exhausts the budget even though fixed catch-up stops at six steps.
    for (int i = 0; i < 4; ++i) {
        Check(schedule.Begin(start, 60), "Skipped a presentation after a long game frame");
        const auto now = start + receive;
        const auto update = simulation.Advance(std::chrono::duration<double>(now - previous).count());
        Check(update.Steps == (i ? 6u : 0u), "Catch-up lost or replayed fixed steps");
        previous = now;
        Check(schedule.Remaining(now) == interval - receive, "Receive time added to frame budget");
        Check(schedule.Remaining(start + 109ms) == 0ns, "Slept after exhausting the frame budget");
        start += 109ms;
    }
    Check(schedule.Begin(start, 60), "Recovery frame not due");
    const auto deadline = start + interval;
    Check(schedule.Remaining(deadline - 1us) == 1us && schedule.Remaining(deadline) == 0ns &&
        schedule.Remaining(deadline + 1us) == 0ns, "Wrong wait at the frame boundary");
    Check(schedule.Begin(deadline + 1us, 60) && schedule.Remaining(deadline + 1us) == interval - 1us,
        "A small overshoot scheduled a catch-up frame or reset the clock");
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
    FrameSchedule schedule{60};
    FixedStepAccumulator simulation{60};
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
        SmoothingService();
        SmoothingBudget();
        MixedCadence();
        MixedCadenceLimits();
        MixedCadenceTailBudget();
        TimedSubmission();
        SubmissionResets();
        SmoothingResets();
        AlternatingReceivePhase(60);
        AlternatingReceivePhase(30);
        WakePhaseLimits();
        ReplicatedFrameBudget();
        BusyWindow();
        PredictionSteps();
        ProjectSimulationRates();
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
