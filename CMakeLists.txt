cmake_minimum_required(VERSION 3.20)
project(gsb_pairwise_stats VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(GNUInstallDirs)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_stats STATIC
    src/weighted_stats.cpp
)
add_library(gsb::stats ALIAS gsb_stats)

target_include_directories(gsb_stats PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(gsb_stats PUBLIC cxx_std_20)
set_target_properties(gsb_stats PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsb_stats PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

install(TARGETS gsb_stats
    EXPORT GsbStatsTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/gsb
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

option(GSB_BUILD_TESTS "Build GSB property tests" ON)
option(GSB_BUILD_TOOLS "Build GSB CLI and benchmark" ON)

if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_property_tests tests/test_properties.cpp)
    target_link_libraries(gsb_property_tests PRIVATE gsb::stats)
    target_compile_features(gsb_property_tests PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gsb_property_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    add_test(NAME gsb_property_tests COMMAND gsb_property_tests)
endif()

if(GSB_BUILD_TOOLS)
    add_executable(gsb_cli examples/cli.cpp)
    target_link_libraries(gsb_cli PRIVATE gsb::stats)
    target_compile_features(gsb_cli PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gsb_cli PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()

    add_executable(gsb_bench tests/benchmark.cpp)
    target_link_libraries(gsb_bench PRIVATE gsb::stats)
    target_compile_features(gsb_bench PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(gsb_bench PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()

install(EXPORT GsbStatsTargets
    NAMESPACE gsb::
    FILE GsbStatsConfig.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/GsbStats
)
