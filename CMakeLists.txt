cmake_minimum_required(VERSION 3.20)
project(w11_6896838499 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TAR_STREAM_BUILD_TESTS "Build tar_stream tests and fixtures" ON)
option(TAR_STREAM_BUILD_EXAMPLES "Build tar_dump command-line tool" ON)
option(TAR_STREAM_BUILD_FUZZER "Build libFuzzer differential target (clang)" OFF)

# Zero-dependency header-only library.
add_library(tar_stream INTERFACE)
target_include_directories(tar_stream INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

add_library(tarstream::tar_stream ALIAS tar_stream)

set(TAR_STREAM_WARNING_FLAGS
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    -Wno-sign-conversion
)

if(TAR_STREAM_BUILD_EXAMPLES)
    add_executable(tar_dump examples/tar_dump.cpp)
    target_link_libraries(tar_dump PRIVATE tar_stream)
    target_compile_options(tar_dump PRIVATE ${TAR_STREAM_WARNING_FLAGS})
endif()

if(TAR_STREAM_BUILD_TESTS)
    enable_testing()

    add_executable(tar_stream_tests tests/test_tar_stream.cpp)
    target_link_libraries(tar_stream_tests PRIVATE tar_stream)
    target_compile_options(tar_stream_tests PRIVATE ${TAR_STREAM_WARNING_FLAGS})

    add_executable(tar_gen_fixtures tests/tar_gen_fixtures.cpp)
    target_link_libraries(tar_gen_fixtures PRIVATE tar_stream)
    target_compile_options(tar_gen_fixtures PRIVATE ${TAR_STREAM_WARNING_FLAGS})

    add_executable(tar_stress tests/tar_stress.cpp)
    target_link_libraries(tar_stress PRIVATE tar_stream)
    target_compile_options(tar_stress PRIVATE ${TAR_STREAM_WARNING_FLAGS})

    add_executable(tar_fuzz_stress tests/fuzz_tar.cpp)
    target_compile_definitions(tar_fuzz_stress PRIVATE TAR_STREAM_STANDALONE_FUZZ=1)
    target_link_libraries(tar_fuzz_stress PRIVATE tar_stream)
    target_compile_options(tar_fuzz_stress PRIVATE ${TAR_STREAM_WARNING_FLAGS})

    add_test(NAME unit_tests COMMAND tar_stream_tests)
    add_test(NAME stress_64m COMMAND tar_stress --bytes 67108864 --chunk 65536)
    add_test(NAME fuzz_stress COMMAND tar_fuzz_stress --iterations 20000 --seed 20261211)

    set(FIXTURE_DIR ${CMAKE_BINARY_DIR}/fixtures)
    add_test(NAME generate_fixtures COMMAND tar_gen_fixtures ${FIXTURE_DIR})

    add_test(NAME cli_help COMMAND tar_dump --help)

    add_test(NAME cli_pax_basic
        COMMAND tar_dump ${FIXTURE_DIR}/pax_basic.tar --chunk 7 --check)
    set_tests_properties(cli_pax_basic PROPERTIES DEPENDS generate_fixtures)

    add_test(NAME cli_sparse_map
        COMMAND tar_dump ${FIXTURE_DIR}/sparse_map.tar --chunk 13 --check)
    set_tests_properties(cli_sparse_map PROPERTIES DEPENDS generate_fixtures)

    add_test(NAME cli_byte_feed
        COMMAND tar_dump ${FIXTURE_DIR}/pax_basic.tar --byte --check)
    set_tests_properties(cli_byte_feed PROPERTIES DEPENDS generate_fixtures)

    add_test(NAME cli_bad_checksum
        COMMAND tar_dump ${FIXTURE_DIR}/bad_checksum.tar --check)
    set_tests_properties(cli_bad_checksum PROPERTIES
        DEPENDS generate_fixtures WILL_FAIL TRUE)

    add_test(NAME cli_pax_syntax
        COMMAND tar_dump ${FIXTURE_DIR}/pax_syntax.tar --check)
    set_tests_properties(cli_pax_syntax PROPERTIES
        DEPENDS generate_fixtures WILL_FAIL TRUE)

    add_test(NAME cli_sparse_overlap
        COMMAND tar_dump ${FIXTURE_DIR}/sparse_overlap.tar --check)
    set_tests_properties(cli_sparse_overlap PROPERTIES
        DEPENDS generate_fixtures WILL_FAIL TRUE)

    add_test(NAME cli_single_zero
        COMMAND tar_dump ${FIXTURE_DIR}/single_zero_block.tar --check)
    set_tests_properties(cli_single_zero PROPERTIES
        DEPENDS generate_fixtures WILL_FAIL TRUE)
endif()

if(TAR_STREAM_BUILD_FUZZER)
    add_executable(tar_fuzz tests/fuzz_tar.cpp)
    target_link_libraries(tar_fuzz PRIVATE tar_stream)
    target_compile_options(tar_fuzz PRIVATE
        ${TAR_STREAM_WARNING_FLAGS}
        -fsanitize=fuzzer,address,undefined
        -fno-sanitize-recover=all)
    target_link_options(tar_fuzz PRIVATE
        -fsanitize=fuzzer,address,undefined
        -fno-sanitize-recover=all)
endif()
