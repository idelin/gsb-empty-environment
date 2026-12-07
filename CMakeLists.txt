cmake_minimum_required(VERSION 3.16)

project(cell_isolation_arbitrator LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cell_isolation STATIC
    src/isolation_arbitrator.cpp
)

add_library(cell::isolation ALIAS cell_isolation)

target_include_directories(cell_isolation
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(cell_isolation PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cell_isolation PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

enable_testing()

add_executable(cell_isolation_tests
    tests/test_isolation_arbitrator.cpp
)

target_link_libraries(cell_isolation_tests PRIVATE cell_isolation)
target_compile_features(cell_isolation_tests PRIVATE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(cell_isolation_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

add_test(
    NAME cell_isolation_tests
    COMMAND cell_isolation_tests
)

option(CELL_ISOLATION_BUILD_EXAMPLES "Build embedded integration examples" OFF)

if(CELL_ISOLATION_BUILD_EXAMPLES)
    add_executable(cell_isolation_demo examples/integration_demo.cpp)
    target_link_libraries(cell_isolation_demo PRIVATE cell_isolation)
    target_compile_features(cell_isolation_demo PRIVATE cxx_std_17)
endif()
