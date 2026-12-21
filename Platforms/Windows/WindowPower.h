#pragma once
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace GPlayer {
struct ProcessPower {
    bool Read(PROCESS_POWER_THROTTLING_STATE& state) const {
        return GetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
    }
    bool Write(PROCESS_POWER_THROTTLING_STATE state) const {
        return SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &state, sizeof(state)) != FALSE;
    }
};

enum class WindowPowerChange { Restored = 0, Applied, ExistingHigh, ExistingEco, Failed, Superseded, None };

// Temporary HighQoS for this Player only. Do not override an explicit
// application policy, change scheduling priority, or touch timer resolution.
template<class Backend>
class WindowPowerGuard {
public:
    explicit WindowPowerGuard(Backend& backend) : _Backend(backend) {}
    WindowPowerGuard(const WindowPowerGuard&) = delete;
    WindowPowerGuard& operator=(const WindowPowerGuard&) = delete;
    ~WindowPowerGuard() { if (_Owned) Restore(); }

    WindowPowerChange Update(bool requested) {
        using Change = WindowPowerChange;
        if (requested == _Requested) return Change::None;
        _Requested = requested;
        if (!requested) return _Owned ? Restore() : Change::None;
        if (_Owned) return Change::None;
        PROCESS_POWER_THROTTLING_STATE state{PROCESS_POWER_THROTTLING_CURRENT_VERSION, 0, 0};
        if (!_Backend.Read(state)) return Change::Failed;
        if (state.ControlMask & Speed) return state.StateMask & Speed ? Change::ExistingEco : Change::ExistingHigh;
        _OriginalSpeed = state.StateMask & Speed;
        state.ControlMask |= Speed;
        state.StateMask &= ~Speed;
        _Owned = _Backend.Write(state);
        return _Owned ? Change::Applied : Change::Failed;
    }

private:
    static constexpr ULONG Speed = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    WindowPowerChange Restore() {
        PROCESS_POWER_THROTTLING_STATE state{PROCESS_POWER_THROTTLING_CURRENT_VERSION, 0, 0};
        if (!_Backend.Read(state)) return WindowPowerChange::Failed;
        if (!(state.ControlMask & Speed) || (state.StateMask & Speed)) {
            _Owned = false;
            return WindowPowerChange::Superseded;
        }
        state.ControlMask &= ~Speed;
        state.StateMask = (state.StateMask & ~Speed) | _OriginalSpeed;
        if (!_Backend.Write(state)) return WindowPowerChange::Failed;
        _Owned = false;
        return WindowPowerChange::Restored;
    }

    Backend& _Backend;
    ULONG _OriginalSpeed = 0;
    bool _Requested = false;
    bool _Owned = false;
};
}
