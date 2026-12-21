#pragma once
#include <GameSproutFramework/Requests.h>

// No player identity, position, or proposed state on the wire.
struct OpenGate {
    std::int32_t Key = 0;
    std::string Note;
};
GSF_REQUEST(OpenGate, &OpenGate::Key, &OpenGate::Note)
