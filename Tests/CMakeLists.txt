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
add_test(NAME Player.SimulationRate COMMAND PlayerProjectSettingsChecks --simulation-rate)
add_test(NAME Player.PrefabPaths COMMAND PlayerProjectSettingsChecks --prefab-paths)
add_test(NAME Player.ArtifactVersions COMMAND PlayerProjectSettingsChecks --artifact-versions)
add_test(NAME Player.ConfigData COMMAND PlayerProjectSettingsChecks --config-data)
set_tests_properties(Player.ProjectSettings PROPERTIES TIMEOUT 30)
if(WIN32)
    add_test(NAME Player.PackagePaths COMMAND PlayerProjectSettingsChecks --package-paths)
    add_test(NAME Player.PackageSymlink COMMAND PlayerProjectSettingsChecks --package-symlink)
    set_tests_properties(Player.PackageSymlink PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(PlayerDeformationChecks PlayerDeformationChecks.cpp ../PlayerPackage.cpp)
target_include_directories(PlayerDeformationChecks PRIVATE ..)
target_link_libraries(PlayerDeformationChecks PRIVATE ObjectDocument::ObjectDocument
    PreparedResources::PreparedResources GRuntime::GRuntimeApi)
add_test(NAME Player.DeformationAssets COMMAND PlayerDeformationChecks --assets)
foreach(scenario IN ITEMS Deformation ServerLogic)
    add_test(NAME Player.Package${scenario} COMMAND PlayerDeformationChecks
        "$<TARGET_FILE_DIR:GRuntime::GRuntime>" ${scenario})
    set_tests_properties(Player.Package${scenario} PROPERTIES TIMEOUT 30)
endforeach()

if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    if(NOT TARGET Foundation::StandaloneTask)
        include("${CMAKE_CURRENT_LIST_DIR}/../../Foundation/StandaloneTask/StandaloneTask.cmake")
    endif()
    add_executable(PlayerJoinResourcesChecks PlayerJoinResourcesChecks.cpp
        ../Client/JoinResources.cpp ../PlayerPackage.cpp)
    target_include_directories(PlayerJoinResourcesChecks PRIVATE .. ../../GameSproutFramework)
    target_link_libraries(PlayerJoinResourcesChecks PRIVATE ObjectDocument::ObjectDocument
        PreparedResources::PreparedResources GRuntime::GRuntimeApi Foundation::StandaloneTask)
    add_test(NAME Player.JoinResources.Plan COMMAND PlayerJoinResourcesChecks --plan)
    add_test(NAME Player.JoinResources.TexturePrefetch COMMAND PlayerJoinResourcesChecks --texture-prefetch)
    foreach(scenario IN ITEMS Resident Failure Cancel Startup MissingScene)
        add_test(NAME Player.JoinResources.${scenario} COMMAND PlayerJoinResourcesChecks
            "$<TARGET_FILE_DIR:GRuntime::GRuntime>" ${scenario})
        set_tests_properties(Player.JoinResources.${scenario} PROPERTIES TIMEOUT 35)
    endforeach()
endif()

add_executable(PlayerPhysicsLaunchChecks PhysicsLaunchChecks.cpp)
target_include_directories(PlayerPhysicsLaunchChecks PRIVATE ../../GameSproutFramework)
target_link_libraries(PlayerPhysicsLaunchChecks PRIVATE GameSproutHost::Api)
add_test(NAME Player.PhysicsLaunch COMMAND PlayerPhysicsLaunchChecks)

add_executable(PlayerHostSdkBoundaryChecks HostSdkBoundaryChecks.cpp)
target_link_libraries(PlayerHostSdkBoundaryChecks PRIVATE GameSproutHost::Api)
add_test(NAME Player.HostContract.SdkBoundary COMMAND PlayerHostSdkBoundaryChecks)

find_package(Threads REQUIRED)
add_executable(PlayerFramePacingChecks FramePacingChecks.cpp ../FramePacing.cpp)
target_link_libraries(PlayerFramePacingChecks PRIVATE GameSproutHost::Api Threads::Threads)
add_test(NAME Player.FramePacing COMMAND PlayerFramePacingChecks)

if((WIN32 OR CMAKE_SYSTEM_NAME MATCHES "^(Darwin|Linux)$") AND NOT GRUNTIME_STATIC)
    add_subdirectory(ServerHost)
    add_subdirectory(Multiplayer)
endif()
