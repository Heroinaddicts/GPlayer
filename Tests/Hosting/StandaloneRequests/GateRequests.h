#pragma once
#include <GameSproutFramework/Requests.h>
#include <cstdio>
#include <stdexcept>

struct OpenGate {
    std::int32_t Key = 0;
    std::string Note;
};
GSF_REQUEST(OpenGate, &OpenGate::Key, &OpenGate::Note)

struct Ping {};
GSF_REQUEST(Ping)

namespace GateTest {
inline void Trace(const char* event) {
    std::printf("GSQ %s\n", event);
    std::fflush(stdout);
}
inline void Check(bool valid, const char* message) {
    if (valid) return;
    Trace(message);
    throw std::runtime_error(message);
}
}
