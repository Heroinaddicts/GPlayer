#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include <cstdio>
#include <fstream>
#include <stdexcept>

// Test driver input exists only in the dedicated server's working directory.
// It never contains health, gold or transforms, and is never read by Display.
class Rules final : public GameSproutFramework::ServerScript<Vitals> {
    friend struct GRuntime::Internal::GameplayFactory<Rules>;
    explicit Rules(GRuntime::IGRuntime*) {}

    int _completed = 0;
    bool _report = true;

    void OnInitialized(GRuntime::IGRuntime*) override {
        auto* root = GetGameObject();
        auto* child = root->FindChild("StartupOnly");
        if (!child || !root->GetScene()->DestroyGameObject(child))
            throw std::runtime_error("Cannot delete authored child during startup");
    }

    void FixedUpdate(GRuntime::IGRuntime* runtime, float step) override {
        if (_report) {
            if (!_completed) {
                const auto hz = runtime->GetProjectSettings().SimulationHz;
                std::printf("SERVER_FIXED_HZ %u\n", step == 1.f / hz ? unsigned(hz) : 0u);
            }
            const auto committed = ReadState();
            std::printf("RULE %d %.0f %d %d\n", _completed, double(committed.Health),
                        committed.Gold, committed.PrivateCount);
            std::fflush(stdout);
            // A real Hosting launch does not pipe game stdout to the test.
            // Keep server observations in its own disposable working directory.
            std::ofstream("rule-commits.txt", std::ios::app)
                << _completed << ' ' << committed.Health << ' ' << committed.Gold
                << ' ' << committed.PrivateCount << '\n';
            _report = false;
        }
        int action = 0;
        if (!(std::ifstream("rule-step.txt") >> action) || action != _completed + 1) return;
        auto* root = GetGameObject();
        auto* scene = root->GetScene();
        switch (action) {
        case 1:
            State.Health -= 10;
            State.Gold = 17;
            State.PrivateCount += 1;
            SetOwner(1);
            if (!scene->CreateGameObject("Left", root) || !scene->CreateGameObject("Right", root))
                throw std::runtime_error("Cannot create branches");
            break;
        case 2: {
            State.Health -= 10;
            State.PrivateCount += 1;
            auto* item = scene->CreateGameObject("Marker", root->FindChild("Left"));
            if (!item) throw std::runtime_error("Cannot create marker");
            item->GetTransform()->SetLocalPosition({100000.0005, 2.0, 1.0});
            break;
        }
        case 3:
            State.Health -= 42;
            State.Gold = 777;
            SetOwner(2);
            Reject();
            break;
        case 4: {
            auto* left = root->FindChild("Left");
            auto* marker = left ? left->FindChild("Marker") : nullptr;
            if (!marker || !marker->SetParent(root->FindChild("Right"), false))
                throw std::runtime_error("Cannot reparent marker");
            marker->SetActive(false);
            State.Gold = 25;
            SetOwner(2);
            break;
        }
        case 5: {
            auto* right = root->FindChild("Right");
            auto* marker = right ? right->FindChild("Marker") : nullptr;
            if (!marker || !scene->DestroyGameObject(marker))
                throw std::runtime_error("Cannot destroy marker");
            State.Health -= 10;
            SetOwner(0);
            break;
        }
        case 6:
            State.Health -= 10;
            break;
        default:
            return;
        }
        _completed = action;
        _report = true;
    }
};
GAMESPROUT_SCRIPT(Rules)
