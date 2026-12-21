# Run with cmake -DBUILD_DIRECTORY=... -DOUTPUT_DIRECTORY=... -P BuildServerTemplate.cmake
cmake_minimum_required(VERSION 3.24)
if(NOT CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux" OR NOT BUILD_DIRECTORY OR NOT OUTPUT_DIRECTORY)
    message(FATAL_ERROR "Run on Linux or WSL with -DBUILD_DIRECTORY=<cache> and -DOUTPUT_DIRECTORY=<template>")
endif()
get_filename_component(source "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${source}/Tools/LinuxReplicationVersion.cmake")
cmake_path(ABSOLUTE_PATH BUILD_DIRECTORY NORMALIZE)
cmake_path(ABSOLUTE_PATH OUTPUT_DIRECTORY NORMALIZE)
cmake_path(IS_PREFIX OUTPUT_DIRECTORY "${BUILD_DIRECTORY}" NORMALIZE contains_cache)
if(contains_cache)
    message(FATAL_ERROR "The template directory cannot contain the build cache")
endif()

set(files GameSproutServer libGRuntime.so)
function(check_elf path)
    file(READ "${path}" header LIMIT 20 HEX)
    if(NOT header MATCHES "^7f454c460201.*3e00$")
        message(FATAL_ERROR "Expected a little-endian x86-64 ELF: ${path}")
    endif()
endfunction()

function(check_server_marker path)
    gamesprout_replication_marker("${source}/GameSproutFramework/Api/GameSproutFramework/ReplicationApi.h" expected)
    string(HEX "${expected}" expected_hex)
    execute_process(COMMAND "${readelf}" -SW "${path}" OUTPUT_VARIABLE sections COMMAND_ERROR_IS_FATAL ANY)
    # Only the named, allocated section is evidence of the local SDK contract.
    # A matching byte sequence elsewhere in the executable does not count.
    string(REGEX MATCHALL "\\[ *[0-9]+\\][ \t]+\\.gsrepl[ \t]+[^\n]*" entries "${sections}")
    list(LENGTH entries count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "Expected exactly one .gsrepl section after strip, found ${count}: ${path}")
    endif()
    # GNU readelf -SW columns after the section name are Type, Address,
    # Offset, Size, EntrySize and Flags. Retained sections may also have R.
    if(NOT entries MATCHES "\\.gsrepl +PROGBITS +[0-9a-fA-F]+ +([0-9a-fA-F]+) +([0-9a-fA-F]+) +[0-9a-fA-F]+ +([A-Za-z]+) +")
        message(FATAL_ERROR "Invalid .gsrepl section header in ${path}: ${entries}")
    endif()
    math(EXPR offset "0x${CMAKE_MATCH_1}")
    math(EXPR size "0x${CMAKE_MATCH_2}")
    set(flags "${CMAKE_MATCH_3}")
    if(NOT flags MATCHES "A" OR flags MATCHES "[WX]" OR NOT size EQUAL 19)
        message(FATAL_ERROR "Expected a 19-byte read-only allocated .gsrepl section in ${path}: ${entries}")
    endif()
    file(READ "${path}" actual OFFSET ${offset} LIMIT ${size} HEX)
    if(NOT actual STREQUAL "${expected_hex}00")
        message(FATAL_ERROR "Incorrect .gsrepl marker in ${path}. Expected ${expected} followed by one NUL.")
    endif()
    message(STATUS "Verified GameSproutServer .gsrepl ${expected}")
endfunction()

function(check_template)
    file(REAL_PATH "${OUTPUT_DIRECTORY}" resolved)
    if(NOT resolved STREQUAL OUTPUT_DIRECTORY OR IS_SYMLINK "${OUTPUT_DIRECTORY}" OR
       (EXISTS "${OUTPUT_DIRECTORY}" AND NOT IS_DIRECTORY "${OUTPUT_DIRECTORY}"))
        message(FATAL_ERROR "Expected a dedicated template directory: ${OUTPUT_DIRECTORY}")
    endif()
    file(GLOB existing RELATIVE "${OUTPUT_DIRECTORY}" "${OUTPUT_DIRECTORY}/*")
    foreach(name IN LISTS existing)
        set(path "${OUTPUT_DIRECTORY}/${name}")
        if(NOT name IN_LIST files OR IS_SYMLINK "${path}" OR IS_DIRECTORY "${path}")
            message(FATAL_ERROR "Unexpected entry in template directory: ${path}")
        endif()
        execute_process(COMMAND test -f "${path}" RESULT_VARIABLE regular)
        if(NOT regular EQUAL 0)
            message(FATAL_ERROR "Expected a regular template file: ${path}")
        endif()
        check_elf("${path}")
    endforeach()
endfunction()
check_template()

execute_process(COMMAND uname -m OUTPUT_VARIABLE host OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
set(options -G Ninja -DCMAKE_BUILD_TYPE=Release -DGAMESPROUT_SERVER_ONLY=ON
    -DGRUNTIME_STATIC=OFF -DGAMESPROUT_ENABLE_TRACY=OFF)
if(NOT host STREQUAL "x86_64")
    set(prefix x86_64-linux-gnu-)
    list(APPEND options -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=x86_64)
endif()
find_program(cxx NAMES ${prefix}g++-13 ${prefix}g++ REQUIRED)
find_program(strip NAMES ${prefix}strip REQUIRED)
find_program(readelf NAMES ${prefix}readelf REQUIRED)
list(APPEND options "-DCMAKE_CXX_COMPILER=${cxx}")
option(GPHYSICS_ENABLE_JOLT "Include Jolt in the server Runtime" ON)
option(GPHYSICS_ENABLE_PHYSX "Include PhysX CPU in the server Runtime" ON)
if(NOT GPHYSICS_ENABLE_JOLT AND NOT GPHYSICS_ENABLE_PHYSX)
    message(FATAL_ERROR "Enable at least one physics backend for the server Runtime")
endif()
# This script is invoked afresh, but Runtime has a persistent CMake cache.
# Pass both defaults explicitly and clear overrides absent from this invocation.
set(JOLT_marker Build/CMakeLists.txt)
set(PHYSX_marker physx/include/foundation/PxPhysicsVersion.h)
foreach(backend IN ITEMS JOLT PHYSX)
    set(enabled GPHYSICS_ENABLE_${backend})
    set(override FETCHCONTENT_SOURCE_DIR_GAMESPROUT_${backend})
    list(APPEND physics_options "-D${enabled}:BOOL=${${enabled}}")
    if(${enabled} AND ${override})
        cmake_path(ABSOLUTE_PATH ${override} NORMALIZE)
        if(NOT EXISTS "${${override}}/${${backend}_marker}")
            message(FATAL_ERROR "Expected ${override} to contain ${${backend}_marker}")
        endif()
        list(APPEND physics_options "-D${override}:PATH=${${override}}")
    else()
        list(APPEND physics_options "-U${override}")
    endif()
endforeach()

set(runtime "${BUILD_DIRECTORY}/Runtime")
set(server "${BUILD_DIRECTORY}/Server")
set(sdk "${runtime}/sdk")
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${source}/GRuntime" -B "${runtime}"
    ${options} "-DGAMESPROUT_SDK_DIRECTORY=${sdk}"
    "-DGRUNTIME_OUTPUT_DIRECTORY=${sdk}" ${physics_options}
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${runtime}" --target GRuntime
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" -S "${source}/GPlayer" -B "${server}"
    ${options} -DGAMESPROUT_TEST_SERVER=OFF "-DGRUNTIME_BINARY_DIRECTORY=${sdk}"
    "-DCMAKE_RUNTIME_OUTPUT_DIRECTORY=${server}"
    COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${server}" --target GameSproutServer
    COMMAND_ERROR_IS_FATAL ANY)

# Validate and strip both files before touching the template. Preserve the SDK
# and the build outputs so subsequent builds remain incremental.
set(stage "${BUILD_DIRECTORY}/Stripped")
file(MAKE_DIRECTORY "${stage}")
foreach(name IN LISTS files)
    set(binary "${server}/${name}")
    check_elf("${binary}")
    execute_process(COMMAND "${readelf}" -d "${binary}" OUTPUT_VARIABLE dynamic COMMAND_ERROR_IS_FATAL ANY)
    if(dynamic MATCHES "NEEDED[^\n]*(libGRHI|libSDL|libcurl)")
        message(FATAL_ERROR "Unexpected server dependency in ${binary}")
    endif()
    execute_process(COMMAND "${strip}" --strip-unneeded -o "${stage}/${name}" "${binary}"
        COMMAND_ERROR_IS_FATAL ANY)
endforeach()

# An existing template may predate the marker. Check only the candidate
# executable, after stripping and before installing either output file.
check_server_marker("${stage}/GameSproutServer")
check_template()
file(MAKE_DIRECTORY "${OUTPUT_DIRECTORY}")
foreach(name IN LISTS files)
    execute_process(COMMAND install -m 0755 -T "${stage}/${name}" "${OUTPUT_DIRECTORY}/${name}"
        COMMAND_ERROR_IS_FATAL ANY)
    file(SHA256 "${OUTPUT_DIRECTORY}/${name}" digest)
    message(STATUS "${digest}  ${OUTPUT_DIRECTORY}/${name}")
endforeach()
