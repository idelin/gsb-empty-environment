cmake_minimum_required(VERSION 3.20)
project(nitf_stream LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER)
    get_filename_component(NITF_CXX_COMPILER_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(NITF_TOOL_BIN_DIR "${NITF_CXX_COMPILER_REAL}" DIRECTORY)
    if(EXISTS "${NITF_TOOL_BIN_DIR}/ar")
        set(CMAKE_AR "${NITF_TOOL_BIN_DIR}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${NITF_TOOL_BIN_DIR}/ranlib")
        set(CMAKE_RANLIB "${NITF_TOOL_BIN_DIR}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(nitf_stream STATIC
    src/decoder.cpp
)
target_include_directories(nitf_stream PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(nitf_stream PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(nitf_stream PRIVATE /W4 /permissive-)
else()
    target_compile_options(nitf_stream PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
        -Wno-sign-conversion
    )
endif()

option(NITF_BUILD_TESTS "Build NITF stream tests" ON)
option(NITF_BUILD_TOOLS "Build NITF CLI and benchmark" ON)

if(NITF_BUILD_TESTS)
    enable_testing()
    add_executable(nitf_tests tests/test_nitf.cpp)
    target_link_libraries(nitf_tests PRIVATE nitf_stream)
    target_compile_features(nitf_tests PRIVATE cxx_std_20)
    if(NOT MSVC)
        target_compile_options(nitf_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME nitf_tests COMMAND nitf_tests)
endif()

if(NITF_BUILD_TOOLS)
    add_executable(nitf_dump examples/nitf_dump.cpp)
    target_link_libraries(nitf_dump PRIVATE nitf_stream)
    target_compile_features(nitf_dump PRIVATE cxx_std_20)

    add_executable(nitf_bench benchmarks/throughput.cpp)
    target_link_libraries(nitf_bench PRIVATE nitf_stream)
    target_compile_features(nitf_bench PRIVATE cxx_std_20)

    add_executable(nitf_make_sample tests/make_sample.cpp)
    target_link_libraries(nitf_make_sample PRIVATE nitf_stream)
    target_include_directories(nitf_make_sample PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_features(nitf_make_sample PRIVATE cxx_std_20)

    if(NOT MSVC)
        target_compile_options(nitf_bench PRIVATE -Wall -Wextra -Wpedantic -O3)
        target_compile_options(nitf_make_sample PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
