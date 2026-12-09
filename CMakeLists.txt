cmake_minimum_required(VERSION 3.20)
project(gsb_generalized_gain_flow LANGUAGES CXX)

if(CMAKE_HOST_APPLE)
    set(_gsb_command_line_tools /Library/Developer/CommandLineTools/usr/bin)
    if(EXISTS "${_gsb_command_line_tools}/ar")
        set(CMAKE_AR "${_gsb_command_line_tools}/ar" CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "${_gsb_command_line_tools}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_gain_flow
    src/generalized_gain_flow.cpp
)
target_include_directories(gsb_gain_flow PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_gain_flow PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-O3>
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wextra>
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-Wpedantic>
)

add_executable(gsb_gain_tests
    tests/test_main.cpp
)
target_link_libraries(gsb_gain_tests PRIVATE gsb_gain_flow)

add_executable(gsb_gain_bench
    benchmark/bench_farm.cpp
)
target_link_libraries(gsb_gain_bench PRIVATE gsb_gain_flow)
target_compile_options(gsb_gain_bench PRIVATE
    $<$<CXX_COMPILER_ID:Clang,AppleClang,GNU>:-O3>
)

add_executable(gsb_gain_smoke
    tests/smoke.cpp
)
target_link_libraries(gsb_gain_smoke PRIVATE gsb_gain_flow)

enable_testing()
add_test(NAME gsb_gain_tests COMMAND gsb_gain_tests)
