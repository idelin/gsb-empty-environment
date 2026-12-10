cmake_minimum_required(VERSION 3.16)
project(w11_23c3b389a2 CXX)

# mt-topology: pure-standard-library C++20 triangle-mesh topology engine.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(MT_BUILD_APPS "Build mt-topology CLI and benchmark driver" ON)
option(MT_BUILD_TESTS "Build and register the differential test suite" ON)

add_library(mesh_topology STATIC
    src/mesh_topology.cpp
    src/mesh_topology_report.cpp
    src/mesh_mesh_io.cpp
    src/mesh_topology_c.cpp
)
add_library(mesh_topology::mesh_topology ALIAS mesh_topology)
target_include_directories(mesh_topology PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(mesh_topology PUBLIC cxx_std_20)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mesh_topology PRIVATE
        -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

if(MT_BUILD_APPS)
    add_executable(mt_topology_cli apps/mt_cli.cpp)
    target_link_libraries(mt_topology_cli PRIVATE mesh_topology)
    target_compile_features(mt_topology_cli PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(mt_topology_cli PRIVATE
            -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    endif()

    add_executable(mt_topology_bench apps/mt_bench.cpp)
    target_link_libraries(mt_topology_bench PRIVATE mesh_topology)
    target_compile_features(mt_topology_bench PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(mt_topology_bench PRIVATE
            -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    endif()
endif()

if(MT_BUILD_TESTS)
    enable_testing()
    add_executable(mesh_topology_tests tests/test_mesh_topology.cpp)
    target_link_libraries(mesh_topology_tests PRIVATE mesh_topology)
    target_compile_features(mesh_topology_tests PRIVATE cxx_std_20)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(mesh_topology_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wno-unused-parameter)
    endif()
    add_test(NAME mesh_topology_unit
             COMMAND mesh_topology_tests)

    if(MT_BUILD_APPS)
        add_test(NAME cli_tetra_ok
                 COMMAND mt_topology_cli build
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/tetra.obj)
        set_tests_properties(cli_tetra_ok PROPERTIES
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

        add_test(NAME cli_bad_oob_rejected
                 COMMAND mt_topology_cli build
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/bad_oob.obj)
        set_tests_properties(cli_bad_oob_rejected PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_bad_dup_rejected
                 COMMAND mt_topology_cli build
                         ${CMAKE_CURRENT_SOURCE_DIR}/tests/data/bad_dup.mtxt)
        set_tests_properties(cli_bad_dup_rejected PROPERTIES WILL_FAIL TRUE)
    endif()
endif()
