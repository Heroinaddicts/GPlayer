cmake_minimum_required(VERSION 3.21)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(GPlayer LANGUAGES CXX)
    include("${CMAKE_CURRENT_LIST_DIR}/../Tools/GameSproutSDKDirectories.cmake")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../PreparedResources/PreparedResources.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/../GRuntime/GRuntime.cmake")

option(GAMESPROUT_SERVER_ONLY "Build the Linux dedicated server without the SDL Player" OFF)
if(GAMESPROUT_SERVER_ONLY AND (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR GRUNTIME_STATIC))
    message(FATAL_ERROR "GAMESPROUT_SERVER_ONLY requires Linux with a shared Runtime")
endif()

if(WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Darwin" OR GAMESPROUT_SERVER_ONLY)
    include("${CMAKE_CURRENT_LIST_DIR}/HostApi.cmake")
    if(NOT TARGET GameSproutFramework::Replication)
        add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../GameSproutFramework" GameSproutFramework)
    endif()
    if(NOT TARGET Foundation::StandaloneNet)
        include("${CMAKE_CURRENT_LIST_DIR}/../Foundation/StandaloneNet/StandaloneNet.cmake")
    endif()
    add_library(GPlayerReplication STATIC Replication/LocalReplication.h Replication/LocalReplication.cpp
        Replication/ReliableUdpLink.cpp)
    target_link_libraries(GPlayerReplication PUBLIC GameSproutHost::Api
        PRIVATE Foundation::StandaloneNet GameSproutFramework::Replication)
endif()

if(NOT GAMESPROUT_SERVER_ONLY)
    set(player_sdl SDL3::SDL3-shared)
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(player_sdl SDL3::SDL3-static)
    endif()
    if(WIN32)
        include("${CMAKE_CURRENT_LIST_DIR}/../Tools/FindGameSproutSDL3.cmake")
        GameSproutFindSDL3("${player_sdl}")
    elseif(NOT TARGET ${player_sdl})
        find_package(SDL3 3.2 CONFIG REQUIRED)
    endif()
    set(player_sources PlayerMain.cpp PlayerPackage.cpp PlayerPackage.h PlayerInput.cpp PlayerInput.h
        FramePacing.cpp FramePacing.h
        PlatformInput/SdlInputDevices.cpp PlatformInput/SdlInputDevices.h)
    if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "OHOS")
        add_library(GPlayer SHARED ${player_sources})
        set_target_properties(GPlayer PROPERTIES OUTPUT_NAME main)
        if(ANDROID)
            target_sources(GPlayer PRIVATE Platforms/Android/MobilePaths.cpp)
        else()
            target_sources(GPlayer PRIVATE Platforms/HarmonyOS/MobilePaths.cpp)
            target_compile_definitions(GPlayer PRIVATE GPLAYER_HARMONYOS=1)
        endif()
    else()
        add_executable(GPlayer MACOSX_BUNDLE ${player_sources})
    endif()
    target_link_libraries(GPlayer PRIVATE ObjectDocument::ObjectDocument
        PreparedResources::PreparedResources GRuntime::GRuntimeApi ${player_sdl})
    if(TARGET GPlayerReplication)
        if(NOT TARGET Foundation::StandaloneTask)
            include("${CMAKE_CURRENT_LIST_DIR}/../Foundation/StandaloneTask/StandaloneTask.cmake")
        endif()
        target_compile_definitions(GPlayer PRIVATE GPLAYER_LOCAL_MULTIPLAYER=1)
        target_link_libraries(GPlayer PRIVATE GameSproutHost::Api GPlayerReplication Foundation::StandaloneTask)
        add_library(GameSproutMultiplayerHud STATIC
            Client/MultiplayerHud.h Client/MultiplayerHud.cpp
            Client/MultiplayerHudName.h Client/MultiplayerHudName.cpp)
        target_link_libraries(GameSproutMultiplayerHud PUBLIC GRuntime::GRuntimeApi)
        include("${CMAKE_CURRENT_LIST_DIR}/Client/JoinWait.cmake")
        if(WIN32)
            target_link_libraries(GameSproutMultiplayerHud PRIVATE gdi32 user32)
        elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
            target_link_libraries(GameSproutMultiplayerHud PRIVATE
                "-framework CoreText" "-framework CoreGraphics" "-framework CoreFoundation")
        endif()
        target_link_libraries(GPlayer PRIVATE GameSproutMultiplayerHud)
        target_sources(GPlayer PRIVATE Client/LocalMultiplayer.h Client/LocalMultiplayer.cpp
            Client/JoinResources.h Client/JoinResources.cpp)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        set_target_properties(GPlayer PROPERTIES
            MACOSX_BUNDLE_GUI_IDENTIFIER "com.gamesprout.player"
            MACOSX_BUNDLE_BUNDLE_NAME "GameSprout Player"
            BUILD_WITH_INSTALL_RPATH TRUE
            INSTALL_RPATH "@executable_path"
        )
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(GPlayer PROPERTIES
            BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
    endif()
    if(GRUNTIME_STATIC)
        target_link_libraries(GPlayer PRIVATE GRuntime::GRuntime)
        target_compile_definitions(GPlayer PRIVATE GPLAYER_STATIC_RUNTIME=1)
    else()
        GRuntimeDeploy(GPlayer)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        include("${CMAKE_CURRENT_LIST_DIR}/Platforms/iOS/PlayerIOS.cmake")
    endif()

    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR AND TARGET GameSproutMultiplayerHud AND NOT GRUNTIME_STATIC)
        option(GAMESPROUT_TEST_FRAME_PACING "Build background window and frame scheduling checks" OFF)
        if(GAMESPROUT_TEST_FRAME_PACING)
            enable_testing()
            add_library(PlayerApplicationFixture SHARED Tests/ApplicationFixture.cpp)
            target_link_libraries(PlayerApplicationFixture PRIVATE GameSproutHost::Api)
            add_executable(PlayerWindowChecks Tests/WindowChecks.cpp PlayerInput.cpp
                PlatformInput/SdlInputDevices.cpp FramePacing.cpp)
            target_link_libraries(PlayerWindowChecks PRIVATE PlayerApplicationFixture
                GameSproutHost::Api GameSproutMultiplayerHud ${player_sdl})
            GRuntimeDeploy(PlayerWindowChecks)
            add_test(NAME Player.WindowFocus COMMAND PlayerWindowChecks "$<TARGET_FILE_DIR:PlayerWindowChecks>")
            set_tests_properties(Player.WindowFocus PROPERTIES TIMEOUT 30)
        endif()
    endif()
