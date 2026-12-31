#pragma once
#include <GameSproutFramework/Scripts.h>
#include <cstdio>
#include <fstream>
#include <stdexcept>

// Only this process reads the local test driver. The client receives one
// ordered byte after each operation and verifies its own authored scene.
class Rules final : public GFramework::ServerScript {
    friend struct GRuntime::Internal::GameplayFactory<Rules>;
    explicit Rules(GRuntime::IGRuntime*) {}

    int _completed = 0;
    bool _report = true;

    bool Initialize(GRuntime::IGRuntime* runtime) override {
        auto* services = GFramework::GetServices(runtime);
        if (!services || !services->GetLogService() || !services->GetServerService() ||
            services->GetClientService() || !services->GetDBService() || !services->GetRedisService()) return false;
        services->GetLogService()->LogAsync(44, "server-ready");
        return true;
    }

    bool Launch(GRuntime::IGRuntime* runtime) override {
        auto* scene = runtime->GetScene(0);
        auto* root = scene ? scene->FindChild("Hero") : nullptr;
        auto* child = root ? root->FindChild("StartupOnly") : nullptr;
        return child && scene->DestroyGameObject(child);
    }

    void FixedUpdate(GRuntime::IGRuntime* runtime, float step) override {
        if (_report) {
            if (!_completed) {
                const auto hz = runtime->GetProjectSettings().SimulationHz;
                std::printf("SERVER_FIXED_HZ %u\n", step == 1.f / hz ? unsigned(hz) : 0u);
            }
            std::printf("RULE %d\n", _completed);
            std::fflush(stdout);
            std::ofstream("rule-reports.txt", std::ios::app) << _completed << '\n';
            if (_completed) {
                const auto barrier = static_cast<unsigned char>(_completed);
                GFramework::GetServices(runtime)->GetServerService()->BroadcastToPlayers(&barrier, 1);
            }
            _report = false;
        }
        int action = 0;
        if (!(std::ifstream("rule-step.txt") >> action) || action != _completed + 1) return;
        auto* scene = runtime->GetScene(0);
        auto* root = scene ? scene->FindChild("Hero") : nullptr;
        if (!root) throw std::runtime_error("Missing local server root");
        switch (action) {
        case 1:
            if (!scene->CreateGameObject("Left", root) || !scene->CreateGameObject("Right", root))
                throw std::runtime_error("Cannot create branches");
            break;
        case 2: {
            auto* item = scene->CreateGameObject("Marker", root->FindChild("Left"));
            if (!item) throw std::runtime_error("Cannot create marker");
            item->GetTransform()->SetLocalPosition({100000.0005, 2.0, 1.0});
            break;
        }
        case 3:
            root->SetActive(false);
            break;
        case 4: {
            auto* left = root->FindChild("Left");
            auto* marker = left ? left->FindChild("Marker") : nullptr;
            if (!marker || !marker->SetParent(root->FindChild("Right"), false))
                throw std::runtime_error("Cannot reparent marker");
            marker->SetActive(false);
            break;
        }
        case 5: {
            auto* right = root->FindChild("Right");
            auto* marker = right ? right->FindChild("Marker") : nullptr;
            if (!marker || !scene->DestroyGameObject(marker))
                throw std::runtime_error("Cannot destroy marker");
            break;
        }
        case 6:
            root->SetActive(true);
            break;
        default:
            return;
        }
        _completed = action;
        _report = true;
    }
};
GAMESPROUT_SERVER_SCRIPT(Rules)
