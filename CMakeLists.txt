cmake_minimum_required(VERSION 3.16)

# Some macOS sandboxes ship /usr/bin/ar and /usr/bin/ranlib as xcode-select
# shims that fail when no active developer directory is configured. Prefer the
# real Command Line Tools archive binaries in that case; normal toolchains
# (where CMAKE_AR is already a working archiver) are untouched.
if(APPLE)
    if((NOT DEFINED CMAKE_AR) OR CMAKE_AR MATCHES "^/usr/bin/ar$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Archiver for static libraries" FORCE)
        endif()
    endif()
    if((NOT DEFINED CMAKE_RANLIB) OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Ranlib for static libraries" FORCE)
        endif()
    endif()
endif()

project(w07_1fba075e1f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SIMCRYPT_BUILD_TESTS "Build SimulCrypt unit tests" ON)
option(SIMCRYPT_BUILD_EXAMPLES "Build SimulCrypt embedding example" ON)

add_library(simcrypt_secure STATIC
    src/sha256.cpp
    src/hmac.cpp
    src/protocol.cpp
    src/gateway.cpp
)

target_include_directories(simcrypt_secure PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_target_properties(simcrypt_secure PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(SIMCRYPT_BUILD_TESTS)
    enable_testing()

    add_executable(simcrypt_tests tests/test_simcrypt.cpp)
    target_link_libraries(simcrypt_tests PRIVATE simcrypt_secure)

    add_test(NAME simcrypt_unit_tests
             COMMAND simcrypt_tests)

    # Also exercise the library under AddressSanitizer/UBSan when the toolchain
    # supports it; the plain test target remains the default ctest entry.
    add_executable(simcrypt_tests_asan tests/test_simcrypt.cpp)
    target_link_libraries(simcrypt_tests_asan PRIVATE simcrypt_secure)
    target_compile_options(simcrypt_tests_asan PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(simcrypt_tests_asan PRIVATE
        -fsanitize=address,undefined)
    add_test(NAME simcrypt_unit_tests_asan
             COMMAND simcrypt_tests_asan)
endif()

if(SIMCRYPT_BUILD_EXAMPLES)
    add_executable(simcrypt_demo examples/gateway_demo.cpp)
    target_link_libraries(simcrypt_demo PRIVATE simcrypt_secure)
    add_test(NAME simcrypt_demo COMMAND simcrypt_demo)
endif()

# Strict warnings for GCC/Clang (including AppleClang). The library and tests
# are kept warning-free under these flags.
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    foreach(simcrypt_target simcrypt_secure simcrypt_tests simcrypt_tests_asan
                            simcrypt_demo)
        if(TARGET ${simcrypt_target})
            target_compile_options(${simcrypt_target} PRIVATE
                -Wall -Wextra -Wpedantic -Wshadow)
        endif()
    endforeach()
endif()
