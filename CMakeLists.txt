cmake_minimum_required(VERSION 3.20)
project(symra VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SYMRA_BUILD_TESTS "Build the self-contained test suite" ON)
option(SYMRA_BUILD_CLI "Build the symra_solve command line tool" ON)
option(SYMRA_BUILD_BENCHMARK "Build the benchmark executable" ON)

include(GNUInstallDirs)

add_library(symra STATIC
    src/bigint.cpp
    src/rational.cpp
    src/sparse.cpp
    src/modular.cpp
    src/exact_dense.cpp
    src/solver.cpp
)
add_library(symra::symra ALIAS symra)

target_include_directories(symra
    PUBLIC  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_features(symra PUBLIC cxx_std_20)

if (MSVC)
    target_compile_options(symra PRIVATE /W4 /permissive-)
else()
    target_compile_options(symra PRIVATE -Wall -Wextra)
endif()

install(TARGETS symra EXPORT symraTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT symraTargets
        NAMESPACE symra::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/symra)

if (SYMRA_BUILD_CLI)
    add_executable(symra_solve tools/solve_main.cpp)
    target_link_libraries(symra_solve PRIVATE symra)
endif()

if (SYMRA_BUILD_TESTS)
    enable_testing()
    add_executable(symra_tests tests/test_main.cpp)
    target_link_libraries(symra_tests PRIVATE symra)
    target_include_directories(symra_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
    add_test(NAME symra_tests COMMAND symra_tests)
endif()

if (SYMRA_BUILD_BENCHMARK)
    add_executable(symra_bench bench/bench.cpp)
    target_link_libraries(symra_bench PRIVATE symra)
    target_include_directories(symra_bench PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endif()
