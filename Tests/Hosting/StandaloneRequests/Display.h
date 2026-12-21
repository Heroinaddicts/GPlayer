#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include "GateRequests.h"

class Display final : public GameSproutFramework::ClientScript<GateState> {
    friend struct GRuntime::Internal::GameplayFactory<Display>;
    explicit Display(GRuntime::IGRuntime*) {}

    int _frame = 0;
    int _stage = 0;
    bool _waiting = false;
    bool _child = false;
    bool _queued = false;

    void OnInitialized(GRuntime::IGRuntime* runtime) override {
        _child = GetGameObject()->GetName() == "StartupOnly";
        GateTest::Check(runtime->GetScriptExecutionDomain() == GRuntime::ScriptExecutionDomain::Standalone &&
                        !HasReplica() && !Players(), "unexpected multiplayer domain");
        if (!_child) GateTest::Trace("standalone");
    }

    template<class Action>
    void Send(Action action, const char* sent, const char* reason, const char* result) {
        _waiting = true;
        auto pending = Request(action, [this, reason, result](GameSproutFramework::Reply reply) {
            GateTest::Check(_waiting, "repeated reply");
            if (reply.Reason() != reason || reply.Accepted() != (reason[0] == '\0')) {
                std::printf("GSQ expected '%s', received '%s'\n", reason, reply.Reason().c_str());
                GateTest::Check(false, "unexpected reply");
            }
            _waiting = false;
            ++_stage;
            GateTest::Trace(result);
        });
        GateTest::Check(pending && pending.Id() && pending.Error().empty() && _waiting, "not deferred");
        GateTest::Check(Retry(pending), "cannot retry pending request");
        GateTest::Trace(sent);
    }

    void QueueBeforeRelease(const char* action) {
        auto pending = Request(OpenGate{7, action}, [](GameSproutFramework::Reply) {
            GateTest::Trace("late reply");
        });
        GateTest::Check(pending && pending.Id() && !_queued, "invalid final submission");
        _queued = true;
        GateTest::Trace(action);
    }

    void Update(GRuntime::IGRuntime* runtime, float) override {
        if (_child) {
            QueueBeforeRelease("queued destroy");
            auto* self = GetGameObject();
            GateTest::Check(self->GetScene()->DestroyGameObject(self), "child removal failed");
            return;
        }

        ++_frame;
        if (_waiting) return;
        // Check the projection at the next callback boundary, independently
        // from the result that completed the request.
        const bool open = _stage >= 4;
        GateTest::Check(State.IsOpen == open && State.Uses == int(open), "incorrect client projection");
        switch (_stage) {
        case 0:
            Send(OpenGate{1, "gate"}, "sent reject", "TooFar", "reply TooFar");
            break;
        case 1:
            Send(OpenGate{2, "gate"}, "sent invalid", "State rejected", "reply State rejected");
            break;
        case 2:
            Send(OpenGate{3, "gate"}, "sent exception", "Handler exception", "reply Handler exception");
            break;
        case 3:
            GateTest::Trace("view closed 0");
            Send(OpenGate{7, "gate"}, "sent accept", "", "reply accepted");
            break;
        case 4:
            GateTest::Trace("view open 1");
            Send(Ping{}, "sent unhandled", "Request not handled", "unhandled");
            break;
        case 5: {
            auto* child = GetGameObject()->FindChild("StartupOnly");
            GateTest::Check(child != nullptr, "missing fixture child");
            // Attach the same two scripts on a different object. Its queued
            // work must be retired while the main script keeps advancing.
            std::string error;
            for (const char* guid : {"100112233445566778899aabbccddeef", "200112233445566778899aabbccddeef"}) {
                GateTest::Check(runtime->AddScriptComponent(child, guid, {guid, 1}, 0, error) != nullptr,
                                "child script attachment failed");
            }
            ++_stage;
            break;
        }
        }
        if (_frame == 120) {
            GateTest::Check(_stage == 6 && !GetGameObject()->FindChild("StartupOnly"), "cleanup incomplete");
            QueueBeforeRelease("queued stop");
        }
    }

    void OnRelease(GRuntime::IGRuntime*) override {
        GateTest::Check(_queued, "released before last submission");
        GateTest::Trace(_child ? "released child" : "released root");
    }
};
GAMESPROUT_SCRIPT(Display)
