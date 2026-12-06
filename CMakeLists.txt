cmake_minimum_required(VERSION 3.16)
project(protvirt_sehdr_arb CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Archiver selection robustness: in some sandboxed macOS toolchains the
# PATH-resolved /usr/bin/ar is an xcode-select launcher that fails without an
# active developer directory, while the real archiver sits next to the
# resolved compiler. Prefer that sibling when present; elsewhere this is a
# no-op (the compiler directory usually already provides the system ar).
get_filename_component(_pv_cxx_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
get_filename_component(_pv_toolchain_bin_dir "${_pv_cxx_compiler_real}" DIRECTORY)
if(EXISTS "${_pv_toolchain_bin_dir}/ar")
    set(CMAKE_AR "${_pv_toolchain_bin_dir}/ar" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "${_pv_toolchain_bin_dir}/ranlib")
        set(CMAKE_RANLIB "${_pv_toolchain_bin_dir}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(PROTVIRT_BUILD_TESTS "Build the unit test executable" ON)
option(PROTVIRT_BUILD_EXAMPLES "Build the demo executable" ON)

# ---------------------------------------------------------------------------
# Embeddable static arbitration library: pure C++17 standard library.
# ---------------------------------------------------------------------------
add_library(protvirt_arb STATIC
    src/sha512.cpp
    src/aes_gcm.cpp
    src/sehdr.cpp
    src/page_arbiter.cpp
)
add_library(protvirt::arb ALIAS protvirt_arb)

target_include_directories(protvirt_arb PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(protvirt_arb PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

set_target_properties(protvirt_arb PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

# ---------------------------------------------------------------------------
# Unit tests (small dependency-free harness, registered with CTest).
# ---------------------------------------------------------------------------
if(PROTVIRT_BUILD_TESTS)
    enable_testing()

    add_executable(protvirt_tests
        tests/test_main.cpp
        tests/test_crypto.cpp
        tests/test_sehdr.cpp
        tests/test_page_arbiter.cpp
        tests/test_e2e.cpp
    )
    target_include_directories(protvirt_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(protvirt_tests PRIVATE protvirt::arb)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(protvirt_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME protvirt_unit_tests
             COMMAND protvirt_tests
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    # Also expose a verbose target for direct invocation.
    add_custom_target(check COMMAND protvirt_tests DEPENDS protvirt_tests)
endif()

# ---------------------------------------------------------------------------
# Walkthrough demo.
# ---------------------------------------------------------------------------
if(PROTVIRT_BUILD_EXAMPLES)
    add_executable(protvirt_demo examples/sehdr_demo.cpp)
    target_link_libraries(protvirt_demo PRIVATE protvirt::arb)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(protvirt_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------------------------------------------------------------------------
# Optional installation for embedding hosts.
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS protvirt_arb
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/protvirt
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        FILES_MATCHING PATTERN "*.hpp")
