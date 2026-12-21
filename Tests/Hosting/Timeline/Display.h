#pragma once
#include "Dial.h"
#include <cstdio>
#include <fstream>
#include <stdexcept>

class Display final : public GameSproutFramework::ClientScript<> {
    friend struct GRuntime::Internal::GameplayFactory<Display>;
    explicit Display(GRuntime::IGRuntime*) {}
    Stream _dial;
    int _seat = 0, _expected = 0, _signals = 0;
    bool _reported = false;
    const char* _gate = nullptr;

    void Wait(const char* reason) {
        if (_gate == reason) return;
        _gate = reason;
        std::printf("TIMELINE waiting for %s\n", reason);
        std::fflush(stdout);
    }

    std::uint64_t Target() {
        return Players().Local().Seat == 1 ? Self() : GetGameObject()->FindChild("StartupOnly")->GetInstanceID();
    }
    void OnInitialized(GRuntime::IGRuntime*) override {
        Wait("subscription");
        if (!OnEvent<DialSignal>([this](const GameSproutFramework::EventContext& context, const DialSignal& value) {
            ++_signals;
            const int wanted = _signals == 1 ? _seat : _signals == 2 ? 0 : -1;
            if (value.Recipient != wanted || _signals > _expected || !context.ServerStep ||
                context.Sequence != std::uint64_t(_signals) || context.Object != (_signals == 3 ? Self() : 0))
                throw std::runtime_error("Unordered or misrouted signal");
            std::printf("SIGNAL %d %d\n", _seat, value.Recipient);
            std::fflush(stdout);
        })) throw std::runtime_error("Cannot subscribe");
        Wait("initial roster");
    }
    void EarlyUpdate(GRuntime::IGRuntime*, float) override {
        if (!_seat || _expected || !(std::ifstream("turn.txt") >> _expected) || !_expected) return;
        if (!_dial.Submit(Players(), Target(), {_seat}, 1) || !_dial.Submit(Players(), Target(), {0}, 0))
            throw std::runtime_error("Cannot submit paired changes");
    }
    void FixedUpdate(GRuntime::IGRuntime*, float) override {
        auto players = Players();
        if (players.HasControl(players.Local()) && !_dial.FixedUpdate(players, Target(), {}, Turn)) {
            Wait("command prediction (verify the host and script SDK match)");
            throw std::runtime_error("Cannot predict dial");
        }
    }
    void Update(GRuntime::IGRuntime*, float) override {
        auto players = Players();
        auto local = players.Local();
        if (!local) return Wait("local seat");
        if (!players.HasControl(local)) return Wait("control grant");
        if (!_seat) {
            GameSproutFramework::ServerTimeEstimate time;
            GameSproutFramework::PlayerMotion motion;
            GRuntime::StateSync::Pose pose;
            GameSproutFramework::SampleStatus status{};
            const auto other = players.Find(3 - local.Seat);
            if (!players.ServerTime(time)) return Wait("clock reply");
            if (!other) return Wait("remote seat");
            if (!players.Latest(other, motion)) return Wait("remote movement");
            if (!players.SampleAt(other, motion.Step, 0, pose, status)) return Wait("remote pose sample");
            if (!time.Step || time.RoundTripMilliseconds <= 0 || motion.Action != other.Seat ||
                status != GameSproutFramework::SampleStatus::Exact)
                throw std::runtime_error("Remote time or pose is invalid");
            _seat = int(local.Seat);
            std::printf("READY %d\n", _seat);
            std::fflush(stdout);
        }
        Result result;
        if (!_expected || !_dial.Read(players, Target(), result) || !result.ProcessedThrough) return;
        if (result.ProcessedThrough != 2 || result.State.Edges != 12 || result.State.Source != _seat)
            throw std::runtime_error("Bad authoritative dial result");
        if (!_reported && _signals == _expected) {
            _reported = true;
            std::printf("DONE %d 12 %d\n", _seat, _signals);
            std::fflush(stdout);
        }
    }
};
GAMESPROUT_SCRIPT(Display)
