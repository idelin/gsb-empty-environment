cmake_minimum_required(VERSION 3.16)
project(w09_79578a3f31 LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Pure-standard-library C++20 sparse matrix operator library (CSR/CSC
# SpGEMM + topological transpose). No third-party dependencies.
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SPGEMM_BUILD_TESTS "Build the unit/integration test suite" ON)
option(SPGEMM_BUILD_BENCH "Build the SpGEMM benchmark and gate" ON)
option(SPGEMM_BUILD_EXAMPLES "Build usage examples" ON)
option(SPGEMM_BUILD_CLI "Build the command-line sparse tool" ON)

# Header-only interface library: consumers only need the include directory and
# a C++20 compiler. All algorithms are templates/inline in the headers.
add_library(spgemm INTERFACE)
add_library(spgemm::spgemm ALIAS spgemm)
target_include_directories(spgemm INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(spgemm INTERFACE cxx_std_20)

# Strict, reproducible floating-point behavior for the in-tree binaries:
# no fast-math reassociation and no FMA contraction across source expressions,
# so the library accumulation matches the float64 reference order closely.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    add_compile_options(-Wall -Wextra -Wpedantic)
    # Keep mul/add separate for reference-order reproducibility (best effort;
    # the 1e-12 contract is met regardless of FMA contraction).
    include(CheckCXXCompilerFlag)
    check_cxx_compiler_flag(-ffp-contract=off SPGEMM_HAS_FFP_CONTRACT_OFF)
    if(SPGEMM_HAS_FFP_CONTRACT_OFF)
        add_compile_options(-ffp-contract=off)
    endif()
    if(CMAKE_BUILD_TYPE STREQUAL "Release")
        add_compile_options(-O3)
    endif()
endif()

enable_testing()

if(SPGEMM_BUILD_TESTS)
    add_executable(spgemm_tests tests/test_spgemm.cpp)
    target_link_libraries(spgemm_tests PRIVATE spgemm::spgemm)
    add_test(NAME spgemm_unit COMMAND spgemm_tests)
    set_tests_properties(spgemm_unit PROPERTIES TIMEOUT 600)
endif()

if(SPGEMM_BUILD_BENCH)
    add_executable(spgemm_bench bench/bench_spgemm.cpp)
    target_link_libraries(spgemm_bench PRIVATE spgemm::spgemm)
    # Fast smoke run registered with CTest; the full 10M-nnz gate is run via
    # `spgemm_bench --full` (see README).
    add_test(NAME spgemm_bench_quick COMMAND spgemm_bench --quick)
    set_tests_properties(spgemm_bench_quick PROPERTIES TIMEOUT 300)
endif()

if(SPGEMM_BUILD_EXAMPLES)
    add_executable(spgemm_example examples/basic.cpp)
    target_link_libraries(spgemm_example PRIVATE spgemm::spgemm)
endif()

if(SPGEMM_BUILD_CLI)
    add_executable(spgemm_cli cli/spgemm_cli.cpp)
    target_link_libraries(spgemm_cli PRIVATE spgemm::spgemm)
endif()

# Install the headers and the interface target for downstream CMake projects.
install(DIRECTORY include/spgemm DESTINATION include)
install(TARGETS spgemm EXPORT spgemmTargets)
install(EXPORT spgemmTargets NAMESPACE spgemm:: DESTINATION lib/cmake/spgemm)
