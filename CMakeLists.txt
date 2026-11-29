cmake_minimum_required(VERSION 3.16)
project(ebpf_scalar_verify VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ebpf_verify INTERFACE)
target_include_directories(
    ebpf_verify INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
add_library(ebpf::verify ALIAS ebpf_verify)

add_library(ebpf_verify_static STATIC src/ebpf_verify.cpp)
target_link_libraries(ebpf_verify_static PUBLIC ebpf_verify)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    function(ebpf_strict_warnings target)
        target_compile_options(
            ${target} PRIVATE
            -Wall -Wextra -Wconversion -Werror)
    endfunction()
    ebpf_strict_warnings(ebpf_verify_static)
endif()

option(EBPF_VERIFY_BUILD_TESTS "Build unit and soundness tests" ON)

if(EBPF_VERIFY_BUILD_TESTS)
    enable_testing()

    add_executable(tnum_tests tests/test_tnum.cpp)
    target_link_libraries(tnum_tests PRIVATE ebpf_verify)

    add_executable(soundness_fuzz tests/fuzz_soundness.cpp)
    target_link_libraries(soundness_fuzz PRIVATE ebpf_verify)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        ebpf_strict_warnings(tnum_tests)
        ebpf_strict_warnings(soundness_fuzz)
    endif()

    add_test(NAME tnum_bounds_branch_unit COMMAND tnum_tests)
    add_test(NAME soundness_fuzz COMMAND soundness_fuzz 30000)
endif()
