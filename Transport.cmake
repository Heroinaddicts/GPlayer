include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/HostApi.cmake")
if(NOT TARGET Foundation::StandaloneNet)
    include("${CMAKE_CURRENT_LIST_DIR}/../Foundation/StandaloneNet/StandaloneNet.cmake")
endif()
# Only this optional adapter needs the host's public launch/status types.
# Neither the session nor the script SDK links the transport or GPlayer.
set(transport_dir "${CMAKE_CURRENT_LIST_DIR}/../GameSproutFramework/Transport")
add_library(GameSproutHostTransport STATIC
    "${transport_dir}/ServiceLink.cpp" "${transport_dir}/ServiceLink.h"
    "${transport_dir}/ReliableUdpLink.cpp" "${transport_dir}/ReliableUdpLink.h"
    "${transport_dir}/Admission.h" "${transport_dir}/AdmissionTicket.h"
    "${transport_dir}/StartupResources.h")
target_link_libraries(GameSproutHostTransport PUBLIC GameSproutHost::Api GFramework::Services
    PRIVATE Foundation::StandaloneNet)
unset(transport_dir)
