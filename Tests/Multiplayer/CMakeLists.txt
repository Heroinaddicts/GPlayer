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
add_library(PlayerMultiplayerFixture ${fixture_type} Multiplayer.cpp ../ServerHost/EmptyGameLogic.cpp)
target_link_libraries(PlayerMultiplayerFixture PRIVATE GameSproutHost::Api)
if(WIN32)
    target_link_libraries(PlayerMultiplayerFixture PRIVATE ws2_32)
endif()
set_target_properties(PlayerMultiplayerFixture PROPERTIES
    OUTPUT_NAME GameLogic
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>")

if(WIN32)
    set_target_properties(PlayerMultiplayerFixture PROPERTIES PREFIX "")
endif()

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
    "$<TARGET_FILE_DIR:GRuntime::GRuntime>" "$<TARGET_FILE:PlayerMultiplayerFixture>")
set_tests_properties(Player.HostContract.Multiplayer PROPERTIES TIMEOUT 60)
