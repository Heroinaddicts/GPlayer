#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <chrono>
#include <thread>

namespace GPlayer {
// One private, auto-reset timer for the lifetime of the simulation loop.
class ServerStepTimer final {
public:
    ServerStepTimer() = default;
    ServerStepTimer(const ServerStepTimer&) = delete;
    ServerStepTimer& operator=(const ServerStepTimer&) = delete;
    ~ServerStepTimer() { if (_Timer) CloseHandle(_Timer); }

    static auto Now() { return std::chrono::steady_clock::now(); }
    static void SleepUntil(std::chrono::steady_clock::time_point deadline) {
        std::this_thread::sleep_until(deadline);
    }
    bool Wait(LARGE_INTEGER due) const {
        return _Timer && SetWaitableTimer(_Timer, &due, 0, nullptr, nullptr, FALSE) &&
               WaitForSingleObject(_Timer, INFINITE) == WAIT_OBJECT_0;
    }

private:
#ifdef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
    HANDLE _Timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                          TIMER_MODIFY_STATE | SYNCHRONIZE);
#else
    HANDLE _Timer = nullptr;
#endif
};

template<class Timer>
void WaitForServerStep(Timer& timer, std::chrono::steady_clock::time_point deadline) {
    const auto remaining = deadline - timer.Now();
    if (remaining <= std::chrono::steady_clock::duration::zero()) return;
    // Windows interprets a negative due time as a relative delay in 100 ns units.
    using Tick = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
    LARGE_INTEGER due{};
    due.QuadPart = -std::chrono::ceil<Tick>(remaining).count();
    if (!timer.Wait(due) || timer.Now() < deadline) timer.SleepUntil(deadline);
}
}
