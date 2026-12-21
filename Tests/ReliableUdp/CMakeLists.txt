cmake_minimum_required(VERSION 3.22)
project(PlayerReliableUdpChecks LANGUAGES C CXX)
enable_testing()

include("${CMAKE_CURRENT_LIST_DIR}/../../../Foundation/StandaloneNet/StandaloneNet.cmake")
add_executable(PlayerReliableUdpChecks
    ReliableUdpChecks.cpp
    ../../Replication/ReliableUdpLink.cpp)
target_include_directories(PlayerReliableUdpChecks PRIVATE ../../Replication)
target_link_libraries(PlayerReliableUdpChecks PRIVATE Foundation::StandaloneNet)
target_compile_features(PlayerReliableUdpChecks PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(PlayerReliableUdpChecks PRIVATE /utf-8 /Zc:preprocessor)
endif()
foreach(check IN ITEMS Endpoints Framing Backpressure Lifetime Capacity Replacement InvalidFragments TimelyClose)
    add_test(NAME Player.ReliableUdp.${check} COMMAND PlayerReliableUdpChecks ${check})
    set_tests_properties(Player.ReliableUdp.${check} PROPERTIES TIMEOUT 90)
endforeach()
