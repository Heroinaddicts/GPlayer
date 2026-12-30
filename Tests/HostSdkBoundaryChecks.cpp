#include <GameSproutHost/ClientHostApi.h>
#include <GameSproutHost/ServerHostApi.h>
#include <string_view>
#include <type_traits>

#if defined(__GRHIApi_h__)
#error The public host SDK must not include GRHI headers.
#endif

using namespace GameSproutHost;

static_assert(ServerHostABIVersion == 1);
static_assert(std::string_view(ServerHostEntryName) == "GetGameSproutServerHost");
static_assert(std::is_trivially_copyable_v<ServerHostLaunch>);
static_assert(std::is_trivially_copyable_v<ServerHostStatus>);
static_assert(ServerHostAPI{}.Version == ServerHostABIVersion);
static_assert(ServerHostStatus{}.State == ServerHostState::Failed);

static_assert(ClientHostABIVersion == 2);
static_assert(Application::ServiceName == "GameSproutHost.Application.1");
static_assert(!std::is_base_of_v<Application, IFramePacingControl> &&
    !std::is_base_of_v<IFramePacingControl, Application>);
static_assert(std::has_virtual_destructor_v<IFramePacingControl>);
static_assert(std::string_view(ClientHostEntryName) == "GetGameSproutClientHost");
static_assert(std::is_trivially_copyable_v<ClientHostLaunch>);
static_assert(std::is_trivially_copyable_v<ClientHostStatus>);
static_assert(ClientHostAPI{}.Version == ClientHostABIVersion);
static_assert(ClientHostStatus{}.State == ClientHostState::Failed);

int main() {}
