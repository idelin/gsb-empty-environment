cmake_minimum_required(VERSION 3.16)

# On some macOS sandboxes / minimal Command Line Tools installs, /usr/bin/ar
# and /usr/bin/ranlib are xcode-select shims that fail when no active
# developer directory (or xcrun) is available. Use the real tools shipped
# with the Command Line Tools tree when present. This only affects Apple
# platforms and is a no-op on Linux/other toolchains.
if(APPLE)
    set(_RDMA_GUARD_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_RDMA_GUARD_CLT_BIN}/ar"
       AND (NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$"))
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver for static libraries" FORCE)
    endif()
    if(EXISTS "${_RDMA_GUARD_CLT_BIN}/ranlib"
       AND (NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$"))
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Index generator for static libraries" FORCE)
    endif()
    unset(_RDMA_GUARD_CLT_BIN)
endif()

project(rdma_keyguard
    VERSION 1.0.0
    DESCRIPTION "C++17 RDMA memory-key and access-control validation library"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(RDMA_GUARD_BUILD_TESTS "Build the rdma_guard unit test suite" ON)
option(RDMA_GUARD_BUILD_EXAMPLES "Build the basic usage example" ON)

add_library(rdma_guard STATIC
    src/rdma_guard.cpp
)
add_library(rdma_guard::rdma_guard ALIAS rdma_guard)

target_include_directories(rdma_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_options(rdma_guard PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
)

set_target_properties(rdma_guard PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

if(RDMA_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(rdma_guard_tests
        tests/test_rdma_guard.cpp
    )
    target_link_libraries(rdma_guard_tests PRIVATE rdma_guard::rdma_guard)
    target_compile_options(rdma_guard_tests PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
    )

    add_test(NAME rdma_guard_unit_tests
             COMMAND rdma_guard_tests)
endif()

if(RDMA_GUARD_BUILD_EXAMPLES)
    add_executable(rdma_guard_example
        examples/basic_usage.cpp
    )
    target_link_libraries(rdma_guard_example PRIVATE rdma_guard::rdma_guard)
    target_compile_options(rdma_guard_example PRIVATE
        $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall -Wextra -Wpedantic>
    )
endif()

include(GNUInstallDirs)
install(TARGETS rdma_guard
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/rdma_guard
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
