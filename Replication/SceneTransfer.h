#pragma once

#include "../Api/ReplicationWire.h"
#include <GameSproutFramework/Replication.h>
#include <algorithm>
#include <optional>

namespace GPlayer::Admission {
using Token = GameSproutFramework::SceneTransferToken;
inline constexpr std::string_view Start = GPLAYER_REPLICATION_WIRE_TAG " START ";
inline constexpr std::string_view Complete = GPLAYER_REPLICATION_WIRE_TAG " COMPLETE ";
inline constexpr std::string_view ClientSceneReady = GPLAYER_REPLICATION_WIRE_TAG " CLIENT_SCENE_READY ";
inline constexpr std::string_view Ready = GPLAYER_REPLICATION_WIRE_TAG " READY ";
inline constexpr std::size_t TokenBytes = 4 * sizeof(std::uint64_t);

// Host controls refer to a specific Framework page. Encode the four IDs
// explicitly in network order, independent of struct padding or host ABI.
inline std::vector<std::uint8_t> Control(std::string_view kind, Token token) {
    std::vector<std::uint8_t> frame;
    frame.reserve(kind.size() + TokenBytes);
    frame.insert(frame.end(), kind.begin(), kind.end());
    for (const auto id : {token.World, token.Connection, token.Epoch, token.Sequence})
        for (int shift = 56; shift >= 0; shift -= 8)
            frame.push_back(static_cast<std::uint8_t>(id >> shift));
    return frame;
}

inline std::optional<Token> ReadControl(std::span<const std::uint8_t> bytes, std::string_view kind) {
    if (bytes.size() != kind.size() + TokenBytes || !std::ranges::equal(kind, bytes.first(kind.size())))
        return {};
    Token token{};
    auto offset = kind.size();
    for (auto* id : {&token.World, &token.Connection, &token.Epoch, &token.Sequence}) {
        for (unsigned i = 0; i < 8; ++i) *id = (*id << 8) | bytes[offset++];
        if (!*id) return {};
    }
    return token;
}
}
