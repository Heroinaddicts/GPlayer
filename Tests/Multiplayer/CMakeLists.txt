cmake_minimum_required(VERSION 3.21)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PlayerMultiplayerTests LANGUAGES CXX)
    enable_testing()
    include("${CMAKE_CURRENT_LIST_DIR}/../../HostApi.cmake")
endif()

if(APPLE)
    set(fixture_type SHARED)
else()
    set(fixture_type MODULE)
endif()
function(gplayer_add_multiplayer_fixture target folder)
    add_library(${target} ${fixture_type} Multiplayer.cpp ../ServerHost/EmptyGameLogic.cpp)
    target_link_libraries(${target} PRIVATE GameSproutHost::Api)
    if(WIN32)
        target_link_libraries(${target} PRIVATE ws2_32)
        set_target_properties(${target} PROPERTIES PREFIX "")
    endif()
    set_target_properties(${target} PROPERTIES
        OUTPUT_NAME GameLogic
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${folder}/$<CONFIG>"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${folder}/$<CONFIG>"
        ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/${folder}/$<CONFIG>")
endfunction()

gplayer_add_multiplayer_fixture(PlayerMultiplayerFixture Fixture)
gplayer_add_multiplayer_fixture(PlayerMultiplayerServerFixture ServerFixture)
target_compile_definitions(PlayerMultiplayerServerFixture PRIVATE TEST_SERVER_TARGET)
add_dependencies(PlayerMultiplayerFixture PlayerMultiplayerServerFixture)

add_executable(PlayerMultiplayerChecks MultiplayerChecks.cpp)
target_link_libraries(PlayerMultiplayerChecks PRIVATE GameSproutHost::Api)
if(WIN32)
    target_link_libraries(PlayerMultiplayerChecks PRIVATE ws2_32)
endif()
add_dependencies(PlayerMultiplayerChecks PlayerMultiplayerFixture)
if(TARGET GRuntime)
    add_dependencies(PlayerMultiplayerChecks GRuntime)
endif()
add_test(NAME Player.HostContract.Multiplayer COMMAND PlayerMultiplayerChecks
    "$<TARGET_FILE_DIR:GRuntime::GRuntime>" "$<TARGET_FILE:PlayerMultiplayerFixture>" "$<TARGET_FILE:PlayerMultiplayerServerFixture>")
set_tests_properties(Player.HostContract.Multiplayer PROPERTIES TIMEOUT 60)
