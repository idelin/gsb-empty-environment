cmake_minimum_required(VERSION 3.16)
project(w04_c08059a033 LANGUAGES CXX)

# Headless macOS sandbox workaround: /usr/bin/ar and /usr/bin/ranlib can be
# xcode-select shims that fail when no active developer directory is set, even
# though the real Command Line Tools toolchain (clang + ar) is installed. Pin
# the archiver to the one shipped next to the C++ compiler we will use. On
# normal systems this resolves to the same toolchain binary and is a no-op;
# non-Apple platforms are untouched.
if(APPLE)
    find_program(_EMF_FALLBACK_CXX NAMES clang++ c++ g++)
    if(_EMF_FALLBACK_CXX)
        get_filename_component(_emf_cxx_real "${_EMF_FALLBACK_CXX}" REALPATH)
        get_filename_component(_emf_tool_bin "${_emf_cxx_real}" DIRECTORY)
        if(EXISTS "${_emf_tool_bin}/ar")
            set(CMAKE_AR "${_emf_tool_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
            if(EXISTS "${_emf_tool_bin}/ranlib")
                set(CMAKE_RANLIB "${_emf_tool_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
            endif()
        endif()
    endif()
    unset(_EMF_FALLBACK_CXX CACHE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(EMF_AUDIT_BUILD_CLI "Build the emf_audit command-line tool" ON)
option(EMF_AUDIT_BUILD_TESTS "Build the emf_audit unit tests" ON)

# ---------------------------------------------------------------------------
# Static detection library (zero external dependencies; C++17 standard library)
# ---------------------------------------------------------------------------
add_library(emf_audit STATIC
    src/emf_audit.cpp
)
add_library(PairWise::emf_audit ALIAS emf_audit)

target_include_directories(emf_audit PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(emf_audit PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(emf_audit PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif()

# ---------------------------------------------------------------------------
# Optional CLI
# ---------------------------------------------------------------------------
if(EMF_AUDIT_BUILD_CLI)
    add_executable(emf_audit_cli tools/emf_audit_cli.cpp)
    target_link_libraries(emf_audit_cli PRIVATE emf_audit)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(emf_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()

# ---------------------------------------------------------------------------
# Unit tests (self-contained assertion harness; no third-party framework)
# ---------------------------------------------------------------------------
if(EMF_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(emf_audit_tests
        tests/test_emf_audit.cpp
    )
    target_link_libraries(emf_audit_tests PRIVATE emf_audit)
    target_include_directories(emf_audit_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests"
    )
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(emf_audit_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()

    add_test(NAME emf_audit_tests COMMAND emf_audit_tests)
    set_tests_properties(emf_audit_tests PROPERTIES TIMEOUT 30)
endif()

# ---------------------------------------------------------------------------
# Install rules (embeddable header + static library)
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS emf_audit
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)
install(DIRECTORY include/emf_audit
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    FILES_MATCHING PATTERN "*.hpp"
)
