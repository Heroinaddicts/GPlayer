#include "../../Api/ReplicationWire.h"

// Emit only in the Linux server executable. A strong hidden symbol prevents
// duplicate emitters without adding a public export. Keep it through --gc-sections.
[[gnu::section(".gswire"), gnu::used, gnu::retain, gnu::aligned(1), gnu::visibility("hidden")]]
extern constexpr char GameSproutReplicationWireMarker[] = GPLAYER_REPLICATION_WIRE_TAG;

static_assert(sizeof(GameSproutReplicationWireMarker) == sizeof(GPlayer::ReplicationWireTag));
