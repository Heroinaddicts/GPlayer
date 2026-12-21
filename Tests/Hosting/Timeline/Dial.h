#pragma once
#include <GameSproutFramework/Scripts.h>

struct DialPosition { std::int32_t Seat = 0; };
struct DialState { std::int32_t Source = 0, Edges = 0; };
struct DialSignal { std::int32_t Recipient = 0; };
GSF_REQUEST(DialPosition, &DialPosition::Seat)
GSF_REQUEST(DialState, &DialState::Source, &DialState::Edges)
GSF_EVENT(DialSignal, &DialSignal::Recipient)

using Stream = GameSproutFramework::CommandStream<DialPosition, DialState>;
using Result = GameSproutFramework::CommandSnapshot<DialState>;

inline DialState Turn(const DialState& previous, const GameSproutFramework::CommandStep<DialPosition>& step) {
    auto next = previous;
    for (const auto& change : step.Changes) {
        if (change.Pressed & 1) {
            next.Source = change.Value.Seat;
            next.Edges = next.Edges * 10 + 1;
        }
        if (change.Released & 1) next.Edges = next.Edges * 10 + 2;
    }
    return next;
}
