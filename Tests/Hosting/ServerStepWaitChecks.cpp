#include "Server/ServerStepWait.h"
#include <cstdio>
#include <cstdlib>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

void Check(bool condition, const char* message) {
    if (condition) return;
    std::fprintf(stderr, "%s\n", message);
    std::exit(1);
}

struct FakeTimer {
    Clock::time_point Time{}, FallbackDeadline{};
    Clock::duration Elapsed{};
    bool Available = true;
    int Waits = 0, Fallbacks = 0;
    LARGE_INTEGER Due{};

    Clock::time_point Now() const { return Time; }
    bool Wait(LARGE_INTEGER due) {
        ++Waits;
        Due = due;
        Time += Elapsed;
        return Available;
    }
    void SleepUntil(Clock::time_point deadline) {
        ++Fallbacks;
        FallbackDeadline = deadline;
        Time = deadline;
    }
};
}

int main() {
    FakeTimer timer;
    timer.Time += 3s;
    const auto start = timer.Time;
    GPlayer::WaitForServerStep(timer, start - 1s);
    GPlayer::WaitForServerStep(timer, start);
    Check(!timer.Waits && !timer.Fallbacks, "An overdue step must not wait");

    timer.Elapsed = 4ms + 100ns;
    GPlayer::WaitForServerStep(timer, start + 4ms + 1ns);
    Check(timer.Waits == 1 && timer.Due.QuadPart == -40001 && !timer.Fallbacks,
          "Round the relative remaining time up to 100 ns without a second sleep");

    timer.Elapsed = 1ms;
    GPlayer::WaitForServerStep(timer, start + 6ms);
    Check(timer.Waits == 2 && timer.Due.QuadPart == -19999 && timer.Fallbacks == 1 &&
          timer.FallbackDeadline == start + 6ms, "An early wake must finish at the original deadline");

    timer.Available = false;
    GPlayer::WaitForServerStep(timer, start + 8ms);
    Check(timer.Waits == 3 && timer.Fallbacks == 2 && timer.FallbackDeadline == start + 8ms,
          "Timer failure must fall back once without restarting the interval");

    // Exercise the Windows implementation without assuming a scheduler latency.
    GPlayer::ServerStepTimer real;
    for (int i = 0; i < 2; ++i) {
        const auto deadline = Clock::now() + 1ms;
        GPlayer::WaitForServerStep(real, deadline);
        Check(Clock::now() >= deadline, "Real wait returned before its deadline");
    }
}
