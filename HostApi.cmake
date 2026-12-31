include_guard(GLOBAL)

if(NOT TARGET GRuntime::GRuntimeApi)
    include("${CMAKE_CURRENT_LIST_DIR}/../GRuntime/GRuntime.cmake")
endif()

if(NOT TARGET GameSproutHost::Api)
    add_library(GameSproutHostApi INTERFACE
        "${CMAKE_CURRENT_LIST_DIR}/Api/GameSproutHost/ClientHostApi.h"
        "${CMAKE_CURRENT_LIST_DIR}/Api/GameSproutHost/ServerHostApi.h"
        "${CMAKE_CURRENT_LIST_DIR}/Api/ReplicationWire.h")
    add_library(GameSproutHost::Api ALIAS GameSproutHostApi)
    target_include_directories(GameSproutHostApi INTERFACE "${CMAKE_CURRENT_LIST_DIR}/Api")
    target_link_libraries(GameSproutHostApi INTERFACE GRuntime::GRuntimeApi)
endif()
