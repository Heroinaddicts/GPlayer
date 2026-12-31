cmake_minimum_required(VERSION 3.21)
project(PlayerReplicationAdmission LANGUAGES CXX)
enable_testing()

include("../../HostApi.cmake")
add_subdirectory("../../../GameSproutFramework" Framework)
include("../../Transport.cmake")
add_executable(ReplicationAdmissionChecks AdmissionChecks.cpp MultiplayerChecks.cpp
    ../../Client/LocalMultiplayer.cpp)
target_link_libraries(ReplicationAdmissionChecks PRIVATE GameSproutHostTransport Foundation::StandaloneNet)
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

set(marker_targets ReplicationMarker InvalidReplicationMarker DualHostMarker OldDualHostMarker
    UnmarkedDualHost SingleHostMarker ServerMarker ServerOnlyMarker OtherHostMarker
    MissingTargetMarker BadTargetMarker BothTargetNames MissingTargetName)
foreach(marker IN LISTS marker_targets)
    add_library(${marker} SHARED ReplicationMarker.cpp)
    target_link_libraries(${marker} PRIVATE GameSproutFramework::Framework GameSproutHost::Api)
endforeach()
target_compile_definitions(InvalidReplicationMarker PRIVATE GAMESPROUT_INVALID_TEST_MARKER=1)
target_compile_definitions(DualHostMarker PRIVATE TEST_SERVER_HOST TEST_CLIENT_HOST)
target_compile_definitions(OldDualHostMarker PRIVATE TEST_SERVER_HOST TEST_CLIENT_HOST GAMESPROUT_INVALID_TEST_MARKER=1)
target_compile_definitions(UnmarkedDualHost PRIVATE TEST_SERVER_HOST TEST_CLIENT_HOST TEST_NO_MARKER)
target_compile_definitions(SingleHostMarker PRIVATE TEST_CLIENT_HOST)
target_compile_definitions(ServerMarker PRIVATE TEST_SERVER_TARGET)
target_compile_definitions(ServerOnlyMarker PRIVATE TEST_SERVER_TARGET TEST_SERVER_HOST)
target_compile_definitions(OtherHostMarker PRIVATE TEST_SERVER_HOST)
target_compile_definitions(MissingTargetMarker PRIVATE TEST_NO_TARGET)
target_compile_definitions(BadTargetMarker PRIVATE TEST_BAD_TARGET)
target_compile_definitions(BothTargetNames PRIVATE TEST_BOTH_TARGETS)
target_compile_definitions(MissingTargetName PRIVATE TEST_MISSING_TARGET_NAME)
add_dependencies(ReplicationAdmissionChecks ${marker_targets})
add_test(NAME Player.ReplicationModuleVersion COMMAND ReplicationAdmissionChecks
    --version-check "$<TARGET_FILE:ReplicationMarker>" "$<TARGET_FILE:InvalidReplicationMarker>"
    "$<TARGET_FILE:DualHostMarker>" "$<TARGET_FILE:OldDualHostMarker>"
    "$<TARGET_FILE:UnmarkedDualHost>" "$<TARGET_FILE:SingleHostMarker>"
    "$<TARGET_FILE:ServerMarker>" "$<TARGET_FILE:ServerOnlyMarker>" "$<TARGET_FILE:OtherHostMarker>"
    "$<TARGET_FILE:MissingTargetMarker>" "$<TARGET_FILE:BadTargetMarker>"
    "$<TARGET_FILE:BothTargetNames>" "$<TARGET_FILE:MissingTargetName>")

if(CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$")
    add_library(DependentGameLogic SHARED DependentGameLogic.cpp)
    target_link_libraries(DependentGameLogic PRIVATE ReplicationMarker)
    add_executable(LauncherPipeChecks LauncherPipeChecks.cpp
        ../../Client/LocalMultiplayer.cpp)
    target_link_libraries(LauncherPipeChecks PRIVATE GameSproutHostTransport Foundation::StandaloneNet)
    add_dependencies(LauncherPipeChecks DependentGameLogic)
    add_test(NAME Player.LauncherPipe COMMAND LauncherPipeChecks "$<TARGET_FILE:ReplicationMarker>")
    add_test(NAME Player.GameLogicExports COMMAND LauncherPipeChecks
        "$<TARGET_FILE:DependentGameLogic>" "$<TARGET_FILE:ReplicationMarker>")
    set_tests_properties(Player.LauncherPipe Player.GameLogicExports PROPERTIES TIMEOUT 5)
endif()
