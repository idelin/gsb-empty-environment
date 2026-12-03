cmake_minimum_required(VERSION 3.16)
project(w04_69fbf22fb3 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PACE_BUILD_TESTS "Build the PACE self-contained test suite" ON)

# Restricted macOS sessions may expose the xcode-select shims at /usr/bin/ar
# and /usr/bin/ranlib, which fail without a GUI developer-tools session.
# Prefer the real archive tools shipped beside the active C++ compiler.
if(APPLE)
    get_filename_component(_pace_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_pace_toolchain_bin "${_pace_cxx_real}" DIRECTORY)
    if(EXISTS "${_pace_toolchain_bin}/ar")
        set(CMAKE_AR "${_pace_toolchain_bin}/ar" CACHE FILEPATH "Archive tool" FORCE)
    endif()
    if(EXISTS "${_pace_toolchain_bin}/ranlib")
        set(CMAKE_RANLIB "${_pace_toolchain_bin}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
    elseif(EXISTS "${_pace_toolchain_bin}/libtool")
        set(CMAKE_RANLIB "${_pace_toolchain_bin}/libtool" CACHE FILEPATH "Ranlib tool" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Zero-dependency PACE state machine / verification library
# ---------------------------------------------------------------------------
add_library(pace_core STATIC
    src/util.cpp
    src/der.cpp
    src/oid.cpp
    src/authdata.cpp
    src/pace_session.cpp
)

target_include_directories(pace_core PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(pace_core PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(pace_core PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

# ---------------------------------------------------------------------------
# Self-contained C++17 test suite (bundles reference AES/CMAC/SHA/EC math)
# ---------------------------------------------------------------------------
if(PACE_BUILD_TESTS)
    enable_testing()

    add_executable(pace_tests
        tests/fake_crypto.cpp
        tests/pace_tests.cpp
    )

    target_include_directories(pace_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(pace_tests PRIVATE pace_core)
    target_compile_features(pace_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(pace_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()

    add_test(NAME pace_tests COMMAND pace_tests)
endif()
