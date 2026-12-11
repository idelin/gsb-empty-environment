cmake_minimum_required(VERSION 3.16)
project(polytope_intersection VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(POLYTOPE_BUILD_TESTS "Build correctness tests" ON)
option(POLYTOPE_BUILD_BENCH "Build the benchmark executable" ON)

add_library(polytope_intersection STATIC src/convex_intersection.cpp)
add_library(polytope::intersection ALIAS polytope_intersection)
target_include_directories(
    polytope_intersection
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(polytope_intersection PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(polytope_intersection PRIVATE /W4 /permissive-)
else()
    target_compile_options(
        polytope_intersection PRIVATE -Wall -Wextra -Wpedantic
                                      -Wconversion -Wshadow)
endif()

add_executable(polytope_cli apps/polytope_cli.cpp)
target_link_libraries(polytope_cli PRIVATE polytope_intersection)

include(GNUInstallDirs)
install(TARGETS polytope_intersection EXPORT polytopeTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT polytopeTargets NAMESPACE polytope::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/polytope)

if(POLYTOPE_BUILD_TESTS)
    enable_testing()
    add_executable(polytope_tests tests/polytope_tests.cpp)
    target_link_libraries(polytope_tests PRIVATE polytope_intersection)
    add_test(NAME polytope_tests COMMAND polytope_tests)
endif()

if(POLYTOPE_BUILD_BENCH)
    add_executable(polytope_bench benchmarks/polytope_bench.cpp)
    target_link_libraries(polytope_bench PRIVATE polytope_intersection)
    add_executable(polytope_naive_bench benchmarks/naive_clip_bench.cpp)
    target_link_libraries(polytope_naive_bench PRIVATE polytope_intersection)
endif()
