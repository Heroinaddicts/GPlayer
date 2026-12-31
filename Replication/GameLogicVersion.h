#pragma once
#include "GameLogicSymbol.h"
#include <GameSproutFramework/FrameworkApi.h>

namespace GPlayer {
enum class GameLogicTarget : unsigned { Server = 1, Client = 2 };
enum class FrameworkMarker { Current, VersionMismatch, TargetMismatch };

inline constexpr char FrameworkVersionError[] = "GameLogic Framework version mismatch. Rebuild GameLogic with the matching SDK.";
inline constexpr char ClientTargetError[] = "GameLogic Framework target mismatch. Expected a client build.";

// Check the image itself before resolving a project host or registering scripts.
inline FrameworkMarker CheckFrameworkMarker(void* library, GameLogicTarget expected) {
    if (!library) return FrameworkMarker::VersionMismatch;
    using Query = unsigned (*)() noexcept;
    const auto version = reinterpret_cast<Query>(GameLogicSymbol(library, "GetGameSproutFrameworkVersion"));
    if (!version || version() != GFramework::FrameworkModuleVersion) return FrameworkMarker::VersionMismatch;
    const auto target = reinterpret_cast<Query>(GameLogicSymbol(library, "GetGameSproutFrameworkTarget"));
    if (!target || target() != static_cast<unsigned>(expected)) return FrameworkMarker::TargetMismatch;
    const bool server = GameLogicSymbol(library, "GetGameSproutServerTarget") != nullptr;
    const bool client = GameLogicSymbol(library, "GetGameSproutClientTarget") != nullptr;
    if (server == client || server != (expected == GameLogicTarget::Server)) return FrameworkMarker::TargetMismatch;
    return FrameworkMarker::Current;
}
}
