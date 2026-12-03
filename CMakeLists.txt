cmake_minimum_required(VERSION 3.16)
project(w04_d38c51b9e9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Headless macOS sandboxes may resolve `ar`/`ranlib` to the /usr/bin xcode
# shims, which fail when no active developer directory is configured. Prefer
# the real Command Line Tools archiver when the shim would be selected. This
# is a no-op on Linux/Windows and on fully configured macOS toolchains.
if(APPLE)
    find_program(LORAWAN11_CLANG_AR NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH)
    if(LORAWAN11_CLANG_AR)
        set(CMAKE_AR "${LORAWAN11_CLANG_AR}" CACHE FILEPATH "Archiver" FORCE)
        find_program(LORAWAN11_CLANG_RANLIB NAMES ranlib
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH)
        if(LORAWAN11_CLANG_RANLIB)
            set(CMAKE_RANLIB "${LORAWAN11_CLANG_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
        endif()
        set(CMAKE_CXX_ARCHIVE_CREATE "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
        set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> <TARGET>")
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LORAWAN11_BUILD_TESTS "Build lorawan11 unit tests" ON)
option(LORAWAN11_BUILD_EXAMPLES "Build lorawan11 example CLI" ON)

# ---------------------------------------------------------------------------
# Zero-dependency embeddable LoRaWAN 1.1 security verification library
# ---------------------------------------------------------------------------
add_library(lorawan11_security STATIC
    src/types.cpp
    src/aes.cpp
    src/crypto.cpp
    src/frame.cpp
    src/fcnt.cpp
    src/join.cpp
    src/security.cpp
)

target_include_directories(lorawan11_security PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(lorawan11_security PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(lorawan11_security PRIVATE /W4 /utf-8)
else()
    target_compile_options(lorawan11_security PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
endif()

add_library(lorawan11::security ALIAS lorawan11_security)

# ---------------------------------------------------------------------------
# Unit tests (self-contained minimal harness, no external test dependency)
# ---------------------------------------------------------------------------
if(LORAWAN11_BUILD_TESTS)
    enable_testing()

    add_executable(lorawan11_tests
        tests/test_main.cpp
        tests/test_aes.cpp
        tests/test_frame.cpp
        tests/test_fcnt.cpp
        tests/test_crypto.cpp
        tests/test_join.cpp
        tests/test_security.cpp
    )
    target_link_libraries(lorawan11_tests PRIVATE lorawan11_security)
    target_compile_features(lorawan11_tests PRIVATE cxx_std_17)
    if(MSVC)
        target_compile_options(lorawan11_tests PRIVATE /W4 /utf-8)
    else()
        target_compile_options(lorawan11_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME core_protection COMMAND lorawan11_tests)

    # Convenience target: build and run the full suite.
    add_custom_target(check
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
        DEPENDS lorawan11_tests
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Running lorawan11 core protection unit tests")
endif()

# ---------------------------------------------------------------------------
# Optional command-line verification demo
# ---------------------------------------------------------------------------
if(LORAWAN11_BUILD_EXAMPLES)
    add_executable(lorawan11_verify examples/verify_frame.cpp)
    target_link_libraries(lorawan11_verify PRIVATE lorawan11::security)
    target_compile_features(lorawan11_verify PRIVATE cxx_std_17)
    if(NOT MSVC)
        target_compile_options(lorawan11_verify PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
