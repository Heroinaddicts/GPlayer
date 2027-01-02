# Consume the project library as a standalone, prebuilt artifact. Do not compile
# project or Runtime private implementation files into either production target.
set(GAMESPROUT_SERVER_TEST_GAMELOGIC "" CACHE FILEPATH "Path to the standalone server sample GameLogic library")
if(NOT EXISTS "${GAMESPROUT_SERVER_TEST_GAMELOGIC}" OR IS_DIRECTORY "${GAMESPROUT_SERVER_TEST_GAMELOGIC}")
    message(FATAL_ERROR "Set GAMESPROUT_SERVER_TEST_GAMELOGIC to the prebuilt sample GameLogic library")
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(ServerFixture BuildPackage.cpp)
target_include_directories(ServerFixture PRIVATE ../..)
target_link_libraries(ServerFixture PRIVATE ObjectDocument::ObjectDocument
    PreparedResources::PreparedResources GRuntime::GRuntimeApi)
set_target_properties(GameSproutServer PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/ServerPackage")
set(test_logic_name "${CMAKE_SHARED_LIBRARY_PREFIX}GameLogic${CMAKE_SHARED_LIBRARY_SUFFIX}")
add_custom_target(ServerHostingPackage ALL
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${GAMESPROUT_SERVER_TEST_GAMELOGIC}"
        "$<TARGET_FILE_DIR:GameSproutServer>/${test_logic_name}"
    COMMAND ServerFixture "$<TARGET_FILE_DIR:GameSproutServer>"
    DEPENDS ServerFixture GameSproutServer "${GAMESPROUT_SERVER_TEST_GAMELOGIC}" VERBATIM)
add_test(NAME Server.Hosting COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/check_hosting.py" "$<TARGET_FILE:GameSproutServer>" b102
    ${CMAKE_CROSSCOMPILING_EMULATOR})
set_tests_properties(Server.Hosting PROPERTIES TIMEOUT 90)
if(GAMESPROUT_SERVER_ONLY)
    return()
endif()

if(WIN32)
    add_executable(ServerStepWaitChecks ServerStepWaitChecks.cpp)
    target_compile_features(ServerStepWaitChecks PRIVATE cxx_std_20)
    target_include_directories(ServerStepWaitChecks PRIVATE ../..)
    add_dependencies(ServerHostingPackage ServerStepWaitChecks)
    add_test(NAME Server.StepWait COMMAND ServerStepWaitChecks)
    set_tests_properties(Server.StepWait PROPERTIES TIMEOUT 10)
endif()

add_executable(MultiplayerHudChecks ../MultiplayerHudChecks.cpp)
target_link_libraries(MultiplayerHudChecks PRIVATE GameSproutMultiplayerHud)
add_dependencies(ServerHostingPackage MultiplayerHudChecks)
add_test(NAME Player.MultiplayerHud COMMAND MultiplayerHudChecks)

set(GAMESPROUT_TEST_REPLICATION_COMPILER "" CACHE FILEPATH "Matching GameSproutScriptBuild for the replication test")
set(GAMESPROUT_TEST_HOSTING_SOURCE "" CACHE PATH "Optional GameSproutHosting checkout for the live replication test")
set(GAMESPROUT_TEST_HOSTING_BUNDLE "" CACHE PATH "Directory with GFoundation.exe, Hosting.dll and package-digest.exe")
if(GAMESPROUT_TEST_HOSTING_SOURCE OR GAMESPROUT_TEST_HOSTING_BUNDLE)
    if(NOT WIN32)
        message(FATAL_ERROR "The live Hosting bundle test requires the Windows Hosting SDK")
    endif()
    if(NOT GAMESPROUT_TEST_REPLICATION_COMPILER OR NOT GAMESPROUT_TEST_HOSTING_SOURCE OR NOT GAMESPROUT_TEST_HOSTING_BUNDLE)
        message(FATAL_ERROR "The live replication test needs the compiler, Hosting source and Hosting bundle")
    endif()
    foreach(required IN ITEMS "${GAMESPROUT_TEST_HOSTING_SOURCE}/tests/server_bundle.py"
            "${GAMESPROUT_TEST_HOSTING_BUNDLE}/GFoundation.exe" "${GAMESPROUT_TEST_HOSTING_BUNDLE}/Hosting.dll"
            "${GAMESPROUT_TEST_HOSTING_BUNDLE}/package-digest.exe")
        if(NOT EXISTS "${required}" OR IS_DIRECTORY "${required}")
            message(FATAL_ERROR "Missing live replication test input: ${required}")
        endif()
    endforeach()
endif()
if(GAMESPROUT_TEST_REPLICATION_COMPILER)
    if(NOT EXISTS "${GAMESPROUT_TEST_REPLICATION_COMPILER}" OR IS_DIRECTORY "${GAMESPROUT_TEST_REPLICATION_COMPILER}")
        message(FATAL_ERROR "Set GAMESPROUT_TEST_REPLICATION_COMPILER to the script compiler executable")
    endif()
    add_dependencies(ServerHostingPackage GPlayer)
    add_test(NAME Player.FrameworkReplication COMMAND "${Python3_EXECUTABLE}" -B -u
        "${CMAKE_CURRENT_SOURCE_DIR}/check_replication.py"
        --server "$<TARGET_FILE:GameSproutServer>" --player "$<TARGET_FILE:GPlayer>"
        --fixture "$<TARGET_FILE:ServerFixture>" --compiler "${GAMESPROUT_TEST_REPLICATION_COMPILER}")
    set_tests_properties(Player.FrameworkReplication PROPERTIES TIMEOUT 240)
    if(GAMESPROUT_TEST_HOSTING_SOURCE)
        set(hosting_check "${Python3_EXECUTABLE}" -B -u
            "${CMAKE_CURRENT_SOURCE_DIR}/check_replication_hosting.py"
            --server "$<TARGET_FILE:GameSproutServer>" --player "$<TARGET_FILE:GPlayer>"
            --fixture "$<TARGET_FILE:ServerFixture>" --compiler "${GAMESPROUT_TEST_REPLICATION_COMPILER}"
            --hosting "${GAMESPROUT_TEST_HOSTING_SOURCE}" --bundle "${GAMESPROUT_TEST_HOSTING_BUNDLE}"
            --digest "${GAMESPROUT_TEST_HOSTING_BUNDLE}/package-digest.exe")
        add_test(NAME Player.HostingReplication COMMAND ${hosting_check})
        set_tests_properties(Player.HostingReplication PROPERTIES TIMEOUT 360 RUN_SERIAL TRUE)
    endif()
endif()

if(APPLE)
    set(client_fixture_type SHARED)
else()
    set(client_fixture_type MODULE)
endif()
add_library(ClientControlFixture ${client_fixture_type} ClientControlFixture.cpp ScriptDomainFixture.cpp)
target_link_libraries(ClientControlFixture PRIVATE GameSproutHost::Api GameSproutFramework::Framework ${player_sdl})
add_library(ServerControlFixture ${client_fixture_type} ScriptDomainFixture.cpp)
target_compile_definitions(ServerControlFixture PRIVATE TEST_SERVER_TARGET)
target_link_libraries(ServerControlFixture PRIVATE GameSproutHost::Api GameSproutFramework::Framework)
add_dependencies(ServerHostingPackage ClientControlFixture ServerControlFixture GPlayer)
add_test(NAME Player.ConfigHosts COMMAND "${Python3_EXECUTABLE}" -B
    "${CMAKE_CURRENT_SOURCE_DIR}/check_clients.py" --config "$<TARGET_FILE:GameSproutServer>"
    "$<TARGET_FILE:GPlayer>" "$<TARGET_FILE:ServerFixture>"
    "$<TARGET_FILE:ClientControlFixture>" "$<TARGET_FILE:ServerControlFixture>")
set_tests_properties(Player.ConfigHosts PROPERTIES TIMEOUT 40)

set(GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC "" CACHE FILEPATH "Client library built from the Multiplayer.cpp sample")
set(GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC "" CACHE FILEPATH "Server library built from the Multiplayer.cpp sample")
if(GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC OR GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC)
    if(NOT EXISTS "${GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC}" OR IS_DIRECTORY "${GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC}")
        message(FATAL_ERROR "Set GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC to the multiplayer sample server library")
    endif()
    if(NOT EXISTS "${GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC}" OR IS_DIRECTORY "${GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC}")
        message(FATAL_ERROR "Set GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC to the multiplayer sample GameLogic library")
    endif()
    add_test(NAME Player.Multiplayer COMMAND "${Python3_EXECUTABLE}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/check_clients.py" "$<TARGET_FILE:GameSproutServer>"
        "$<TARGET_FILE:GPlayer>" "${GAMESPROUT_TEST_MULTIPLAYER_GAMELOGIC}" "${GAMESPROUT_TEST_MULTIPLAYER_SERVER_GAMELOGIC}"
        "$<TARGET_FILE:ClientControlFixture>" "$<TARGET_FILE:ServerControlFixture>")
    set_tests_properties(Player.Multiplayer PROPERTIES TIMEOUT 65)
endif()
