cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar" AND NOT CMAKE_AR)
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archive tool" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Static archive index tool" FORCE)
endif()

project(shim6_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

add_library(shim6_security STATIC
    src/error.cpp
    src/bytes.cpp
    src/sha256.cpp
    src/hmac.cpp
    src/random.cpp
    src/address.cpp
    src/codec.cpp
    src/validator.cpp
    src/context.cpp
    src/handshake.cpp
    src/reap.cpp
    src/update.cpp
)

target_include_directories(shim6_security PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(shim6_security PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
)

option(SHIM6_BUILD_TESTS "Build SHIM6 security state-machine tests" ON)

if(SHIM6_BUILD_TESTS)
    enable_testing()

    add_executable(shim6_tests
        tests/test_main.cpp
        tests/test_crypto.cpp
        tests/test_codec.cpp
        tests/test_handshake.cpp
        tests/test_reap.cpp
        tests/test_attacks.cpp
        tests/test_update.cpp
    )

    target_link_libraries(shim6_tests PRIVATE shim6_security)
    target_compile_options(shim6_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
        -Wsign-conversion
    )

    add_test(NAME shim6_security_suite COMMAND shim6_tests)
endif()
