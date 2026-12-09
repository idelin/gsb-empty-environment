cmake_minimum_required(VERSION 3.16)
project(w10b3_babf3d9ee0 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(spherical_geometry src/spherical_polygon.cpp)
add_library(SphericalGeometry::spherical_geometry ALIAS spherical_geometry)
target_include_directories(spherical_geometry
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(spherical_geometry PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(spherical_geometry PRIVATE /W4)
else()
    target_compile_options(spherical_geometry PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(SPHERICAL_GEOMETRY_BUILD_TESTS "Build the self-contained tests" ON)
if(SPHERICAL_GEOMETRY_BUILD_TESTS)
    enable_testing()
    add_executable(spherical_geometry_tests tests/spherical_geometry_tests.cpp)
    target_link_libraries(spherical_geometry_tests
        PRIVATE SphericalGeometry::spherical_geometry
    )
    add_test(NAME spherical_geometry_tests COMMAND spherical_geometry_tests)
endif()

option(SPHERICAL_GEOMETRY_BUILD_BENCHMARK
       "Build the batch benchmark executable" OFF)
if(SPHERICAL_GEOMETRY_BUILD_BENCHMARK)
    add_executable(spherical_geometry_benchmark
        benchmarks/batch_benchmark.cpp
    )
    target_link_libraries(spherical_geometry_benchmark
        PRIVATE SphericalGeometry::spherical_geometry
    )
endif()
