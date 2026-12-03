cmake_minimum_required(VERSION 3.16)

# Some macOS images ship the standalone Command Line Tools under
# /Library/Developer/CommandLineTools while xcode-select has no active
# developer directory. In that state the /usr/bin/ar and /usr/bin/ranlib
# shims fail with "xcode-select: error". Prefer the real CLT binutils when
# the shim would be selected. This is a no-op on non-Apple platforms and when
# a working archiver was already provided on the command line.
if(APPLE)
    set(_vsafe_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_vsafe_clt_bin}/ar" AND
       (NOT DEFINED CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
        set(CMAKE_AR "${_vsafe_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${_vsafe_clt_bin}/ranlib" AND
       (NOT DEFINED CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
        set(CMAKE_RANLIB "${_vsafe_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
    unset(_vsafe_clt_bin)
endif()

project(vsafe_virtio_guard
    VERSION 1.0.0
    DESCRIPTION "Dependency-free C++17 Virtio 1.2 descriptor verification and DMA defense library"
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(VSAFE_BUILD_TESTS "Build the vsafe test suite" ON)
option(VSAFE_BUILD_EXAMPLE "Build the vsafe usage example" ON)
option(VSAFE_ENABLE_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

# ---------------------------------------------------------------------------
# Core library: static, no third-party dependencies.
# ---------------------------------------------------------------------------
add_library(vsafe STATIC
    src/GpaMemoryMap.cpp
    src/SplitQueueGuard.cpp
    src/PackedQueueGuard.cpp
)

add_library(vsafe::vsafe ALIAS vsafe)

target_include_directories(vsafe
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(vsafe PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(vsafe PRIVATE /W4 /permissive-)
else()
    target_compile_options(vsafe PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    if(VSAFE_ENABLE_WARNINGS_AS_ERRORS)
        target_compile_options(vsafe PRIVATE -Werror)
    endif()
endif()

# ---------------------------------------------------------------------------
# Tests (tiny dependency-free registration harness).
# ---------------------------------------------------------------------------
if(VSAFE_BUILD_TESTS)
    enable_testing()

    add_executable(vsafe_tests
        tests/test_main.cpp
        tests/test_gpa_map.cpp
        tests/test_split_guard.cpp
        tests/test_packed_guard.cpp
    )
    target_link_libraries(vsafe_tests PRIVATE vsafe)
    target_include_directories(vsafe_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)

    if(MSVC)
        target_compile_options(vsafe_tests PRIVATE /W4)
    else()
        target_compile_options(vsafe_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()

    add_test(NAME vsafe_tests COMMAND vsafe_tests)

    # Optional sanitizer run target for local validation.
    add_executable(vsafe_tests_asan EXCLUDE_FROM_ALL
        tests/test_main.cpp
        tests/test_gpa_map.cpp
        tests/test_split_guard.cpp
        tests/test_packed_guard.cpp
    )
    target_link_libraries(vsafe_tests_asan PRIVATE vsafe)
    target_include_directories(vsafe_tests_asan PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_compile_options(vsafe_tests_asan PRIVATE
        -Wall -Wextra -Wpedantic
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
    )
    target_link_options(vsafe_tests_asan PRIVATE -fsanitize=address,undefined)
endif()

# ---------------------------------------------------------------------------
# Usage example (also acts as a public-API compile smoke test).
# ---------------------------------------------------------------------------
if(VSAFE_BUILD_EXAMPLE)
    add_executable(vsafe_example examples/usage_example.cpp)
    target_link_libraries(vsafe_example PRIVATE vsafe)
    if(MSVC)
        target_compile_options(vsafe_example PRIVATE /W4)
    else()
        target_compile_options(vsafe_example PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME vsafe_example COMMAND vsafe_example)
endif()

# ---------------------------------------------------------------------------
# Install rules (optional; the library is also usable directly from source).
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS vsafe
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/vsafe
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)
