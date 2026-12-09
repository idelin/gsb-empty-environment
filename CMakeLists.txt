cmake_minimum_required(VERSION 3.16)
project(w10b2_bd987d71e6 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "CMake build type" FORCE)
endif()

add_library(wsb_segmentation STATIC
    src/weighted_segmentation.cpp
)
target_include_directories(wsb_segmentation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(wsb_segmentation PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

add_executable(wsb_cli src/main.cpp)
target_link_libraries(wsb_cli PRIVATE wsb_segmentation)

add_executable(wsb_bench bench/benchmark.cpp)
target_link_libraries(wsb_bench PRIVATE wsb_segmentation)
target_compile_options(wsb_bench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

add_executable(wsb_reference bench/reference_naive.cpp)
target_compile_options(wsb_reference PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

enable_testing()
add_executable(wsb_tests tests/test_weighted_segmentation.cpp)
target_link_libraries(wsb_tests PRIVATE wsb_segmentation)
target_compile_options(wsb_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)
add_test(NAME weighted_segmentation_tests COMMAND wsb_tests)
