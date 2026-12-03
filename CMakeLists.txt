cmake_minimum_required(VERSION 3.16)
project(w04_291e99b5f7 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Compatibility shim: in some macOS sandboxed toolchains the /usr/bin/ar
# shim cannot resolve the active developer directory (xcode-select has no
# active path), while the real archiver ships under CommandLineTools. Only
# redirect the archiver when CMake picked that exact broken shim and the
# CommandLineTools binary exists. User-supplied CMAKE_AR is never touched.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar"
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(RDMA_GUARD_BUILD_TESTS "Build rdma_guard unit tests" ON)
option(RDMA_GUARD_BUILD_EXAMPLES "Build rdma_guard demo" ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    set(RDMA_GUARD_WARN_FLAGS -Wall -Wextra -Wpedantic)
endif()

set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

set(RDMA_GUARD_SOURCES
    src/types.cpp
    src/wire.cpp
    src/psn_window.cpp
    src/memory_registry.cpp
    src/qp_table.cpp
    src/verifier.cpp
)

add_library(rdma_guard STATIC ${RDMA_GUARD_SOURCES})
target_include_directories(rdma_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_options(rdma_guard PRIVATE ${RDMA_GUARD_WARN_FLAGS})
target_link_libraries(rdma_guard PUBLIC Threads::Threads)
set_target_properties(rdma_guard PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    POSITION_INDEPENDENT_CODE ON)

if(RDMA_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(rdma_guard_tests
        tests/test_main.cpp
        tests/test_wire.cpp
        tests/test_psn_window.cpp
        tests/test_registry.cpp
        tests/test_verifier.cpp)
    target_include_directories(rdma_guard_tests PRIVATE tests)
    target_link_libraries(rdma_guard_tests PRIVATE rdma_guard)
    target_compile_options(rdma_guard_tests PRIVATE ${RDMA_GUARD_WARN_FLAGS})

    add_test(NAME rdma_guard_unit_tests COMMAND rdma_guard_tests)
endif()

if(RDMA_GUARD_BUILD_EXAMPLES)
    add_executable(rdma_guard_demo examples/demo.cpp)
    target_link_libraries(rdma_guard_demo PRIVATE rdma_guard)
    target_compile_options(rdma_guard_demo PRIVATE ${RDMA_GUARD_WARN_FLAGS})
    add_test(NAME rdma_guard_demo_smoke COMMAND rdma_guard_demo)
endif()

include(GNUInstallDirs)
install(TARGETS rdma_guard
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/rdma_guard
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
