#pragma once
#include <GameSproutFramework/Schema.h>

struct GS_STATE GateState {
    GS_ATTRIBUTE(Relevant) bool IsOpen = false;
    GS_ATTRIBUTE(Relevant) int OpenedBy = 0;
    GS_ATTRIBUTE(ServerOnly) int Commits = 0;
};
