cmake_minimum_required(VERSION 3.21)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(PlayerServerHostTests LANGUAGES CXX)
    enable_testing()
    include("${CMAKE_CURRENT_LIST_DIR}/../../HostApi.cmake")
endif()

# Keep this test-only GameLogic module outside every SDK, Player and project directory.
if(APPLE)
    set(fixture_type SHARED)
else()
    set(fixture_type MODULE)
endif()
add_library(PlayerServerHostFixture ${fixture_type} ServerHost.cpp EmptyGameLogic.cpp)
target_link_libraries(PlayerServerHostFixture PRIVATE GameSproutHost::Api)
target_compile_definitions(PlayerServerHostFixture PRIVATE TEST_SERVER_TARGET)
if(WIN32)
    target_link_libraries(PlayerServerHostFixture PRIVATE ws2_32)
endif()
set_target_properties(PlayerServerHostFixture PROPERTIES
    OUTPUT_NAME GameLogic
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/Fixture/$<CONFIG>")

if(WIN32)
    set_target_properties(PlayerServerHostFixture PROPERTIES PREFIX "")
endif()

# Exercise the packaged loader without requiring a running Runtime or a socket.
add_library(PlayerWrongScriptAbi ${fixture_type} EmptyGameLogic.cpp)
target_link_libraries(PlayerWrongScriptAbi PRIVATE GameSproutHost::Api)
target_compile_definitions(PlayerWrongScriptAbi PRIVATE TEST_SERVER_TARGET GPLAYER_TEST_WRONG_SCRIPT_ABI=1)
set_target_properties(PlayerWrongScriptAbi PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/InvalidFixture/$<CONFIG>"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/InvalidFixture/$<CONFIG>"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/InvalidFixture/$<CONFIG>")

add_executable(PlayerServerHostChecks ServerHostChecks.cpp)
target_link_libraries(PlayerServerHostChecks PRIVATE GameSproutHost::Api)
if(WIN32)
    target_link_libraries(PlayerServerHostChecks PRIVATE ws2_32)
endif()
add_dependencies(PlayerServerHostChecks PlayerServerHostFixture PlayerWrongScriptAbi)
if(TARGET GRuntime)
    add_dependencies(PlayerServerHostChecks GRuntime)
endif()
add_test(NAME Player.HostContract.ServerHost COMMAND PlayerServerHostChecks
    "$<TARGET_FILE_DIR:GRuntime::GRuntime>" "$<TARGET_FILE:PlayerServerHostFixture>")
set_tests_properties(Player.HostContract.ServerHost PROPERTIES TIMEOUT 30)
add_test(NAME Player.HostContract.ScriptAbi COMMAND PlayerServerHostChecks
    --script-abi "$<TARGET_FILE:PlayerServerHostFixture>" "$<TARGET_FILE:PlayerWrongScriptAbi>")
set_tests_properties(Player.HostContract.ScriptAbi PROPERTIES TIMEOUT 10)
