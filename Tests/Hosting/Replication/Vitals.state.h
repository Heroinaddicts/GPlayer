#pragma once
#include <GameSproutFramework/Schema.h>

struct GS_STATE Vitals {
    GS_ATTRIBUTE(Relevant) float Health = 100;
    GS_ATTRIBUTE(Owner) int Gold = 0;
    GS_ATTRIBUTE(ServerOnly) int PrivateCount = 0;
};
