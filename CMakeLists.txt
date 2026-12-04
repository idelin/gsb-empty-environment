cmake_minimum_required(VERSION 3.16)
project(w05_f0cc74518e CXX)

# In the sandboxed Apple toolchain the generic /usr/bin/ar and /usr/bin/git
# shims can fail with "xcode-select: No developer tools were found" even
# though the real Command Line Tools binaries exist.  Prefer the real CLT
# archiver when present; this is a no-op on other platforms or normal hosts.
if(APPLE)
    set(_WIM_AUDIT_CLT_BIN "/Library/Developer/CommandLineTools/usr/bin")
    if(EXISTS "${_WIM_AUDIT_CLT_BIN}/ar")
        set(CMAKE_AR "${_WIM_AUDIT_CLT_BIN}/ar" CACHE FILEPATH "Static archiver" FORCE)
        if(EXISTS "${_WIM_AUDIT_CLT_BIN}/ranlib")
            set(CMAKE_RANLIB "${_WIM_AUDIT_CLT_BIN}/ranlib" CACHE FILEPATH "Archive indexer" FORCE)
        endif()
    endif()
    unset(_WIM_AUDIT_CLT_BIN)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(WIM_AUDIT_BUILD_TESTS "Build wim_audit unit tests" ON)
option(WIM_AUDIT_BUILD_TOOLS "Build wim_audit CLI and sample generator" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---------------------------------------------------------------------------
# Importable static vulnerability-detection library (C++17, stdlib only).
# ---------------------------------------------------------------------------
add_library(wim_audit STATIC
    src/wim_audit.cpp
)
add_library(wim_audit::wim_audit ALIAS wim_audit)

target_include_directories(wim_audit PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(wim_audit PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(wim_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(wim_audit PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast)
endif()

include(GNUInstallDirs)
install(TARGETS wim_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/wim_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# ---------------------------------------------------------------------------
# Tools
# ---------------------------------------------------------------------------
if(WIM_AUDIT_BUILD_TOOLS)
    add_executable(wim_audit_cli tools/wim_audit_cli.cpp)
    target_link_libraries(wim_audit_cli PRIVATE wim_audit::wim_audit)
    if(NOT MSVC)
        target_compile_options(wim_audit_cli PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast)
    endif()
    install(TARGETS wim_audit_cli RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

    add_executable(gen_wim_samples tools/gen_samples.cpp)
    target_include_directories(gen_wim_samples PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(gen_wim_samples PRIVATE wim_audit::wim_audit)
    if(NOT MSVC)
        target_compile_options(gen_wim_samples PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast)
    endif()
endif()

# ---------------------------------------------------------------------------
# Unit tests + CTest
# ---------------------------------------------------------------------------
if(WIM_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(wim_audit_tests tests/test_wim_audit.cpp)
    target_include_directories(wim_audit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_compile_definitions(wim_audit_tests PRIVATE
        WIM_AUDIT_SAMPLE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/samples"
    )
    target_link_libraries(wim_audit_tests PRIVATE wim_audit::wim_audit)
    if(NOT MSVC)
        target_compile_options(wim_audit_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow -Wold-style-cast)
    endif()

    add_test(NAME unit COMMAND wim_audit_tests)

    if(WIM_AUDIT_BUILD_TOOLS)
        # Regenerate the committed sample set before the sample-file test runs.
        add_test(NAME generate_samples
            COMMAND gen_wim_samples "${CMAKE_CURRENT_SOURCE_DIR}/samples")
        set_tests_properties(unit PROPERTIES DEPENDS generate_samples)

        add_test(NAME cli_valid
            COMMAND wim_audit_cli "${CMAKE_CURRENT_SOURCE_DIR}/samples/valid.wim")

        add_test(NAME cli_cycle_malicious
            COMMAND wim_audit_cli "${CMAKE_CURRENT_SOURCE_DIR}/samples/mal_dir_cycle.wim")
        set_tests_properties(cli_cycle_malicious PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_bomb_json
            COMMAND wim_audit_cli --json
                    "${CMAKE_CURRENT_SOURCE_DIR}/samples/mal_decompression_bomb.wim")
        set_tests_properties(cli_bomb_json PROPERTIES WILL_FAIL TRUE)
    endif()
endif()