endif()

if(TARGET GPlayerReplication AND NOT GRUNTIME_STATIC)
    add_executable(GameSproutServer Server/ServerMain.cpp Server/HostingControl.cpp Server/HostingControl.h
        PackagedGameLogic.h PlayerPackage.cpp PlayerPackage.h)
    target_include_directories(GameSproutServer PRIVATE .)
    target_link_libraries(GameSproutServer PRIVATE ObjectDocument::ObjectDocument
        PreparedResources::PreparedResources GameSproutHost::Api GPlayerReplication
        GameSproutFramework::Framework)
    if(WIN32)
        target_link_libraries(GameSproutServer PRIVATE winhttp)
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        find_package(Threads REQUIRED)
        target_sources(GameSproutServer PRIVATE Platforms/Linux/HostingHttp.cpp Platforms/Linux/HostingHttp.h
            Platforms/Linux/ReplicationWire.cpp)
        target_link_libraries(GameSproutServer PRIVATE Threads::Threads)
        set_target_properties(GameSproutServer PROPERTIES
            BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "$ORIGIN")
    else()
        target_sources(GameSproutServer PRIVATE Platforms/macOS/HostingHttp.cpp)
        target_link_libraries(GameSproutServer PRIVATE curl "-framework CoreFoundation")
        set_target_properties(GameSproutServer PROPERTIES
            BUILD_WITH_INSTALL_RPATH TRUE INSTALL_RPATH "@executable_path")
    endif()
    # A cross-builder can produce the executable before the Linux SDK exists.
    # A supplied SDK or a test package still uses Runtime's own deployment rule.
    if(NOT GAMESPROUT_SERVER_ONLY OR GAMESPROUT_TEST_SERVER OR
       EXISTS "${GRUNTIME_BINARY_DIRECTORY}/libGRuntime.so")
        GRuntimeDeploy(GameSproutServer)
    endif()

    if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        option(GAMESPROUT_TEST_SERVER "Build standalone server integration tests" OFF)
        if(GAMESPROUT_TEST_SERVER)
            enable_testing()
            add_subdirectory(Tests/Hosting)
        endif()
    endif()
endif()
