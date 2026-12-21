#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include "Commands.h"
#include <fstream>
#include <stdexcept>

class Rules final : public GameSproutFramework::ServerScript<GateState> {
    friend struct GRuntime::Internal::GameplayFactory<Rules>;
    GameSproutFramework::AttributeSubscription _guard;
    bool _near = false;

    explicit Rules(GRuntime::IGRuntime*) {
        _guard = Validate<&GateState::Commits>([](int, int value) { return value == 1; });
    }

    void OnInitialized(GRuntime::IGRuntime*) override {
        using namespace GameSproutFramework;
        if (!Handle<OpenGate>([this](const Caller& caller, const OpenGate& request) -> Reply {
            const auto who = caller.Player();
            const auto players = Players();
            if (caller.Standalone() || !who || players.Find(who.Seat) != who || request.Note != "gate")
                return Reply::Reject("Wrong caller");
            auto* actor = CurrentRuntime()->QueryGameObject(players.ControlledObject(who));
            if (!actor) return Reply::Reject("Missing player");
            const auto delta = actor->GetTransform()->GetWorldMatrix().Translation() -
                               GetGameObject()->GetTransform()->GetWorldMatrix().Translation();
            const auto before = ReadState();
            std::ofstream("gate.log", std::ios::app) << "TRY " << who.Seat << ' ' << request.Key
                << ' ' << before.IsOpen << ' ' << before.OpenedBy << ' ' << before.Commits << '\n';
            if (delta.X * delta.X + delta.Y * delta.Y + delta.Z * delta.Z > 4)
                return Reply::Reject("TooFar");
            if (before.IsOpen) return Reply::Reject("AlreadyOpen");

            // Deliberately stage edits before the three failure paths to verify atomic rollback.
            State.IsOpen = true;
            State.OpenedBy = int(who.Seat);
            State.Commits += 1;
            if (request.Key == 1) return Reply::Reject("WrongKey");
            if (request.Key == 2) State.Commits += 1;
            if (request.Key == 3) throw std::runtime_error("fixture failure");
            return Reply::Accept();
        })) throw std::runtime_error("Cannot register OpenGate");
    }

    void FixedUpdate(GRuntime::IGRuntime* runtime, float) override {
        auto players = Players();
        auto* gate = GetGameObject();
        const auto p = gate->GetTransform()->GetWorldMatrix().Translation();
        for (int seat = 1; seat <= 3; ++seat) {
            const auto who = players.Find(seat);
            if (!who) continue;
            const double distance = seat == 2 && !_near ? 8.0 : 1.0;
            if (!players.HasControl(who)) {
                auto* actor = gate->GetScene()->CreateGameObject("Visitor");
                if (!actor || !players.GrantControl(who, actor->GetInstanceID()))
                    throw std::runtime_error("Cannot create visitor");
                actor->GetTransform()->SetLocalPosition({p.X + distance, p.Y, p.Z});
                continue;
            }
            // The harness moves seat two only on the authority. Clients never see this file.
            if (seat == 2 && !_near && std::ifstream("approach")) {
                auto* actor = runtime->QueryGameObject(players.ControlledObject(who));
                actor->GetTransform()->SetLocalPosition({p.X + 1, p.Y, p.Z});
                _near = true;
                std::ofstream("gate.log", std::ios::app) << "NEAR\n";
            }
        }
    }
};
GAMESPROUT_SCRIPT(Rules)
