cmake_minimum_required(VERSION 3.16)

if(APPLE)
    set(_ble_smp_command_line_tools "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_ble_smp_command_line_tools}/ar")
        set(CMAKE_AR "${_ble_smp_command_line_tools}/ar" CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "${_ble_smp_command_line_tools}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
    endif()
endif()

project(ble_smp_numeric_comparison CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(ble_smp STATIC
    src/types.cpp
    src/aes_cmac.cpp
    src/p256.cpp
    src/smp_crypto.cpp
    src/smp.cpp
)

target_include_directories(ble_smp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

if(MSVC)
    target_compile_options(ble_smp PRIVATE /W4 /permissive-)
else()
    target_compile_options(ble_smp PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(smp_tests
    tests/test_smp.cpp
)
target_link_libraries(smp_tests PRIVATE ble_smp)

if(MSVC)
    target_compile_options(smp_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(smp_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_test(NAME smp_unit_tests COMMAND smp_tests)
