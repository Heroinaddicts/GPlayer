#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include <cstdio>
#include <cmath>
#include <stdexcept>

class Display final : public GameSproutFramework::ClientScript<Vitals> {
    friend struct GRuntime::Internal::GameplayFactory<Display>;
    explicit Display(GRuntime::IGRuntime*) {}
    int _health = -1, _ownerGold = -1, _tree = -1;
    bool _firstStep = true;

    void OnInitialized(GRuntime::IGRuntime*) override {
        if (GetGameObject()->FindChild("StartupOnly")) {
            std::puts("STALE StartupOnly");
            std::fflush(stdout);
            throw std::runtime_error("Startup deletion missing in first client callback");
        }
        std::printf("INITIAL %.0f %d\n", double(State.Health), int(HasReplica()));
        std::fflush(stdout);
    }
    void FixedUpdate(GRuntime::IGRuntime* runtime, float step) override {
        if (!_firstStep) return;
        _firstStep = false;
        const auto hz = runtime->GetProjectSettings().SimulationHz;
        std::printf("CLIENT_FIXED_HZ %u\n", step == 1.f / hz ? unsigned(hz) : 0u);
        std::fflush(stdout);
    }
    void Update(GRuntime::IGRuntime*, float) override {
        auto* root = GetGameObject();
        if (_health < 0 && (!root->FindChild("BatchChild0") || !root->FindChild("BatchChild128")))
            throw std::runtime_error("First client update ran before all initial batches arrived");
        auto* left = root->FindChild("Left");
        auto* right = root->FindChild("Right");
        auto* one = left ? left->FindChild("Marker") : nullptr;
        auto* two = right ? right->FindChild("Marker") : nullptr;
        const auto* marker = one ? one : two;
        if ((left == nullptr) != (right == nullptr) || (one && two) ||
            (marker && std::abs(marker->GetTransform()->GetLocalPosition().X - 100000.0005) > 1e-7))
            throw std::runtime_error("Inconsistent replica tree or lost double precision");
        const int tree = !left ? 0 : one && one->IsActiveSelf() ? 2 :
                         two && !two->IsActiveSelf() ? 3 : !marker ? 1 : -2;
        const auto owner = OwnerState();
        const int gold = owner ? owner->Gold : -1;
        const int hp = static_cast<int>(State.Health);
        if (hp == _health && gold == _ownerGold && tree == _tree) return;
        _health = hp;
        _ownerGold = gold;
        _tree = tree;
        std::printf("VIEW %d %d %d\n", hp, gold, tree);
        std::fflush(stdout);
    }
};
GAMESPROUT_SCRIPT(Display)
