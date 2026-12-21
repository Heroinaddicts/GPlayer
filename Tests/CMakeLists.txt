cmake_minimum_required(VERSION 3.21)
project(GPlayerChecks LANGUAGES CXX)

include("${CMAKE_CURRENT_LIST_DIR}/../HostApi.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../../PreparedResources/PreparedResources.cmake")
add_executable(PlayerProjectSettingsChecks PlayerProjectSettingsChecks.cpp ../PlayerPackage.cpp)
target_include_directories(PlayerProjectSettingsChecks PRIVATE ..)
target_link_libraries(PlayerProjectSettingsChecks PRIVATE ObjectDocument::ObjectDocument
    PreparedResources::PreparedResources GRuntime::GRuntimeApi)
target_compile_definitions(PlayerProjectSettingsChecks PRIVATE
    RUNTIME_LIBRARY_DIRECTORY="$<TARGET_FILE_DIR:GRuntime::GRuntime>")

enable_testing()
add_test(NAME Player.ProjectSettings COMMAND PlayerProjectSettingsChecks)
set_tests_properties(Player.ProjectSettings PROPERTIES TIMEOUT 30)

add_executable(PlayerPhysicsLaunchChecks PhysicsLaunchChecks.cpp)
target_link_libraries(PlayerPhysicsLaunchChecks PRIVATE GameSproutHost::Api)
add_test(NAME Player.PhysicsLaunch COMMAND PlayerPhysicsLaunchChecks)

add_executable(PlayerHostSdkBoundaryChecks HostSdkBoundaryChecks.cpp)
target_link_libraries(PlayerHostSdkBoundaryChecks PRIVATE GameSproutHost::Api)
add_test(NAME Player.HostContract.SdkBoundary COMMAND PlayerHostSdkBoundaryChecks)

add_executable(PlayerFramePacingChecks FramePacingChecks.cpp ../FramePacing.cpp)
target_link_libraries(PlayerFramePacingChecks PRIVATE GameSproutHost::Api)
add_test(NAME Player.FramePacing COMMAND PlayerFramePacingChecks)

if((WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$") AND NOT GRUNTIME_STATIC)
    add_subdirectory(ServerHost)
    add_subdirectory(Multiplayer)
endif()
