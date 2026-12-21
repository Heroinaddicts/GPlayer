#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include "Commands.h"
#include <cstdio>
#include <fstream>

class Display final : public GameSproutFramework::ClientScript<GateState> {
    friend struct GRuntime::Internal::GameplayFactory<Display>;
    explicit Display(GRuntime::IGRuntime*) {}
    int _open = -1, _winner = -1, _last = 0;
    bool _ready = false;

    void OnInitialized(GRuntime::IGRuntime*) override {
        std::printf("INITIAL %d %d\n", int(State.IsOpen), int(HasReplica()));
        std::fflush(stdout);
    }

    void Update(GRuntime::IGRuntime*, float) override {
        if (_open != int(State.IsOpen) || _winner != int(State.OpenedBy)) {
            if (_open == 0 && State.IsOpen) std::puts("OPEN EVENT");
            _open = int(State.IsOpen);
            _winner = int(State.OpenedBy);
            std::printf("GATE %d %d\n", _open, _winner);
            std::fflush(stdout);
        }
        const auto players = Players();
        if (!players.HasControl(players.Local())) return;
        if (!_ready) {
            std::puts("CONTROL");
            std::fflush(stdout);
            _ready = true;
        }
        // One local click per command. The reply never supplies the displayed state.
        int n = 0, key = 0;
        if (!(std::ifstream("click.txt") >> n >> key) || n <= _last) return;
        _last = n;
        auto pending = Request(OpenGate{key, "gate"}, [n](GameSproutFramework::Reply reply) {
            std::printf("REPLY %d %s\n", n, reply.Accepted() ? "OK" : reply.Reason().c_str());
            std::fflush(stdout);
        });
        if (!pending || !Retry(pending)) {
            std::printf("NOT QUEUED %d %s\n", n, pending.Error().c_str());
            std::fflush(stdout);
        }
    }
};
GAMESPROUT_SCRIPT(Display)
