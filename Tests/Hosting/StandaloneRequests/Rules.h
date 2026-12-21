#pragma once
#include <GameSproutFramework/Scripts.h>
#include "GameLogic.attributes.h"
#include "GateRequests.h"

class Rules final : public GameSproutFramework::ServerScript<GateState> {
    friend struct GRuntime::Internal::GameplayFactory<Rules>;
    GameSproutFramework::AttributeSubscription _guard, _observer;
    int _commits = 0;

    explicit Rules(GRuntime::IGRuntime*) {
        _guard = Validate<&GateState::Uses>([](int, int after) { return after <= 1; });
        _observer = OnChanged<&GateState::Uses>([this](int before, int after) {
            const auto committed = ReadState();
            GateTest::Check(before == 0 && after == 1 && committed.IsOpen && committed.Uses == 1,
                            "partial commit");
            ++_commits;
            GateTest::Trace("committed both fields");
        });
    }

    void OnInitialized(GRuntime::IGRuntime*) override {
        using namespace GameSproutFramework;
        const bool registered = Handle<OpenGate>([this](const Caller& caller, const OpenGate& request) -> Reply {
            GateTest::Check(caller.Standalone() && caller.Player() == PlayerHandle{1, 1}, "wrong caller");
            GateTest::Check(request.Note == "gate", "delivered after destroy or stop");
            const auto before = ReadState();
            GateTest::Check(!before.IsOpen && !before.Uses && !_commits, "leaked or repeated edit");
            // Every attempt writes both fields, even if this action will fail.
            State.IsOpen = true;
            State.Uses += 1;
            switch (request.Key) {
            case 1:
                GateTest::Trace("handled reject");
                return Reply::Reject("TooFar");
            case 2:
                State.Uses = 2;
                GateTest::Trace("handled invalid");
                return Reply::Accept();
            case 3:
                GateTest::Trace("handled exception");
                throw std::runtime_error("fixture handler failure");
            case 7:
                GateTest::Trace("handled accept");
                return Reply::Accept();
            default:
                return Reply::Reject("Unexpected key");
            }
        });
        GateTest::Check(registered, "handler registration failed");
    }
};
GAMESPROUT_SCRIPT(Rules)
