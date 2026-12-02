cmake_minimum_required(VERSION 3.16)
project(knx_firewall VERSION 1.0.0 LANGUAGES CXX)

# On some macOS images the default /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail when no active developer directory is
# configured, while the real tools are inside the Command Line Tools tree.
# Prefer the CLT archiver when it is present so the static library builds
# without any extra environment setup.
if(APPLE)
    set(_knx_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_knx_clt_bin}/ar")
        set(CMAKE_AR "${_knx_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
        if(EXISTS "${_knx_clt_bin}/ranlib")
            set(CMAKE_RANLIB "${_knx_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

# Zero third-party dependencies: C++17 standard library only.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(knx_firewall STATIC
    src/error_code.cpp
    src/secure_wrapper.cpp
    src/cemi.cpp
    src/policy.cpp
    src/firewall.cpp
)

target_include_directories(knx_firewall PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(knx_firewall PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(knx_firewall PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
    )
endif()

enable_testing()
add_subdirectory(tests)
