#pragma once

// Literal for the host's fixed control frames and its Linux template marker.
// This protocol version is independent of the GameLogic module ABI.
#define GPLAYER_REPLICATION_WIRE_TAG "GS.REPL.6"

namespace GPlayer {
inline constexpr char ReplicationWireTag[] = GPLAYER_REPLICATION_WIRE_TAG;
}
