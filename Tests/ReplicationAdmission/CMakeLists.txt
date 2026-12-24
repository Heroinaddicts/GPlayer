cmake_minimum_required(VERSION 3.21)
project(PlayerReplicationAdmission LANGUAGES CXX)
enable_testing()

include("../../HostApi.cmake")
include("../../../Foundation/StandaloneNet/StandaloneNet.cmake")
add_subdirectory("../../../GameSproutFramework" Framework)
add_executable(ReplicationAdmissionChecks AdmissionChecks.cpp MultiplayerChecks.cpp
    ../../Client/LocalMultiplayer.cpp ../../Replication/LocalReplication.cpp
        ../../Replication/ReliableUdpLink.cpp)
target_link_libraries(ReplicationAdmissionChecks PRIVATE GameSproutHost::Api GameSproutFramework::Replication Foundation::StandaloneNet)
add_test(NAME Player.ReplicationAdmission COMMAND ReplicationAdmissionChecks
    "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationAdmission PROPERTIES TIMEOUT 45)
if(WIN32)
    add_test(NAME Player.ReplicationFrameTiming COMMAND "${CMAKE_COMMAND}"
        "-DCHECKS=$<TARGET_FILE:ReplicationAdmissionChecks>"
        "-DSDK=$<TARGET_FILE_DIR:GRuntime::GRuntime>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/FrameTiming.cmake")
    set_tests_properties(Player.ReplicationFrameTiming PROPERTIES TIMEOUT 60)
endif()
add_test(NAME Player.ReplicationLifecycle COMMAND ReplicationAdmissionChecks
    --lifecycle "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationLifecycle PROPERTIES TIMEOUT 35)
add_test(NAME Player.ReplicationPressure COMMAND ReplicationAdmissionChecks
    --pressure "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationPressure PROPERTIES TIMEOUT 35)
add_test(NAME Player.ReplicationPopulation COMMAND ReplicationAdmissionChecks
    --population "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationPopulation PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
add_test(NAME Player.ReplicationJoinProgress COMMAND ReplicationAdmissionChecks
    --progress "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationJoinProgress PROPERTIES TIMEOUT 40)
add_test(NAME Player.ReplicationInterruptedJoin COMMAND ReplicationAdmissionChecks
    --interrupted "$<TARGET_FILE_DIR:GRuntime::GRuntime>")
set_tests_properties(Player.ReplicationInterruptedJoin PROPERTIES TIMEOUT 30)

add_library(ReplicationMarker SHARED ReplicationMarker.cpp)
add_library(InvalidReplicationMarker SHARED ReplicationMarker.cpp)
target_link_libraries(ReplicationMarker PRIVATE GameSproutFramework::Framework)
target_link_libraries(InvalidReplicationMarker PRIVATE GameSproutFramework::Framework)
target_compile_definitions(InvalidReplicationMarker PRIVATE GAMESPROUT_INVALID_TEST_MARKER=1)
add_dependencies(ReplicationAdmissionChecks ReplicationMarker InvalidReplicationMarker)
add_test(NAME Player.ReplicationModuleVersion COMMAND ReplicationAdmissionChecks
    --version-check "$<TARGET_FILE:ReplicationMarker>" "$<TARGET_FILE:InvalidReplicationMarker>")

if(CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$")
    add_library(DependentGameLogic SHARED DependentGameLogic.cpp)
    target_link_libraries(DependentGameLogic PRIVATE ReplicationMarker)
    add_executable(LauncherPipeChecks LauncherPipeChecks.cpp
        ../../Client/LocalMultiplayer.cpp ../../Replication/LocalReplication.cpp
        ../../Replication/ReliableUdpLink.cpp)
    target_link_libraries(LauncherPipeChecks PRIVATE GameSproutHost::Api GameSproutFramework::Replication Foundation::StandaloneNet)
    add_dependencies(LauncherPipeChecks DependentGameLogic)
    add_test(NAME Player.LauncherPipe COMMAND LauncherPipeChecks "$<TARGET_FILE:ReplicationMarker>")
    add_test(NAME Player.GameLogicExports COMMAND LauncherPipeChecks
        "$<TARGET_FILE:DependentGameLogic>" "$<TARGET_FILE:ReplicationMarker>")
    set_tests_properties(Player.LauncherPipe Player.GameLogicExports PROPERTIES TIMEOUT 5)
endif()
