cmake_minimum_required(VERSION 3.16)
project(lmdb_audit VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(LMDB_AUDIT_BUILD_TESTS "Build lmdb_audit unit tests" ON)
option(LMDB_AUDIT_BUILD_TOOLS "Build lmdb-audit CLI and sample generator" ON)

# On Apple machines whose xcode-select developer directory is unset (common in
# sandboxed/CI shells), /usr/bin/ar and /usr/bin/ranlib are shims that fail.
# Prefer the real Command Line Tools binutils when present; this is a no-op
# on other platforms and for normal Xcode setups.
if(APPLE)
    find_program(LMDB_CLUT_AR NAMES ar
                 PATHS /Library/Developer/CommandLineTools/usr/bin NO_DEFAULT_PATH)
    find_program(LMDB_CLUT_RANLIB NAMES ranlib
                 PATHS /Library/Developer/CommandLineTools/usr/bin NO_DEFAULT_PATH)
    if(LMDB_CLUT_AR)
        set(CMAKE_AR "${LMDB_CLUT_AR}" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(LMDB_CLUT_RANLIB)
        set(CMAKE_RANLIB "${LMDB_CLUT_RANLIB}" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

# ---------------------------------------------------------------------------
# Static, dependency-free C++17 audit library
# ---------------------------------------------------------------------------
add_library(lmdb_audit STATIC
    src/engine.cpp
    src/report.cpp
)

target_include_directories(lmdb_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_target_properties(lmdb_audit PROPERTIES
    POSITION_INDEPENDENT_CODE ON
    CXX_VISIBILITY_PRESET hidden
)

if(MSVC)
    target_compile_options(lmdb_audit PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(lmdb_audit PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        -Wno-sign-conversion
    )
endif()

# ---------------------------------------------------------------------------
# CLI and sample generator
# ---------------------------------------------------------------------------
if(LMDB_AUDIT_BUILD_TOOLS)
    add_executable(lmdb-audit src/cli_main.cpp)
    target_link_libraries(lmdb-audit PRIVATE lmdb_audit)

    add_executable(lmdb-make-samples tools/make_samples.cpp)
    target_include_directories(lmdb-make-samples PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools
    )
    target_link_libraries(lmdb-make-samples PRIVATE lmdb_audit)

    add_custom_target(generate-samples
        COMMAND lmdb-make-samples ${CMAKE_CURRENT_SOURCE_DIR}/samples
        DEPENDS lmdb-make-samples
        COMMENT "Regenerating the two-class sample corpus under samples/"
        VERBATIM
    )
endif()

# ---------------------------------------------------------------------------
# Tests (custom zero-dependency harness + CTest CLI smoke)
# ---------------------------------------------------------------------------
if(LMDB_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(lmdb_audit_tests tests/test_lmdb_audit.cpp)
    target_include_directories(lmdb_audit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tools
    )
    target_compile_definitions(lmdb_audit_tests PRIVATE
        LMDB_AUDIT_SAMPLE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples"
    )
    target_link_libraries(lmdb_audit_tests PRIVATE lmdb_audit)
    if(NOT MSVC)
        target_compile_options(lmdb_audit_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()

    add_test(NAME lmdb_audit_tests COMMAND lmdb_audit_tests)

    if(LMDB_AUDIT_BUILD_TOOLS)
        add_test(NAME cli_smoke
            COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
                    $<TARGET_FILE:lmdb-audit>
                    ${CMAKE_CURRENT_SOURCE_DIR}/samples
        )
    endif()
endif()

# ---------------------------------------------------------------------------
# Installation / importability
# ---------------------------------------------------------------------------
include(GNUInstallDirs)
install(TARGETS lmdb_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/lmdb_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.h"
)
if(LMDB_AUDIT_BUILD_TOOLS)
    install(TARGETS lmdb-audit lmdb-make-samples
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
endif()
