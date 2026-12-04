cmake_minimum_required(VERSION 3.16)
project(teap_inner_arbiter VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(APPLE)
    set(_teap_command_line_tools_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_teap_command_line_tools_bin}/ar" AND
       EXISTS "${_teap_command_line_tools_bin}/ranlib")
        if(CMAKE_AR STREQUAL "/usr/bin/ar" OR NOT CMAKE_AR)
            set(CMAKE_AR "${_teap_command_line_tools_bin}/ar" CACHE FILEPATH
                "Archiver used by teap_core" FORCE)
        endif()
        if(CMAKE_RANLIB STREQUAL "/usr/bin/ranlib" OR NOT CMAKE_RANLIB)
            set(CMAKE_RANLIB "${_teap_command_line_tools_bin}/ranlib" CACHE FILEPATH
                "Ranlib used by teap_core" FORCE)
        endif()
    endif()
endif()

add_library(teap_core STATIC
    src/status.cpp
    src/bytes.cpp
    src/sha256.cpp
    src/tlv.cpp
    src/packet.cpp
    src/reassembly.cpp
    src/crypto_binding.cpp
    src/arbiter.cpp
)

add_library(teap::teap ALIAS teap_core)

target_include_directories(teap_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(teap_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(TEAP_BUILD_TESTS "Build EAP-TEAP arbiter unit tests" ON)

if(TEAP_BUILD_TESTS)
    enable_testing()
    add_executable(teap_tests tests/test_teap.cpp)
    target_link_libraries(teap_tests PRIVATE teap_core)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(teap_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME teap_unit_tests COMMAND teap_tests)
endif()
