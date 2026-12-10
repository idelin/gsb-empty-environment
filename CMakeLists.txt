cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archive tool" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive index tool" FORCE)
endif()

project(w11_5394b4e9d4 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_STATIC_LINK "Statically link executable targets" OFF)

add_library(gsb_rect_union STATIC
    src/rect_union.cpp
)

target_include_directories(gsb_rect_union PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_options(gsb_rect_union PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
)

add_executable(rect_union_cli tools/rect_union_cli.cpp)
target_link_libraries(rect_union_cli PRIVATE gsb_rect_union)
target_compile_options(rect_union_cli PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

add_executable(rect_union_tests tests/test_rect_union.cpp)
target_link_libraries(rect_union_tests PRIVATE gsb_rect_union)
target_compile_options(rect_union_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O2>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

add_executable(rect_union_bench tools/bench_rect_union.cpp)
target_link_libraries(rect_union_bench PRIVATE gsb_rect_union)
target_compile_options(rect_union_bench PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

add_executable(rect_union_compare_baseline tools/compare_baseline.cpp)
target_link_libraries(rect_union_compare_baseline PRIVATE gsb_rect_union)
target_compile_options(rect_union_compare_baseline PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-O3>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
)

if(GSB_STATIC_LINK AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    foreach(target rect_union_cli rect_union_tests rect_union_bench rect_union_compare_baseline)
        target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
    endforeach()
endif()

enable_testing()
add_test(NAME rect_union_unit COMMAND rect_union_tests)
