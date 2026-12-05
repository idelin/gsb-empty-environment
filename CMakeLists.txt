cmake_minimum_required(VERSION 3.16)

# In some sandboxed macOS harness images /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail ("No developer tools were found") without a
# GUI session, even though the real tools are installed under the Command
# Line Tools. Put the real toolchain directory first on PATH before CMake
# detects binutils so static archives build out of the box.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(ENV{PATH}
        "/Library/Developer/CommandLineTools/usr/bin:$ENV{PATH}")
endif()

project(w06_58328f19d8 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Belt-and-braces: if a configure cache still points at the shim archivers,
# redirect them to the working Command Line Tools binaries.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(CMAKE_AR MATCHES "^/usr/bin/ar$" OR NOT CMAKE_AR)
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$" OR NOT CMAKE_RANLIB)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Core C++17 library: Thunderbolt/USB4 topology security arbitration.
add_library(gsb_core STATIC
    src/types.cpp
    src/crc32c.cpp
    src/crypto.cpp
    src/route.cpp
    src/drom.cpp
    src/hopid.cpp
    src/acl.cpp
    src/challenge.cpp
    src/manager.cpp
)

target_include_directories(gsb_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(gsb_core PRIVATE
    -Wall -Wextra -Wpedantic
)

# Independent test suite (tiny built-in framework, no third-party deps).
add_executable(gsb_tests
    tests/test_main.cpp
    tests/test_crypto.cpp
    tests/test_drom.cpp
    tests/test_route.cpp
    tests/test_policy.cpp
    tests/test_sl2.cpp
    tests/test_hotplug.cpp
    tests/test_acl_hopid.cpp
    tests/test_sl3.cpp
)

target_link_libraries(gsb_tests PRIVATE gsb_core)

target_compile_options(gsb_tests PRIVATE
    -Wall -Wextra -Wpedantic
)

enable_testing()
add_test(NAME gsb_security_suite COMMAND gsb_tests)

# Convenience target: build and run the suite.
add_custom_target(check
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS gsb_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
)
