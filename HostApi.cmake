include_guard(GLOBAL)

if(NOT TARGET GRuntime::GRuntimeApi)
    include("${CMAKE_CURRENT_LIST_DIR}/../GRuntime/GRuntime.cmake")
endif()

if(NOT TARGET GameSproutHost::Api)
    add_library(GameSproutHostApi INTERFACE)
    add_library(GameSproutHost::Api ALIAS GameSproutHostApi)
    target_include_directories(GameSproutHostApi INTERFACE "${CMAKE_CURRENT_LIST_DIR}/Api")
    target_link_libraries(GameSproutHostApi INTERFACE GRuntime::GRuntimeApi)
endif()
