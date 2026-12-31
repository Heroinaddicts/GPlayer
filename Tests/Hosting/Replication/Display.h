#pragma once
#include <GameSproutFramework/Scripts.h>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <vector>

class Display final : public GFramework::ClientScript {
    friend struct GRuntime::Internal::GameplayFactory<Display>;
    explicit Display(GRuntime::IGRuntime*) {}

    bool _firstStep = true;
    using Barriers = std::vector<unsigned char>;
    std::shared_ptr<Barriers> _pending = std::make_shared<Barriers>();

    static void CheckLocal(GRuntime::IGRuntime* runtime) {
        auto* scene = runtime->GetScene(0);
        auto* root = scene ? scene->FindChild("Hero") : nullptr;
        if (!root || !root->FindChild("StartupOnly") || !root->FindChild("MeshChild0") ||
            !root->FindChild("MeshChild1") || root->FindChild("Left") || root->FindChild("Right"))
            throw std::runtime_error("Local scene altered by the server");
    }

    bool Initialize(GRuntime::IGRuntime* runtime) override {
        auto* services = GFramework::GetServices(runtime);
        auto* client = services ? services->GetClientService() : nullptr;
        if (!client || !services->GetLogService() || services->GetServerService() ||
            services->GetDBService() || services->GetRedisService() || client->GetLocalPlayer()) return false;
        services->GetLogService()->LogAsync(43, "client-ready");
        // One byte per test barrier. Multiple writes can arrive in one callback.
        client->RegistReceiver([pending = _pending](const void* data, int size) {
            const auto* bytes = static_cast<const unsigned char*>(data);
            pending->insert(pending->end(), bytes, bytes + size);
            return size;
        });
        return true;
    }

    bool Launch(GRuntime::IGRuntime* runtime) override {
        CheckLocal(runtime);
        std::printf("INITIAL LOCAL\n");
        std::fflush(stdout);
        return true;
    }

    void FixedUpdate(GRuntime::IGRuntime* runtime, float step) override {
        for (const auto barrier : *_pending) {
            CheckLocal(runtime);
            std::printf("LOCAL %d\n", int(barrier));
            std::fflush(stdout);
        }
        _pending->clear();
        if (!_firstStep) return;
        _firstStep = false;
        const auto hz = runtime->GetProjectSettings().SimulationHz;
        std::printf("CLIENT_FIXED_HZ %u\n", step == 1.f / hz ? unsigned(hz) : 0u);
        std::fflush(stdout);
    }
};
GAMESPROUT_CLIENT_SCRIPT(Display)
