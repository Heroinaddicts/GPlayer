#pragma once
#include "Dial.h"
#include <cstdio>
#include <stdexcept>

class Rules final : public GameSproutFramework::ServerScript<> {
    friend struct GRuntime::Internal::GameplayFactory<Rules>;
    explicit Rules(GRuntime::IGRuntime*) { ReplicateSubtree(); }
    Stream _dial;
    std::uint64_t _done[3]{};
    bool _announced = false;

    void FixedUpdate(GRuntime::IGRuntime*, float) override {
        const auto players = Players();
        for (int seat = 1; seat <= 2; ++seat) {
            const auto player = players.Find(seat);
            if (!player) continue;
            auto* node = seat == 1 ? GetGameObject() : GetGameObject()->FindChild("StartupOnly");
            const auto id = node->GetInstanceID();
            if (!players.HasControl(player)) {
                if (!players.GrantControl(player, id)) throw std::runtime_error("Grant failed");
                continue;
            }
            if (!players.SetMotion(player, id, 15.f * seat, seat) ||
                !_dial.FixedUpdate(players, id, {}, Turn))
                throw std::runtime_error("Cannot advance dial");
        }
    }

    void Update(GRuntime::IGRuntime*, float) override {
        const auto players = Players();
        for (int seat = 1; seat <= 2; ++seat) {
            const auto player = players.Find(seat);
            if (!player || !players.HasControl(player)) continue;
            GameSproutFramework::PeerTimingInfo timing;
            Result result;
            if (!players.PeerTiming(player, timing) ||
                !_dial.Read(players, players.ControlledObject(player), result) || !result.ProcessedThrough)
                continue;
            if (result.ProcessedThrough != 2 || result.State.Edges != 12 || result.State.Source != seat)
                throw std::runtime_error("Cross-seat, missing or duplicate transition");
            if (_done[seat] == player.Generation) continue;
            if (!Events().Send(player, DialSignal{seat})) throw std::runtime_error("Private signal failed");
            _done[seat] = player.Generation;
            std::printf("AUTHORITY %d %llu %.3f\n", seat, static_cast<unsigned long long>(player.Generation),
                        timing.RoundTripMilliseconds);
            std::fflush(stdout);
        }
        if (!_announced && _done[1] && _done[2]) {
            // Two identical calls in one step must produce two deliveries on each visible client.
            if (!Events().Broadcast(DialSignal{0}) || !Events().Broadcast(DialSignal{0}) ||
                !Events().SendToObject(Self(), DialSignal{-1}))
                throw std::runtime_error("Shared signals failed");
            _announced = true;
        }
    }
};
GAMESPROUT_SCRIPT(Rules)
