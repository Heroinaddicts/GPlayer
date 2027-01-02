#include "../../Api/ReplicationWire.h"
#include <GameSproutFramework/ConfigData.hpp>
#include <array>

// Emit only in the Linux server executable. A strong hidden symbol prevents
// duplicate emitters without adding a public export. Keep it through --gc-sections.
[[gnu::section(".gswire"), gnu::used, gnu::retain, gnu::aligned(1), gnu::visibility("hidden")]]
extern constexpr char GameSproutReplicationWireMarker[] = GPLAYER_REPLICATION_WIRE_TAG;

static_assert(sizeof(GameSproutReplicationWireMarker) == sizeof(GPlayer::ReplicationWireTag));

// ServerMain publishes this service even though its presence is independent
// of the transport version. The template must support it before packaging.
[[gnu::section(".gsconfig"), gnu::used, gnu::retain, gnu::aligned(1), gnu::visibility("hidden")]]
extern constexpr auto GameSproutConfigMarker = std::to_array(GFramework::IConfigData::ServiceName);

static_assert(sizeof(GameSproutConfigMarker) == sizeof(GFramework::IConfigData::ServiceName));
