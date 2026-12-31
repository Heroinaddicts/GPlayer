#pragma once
#include "GameLogicVersion.h"
#include <GameSproutHost/ClientHostApi.h>
#include <GameSproutHost/ServerHostApi.h>

namespace GPlayer {
enum class MultiplayerDriver { Project, Framework, Invalid, VersionMismatch, TargetMismatch };

inline MultiplayerDriver ResolveMultiplayerDriver(void* library, GameLogicTarget expected) {
    const auto marker = CheckFrameworkMarker(library, expected);
    if (marker == FrameworkMarker::VersionMismatch) return MultiplayerDriver::VersionMismatch;
    if (marker == FrameworkMarker::TargetMismatch) return MultiplayerDriver::TargetMismatch;
    // A per-target build may only carry the entry point for this role.
    const bool server = GameLogicSymbol(library, GameSproutHost::ServerHostEntryName) != nullptr;
    const bool client = GameLogicSymbol(library, GameSproutHost::ClientHostEntryName) != nullptr;
    if (expected == GameLogicTarget::Server ? server : client) return MultiplayerDriver::Project;
    return (server || client) ? MultiplayerDriver::Invalid : MultiplayerDriver::Framework;
}
}
