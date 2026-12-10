cmake_minimum_required(VERSION 3.16)

if(NOT CMAKE_CXX_COMPILER AND DEFINED ENV{CXX})
    set(CMAKE_CXX_COMPILER "$ENV{CXX}" CACHE FILEPATH "C++ compiler" FORCE)
endif()

if(NOT CMAKE_AR AND CMAKE_CXX_COMPILER)
    get_filename_component(_wasm_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_wasm_toolchain_bin "${_wasm_cxx_compiler_real}" DIRECTORY)
    if(EXISTS "${_wasm_toolchain_bin}/ar")
        set(CMAKE_AR "${_wasm_toolchain_bin}/ar" CACHE FILEPATH "Archive tool" FORCE)
        if(EXISTS "${_wasm_toolchain_bin}/ranlib")
            set(CMAKE_RANLIB "${_wasm_toolchain_bin}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
        endif()
    endif()
endif()

project(w11_fb8cd1511e CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(wasm_stream
    include/wasm_stream/wasm_stream_parser.hpp
    src/wasm_stream_parser.cpp
)
target_include_directories(wasm_stream PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(wasm_stream PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wasm_stream PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

add_executable(wasm_stream_dump tools/wasm_stream_dump.cpp)
target_link_libraries(wasm_stream_dump PRIVATE wasm_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wasm_stream_dump PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(wasm_stream_tests tests/test_wasm_stream_parser.cpp)
target_link_libraries(wasm_stream_tests PRIVATE wasm_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(wasm_stream_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

enable_testing()
add_test(NAME wasm_stream_tests COMMAND wasm_stream_tests)
