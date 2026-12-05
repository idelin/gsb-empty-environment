cmake_minimum_required(VERSION 3.16)

# Some sandbox images expose /usr/bin/ar as an xcode-select dispatch stub that
# fails when the active developer directory is unset, while the real archiver
# lives in the Command Line Tools prefix. Pick a working ar before project()
# so static library archiving does not depend on xcode-select state.
set(_UDIF_AR_CANDIDATES "")
if(DEFINED ENV{DEVELOPER_DIR} AND NOT "$ENV{DEVELOPER_DIR}" STREQUAL "")
    list(APPEND _UDIF_AR_CANDIDATES "$ENV{DEVELOPER_DIR}/usr/bin/ar")
endif()
list(APPEND _UDIF_AR_CANDIDATES
    "/Library/Developer/CommandLineTools/usr/bin/ar"
    "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ar")

if(NOT CMAKE_AR)
    foreach(_ar_candidate IN LISTS _UDIF_AR_CANDIDATES)
        if(EXISTS "${_ar_candidate}")
            set(CMAKE_AR "${_ar_candidate}" CACHE FILEPATH "Static archiver" FORCE)
            break()
        endif()
    endforeach()
endif()
if(NOT CMAKE_RANLIB)
    set(_UDIF_RANLIB_CANDIDATES "")
    if(DEFINED ENV{DEVELOPER_DIR} AND NOT "$ENV{DEVELOPER_DIR}" STREQUAL "")
        list(APPEND _UDIF_RANLIB_CANDIDATES "$ENV{DEVELOPER_DIR}/usr/bin/ranlib")
    endif()
    list(APPEND _UDIF_RANLIB_CANDIDATES
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/ranlib")
    foreach(_ranlib_candidate IN LISTS _UDIF_RANLIB_CANDIDATES)
        if(EXISTS "${_ranlib_candidate}")
            set(CMAKE_RANLIB "${_ranlib_candidate}" CACHE FILEPATH "Index archiver" FORCE)
            break()
        endif()
    endforeach()
endif()

project(w06_bf7d2f4a97 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(UDIF_GUARD_BUILD_TESTS "Build udif_guard unit tests" ON)
option(UDIF_GUARD_BUILD_TOOLS "Build dmg_audit CLI and fixture generator" ON)
set(UDIF_GUARD_FIXTURE_DIR
    "${CMAKE_BINARY_DIR}/generated_fixtures"
    CACHE PATH "Directory for generated DMG test fixtures")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# ---- Static detection component (pure C++17 standard library) ----
add_library(dmg_guard STATIC
    src/koly.cpp
    src/mish.cpp
    src/audit.cpp
    src/report.cpp
    src/io.cpp
)
add_library(udif_guard::dmg_guard ALIAS dmg_guard)
target_include_directories(dmg_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
if(MSVC)
    target_compile_options(dmg_guard PRIVATE /W4 /permissive-)
else()
    target_compile_options(dmg_guard PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(UDIF_GUARD_BUILD_TOOLS)
    add_executable(dmg_audit tools/dmg_audit.cpp)
    target_link_libraries(dmg_audit PRIVATE dmg_guard)
    target_include_directories(dmg_audit PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    if(MSVC)
        target_compile_options(dmg_audit PRIVATE /W4)
    else()
        target_compile_options(dmg_audit PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_executable(dmg_guard_gen_fixtures tools/gen_fixtures.cpp)
    target_include_directories(dmg_guard_gen_fixtures PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(MSVC)
        target_compile_options(dmg_guard_gen_fixtures PRIVATE /W4)
    else()
        target_compile_options(dmg_guard_gen_fixtures PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_custom_target(generate_fixtures ALL
        COMMAND dmg_guard_gen_fixtures "${UDIF_GUARD_FIXTURE_DIR}"
        DEPENDS dmg_guard_gen_fixtures
        COMMENT "Generating DMG fixture corpus"
        VERBATIM)
endif()

if(UDIF_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(dmg_guard_tests
        tests/test_main.cpp
        tests/test_koly.cpp
        tests/test_mish.cpp
        tests/test_audit.cpp
        tests/test_fixture_files.cpp
        tests/test_fuzz.cpp
    )
    target_link_libraries(dmg_guard_tests PRIVATE dmg_guard)
    target_include_directories(dmg_guard_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
    if(MSVC)
        target_compile_options(dmg_guard_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(dmg_guard_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
    target_compile_definitions(dmg_guard_tests PRIVATE
        DMG_GUARD_FIXTURE_DIR="${UDIF_GUARD_FIXTURE_DIR}")

    add_test(NAME unit_tests COMMAND dmg_guard_tests)

    if(UDIF_GUARD_BUILD_TOOLS)
        add_dependencies(dmg_guard_tests generate_fixtures)

        add_test(NAME cli_valid_basic
            COMMAND dmg_audit "${UDIF_GUARD_FIXTURE_DIR}/valid_basic.dmg"
                    --block-ratio 100 --total-ratio 50)
        add_test(NAME cli_valid_multi_table
            COMMAND dmg_audit "${UDIF_GUARD_FIXTURE_DIR}/valid_multi_table.dmg")
        add_test(NAME cli_mal_sector_overlap
            COMMAND dmg_audit
                    "${UDIF_GUARD_FIXTURE_DIR}/mal_sector_overlap.dmg")
        set_tests_properties(cli_mal_sector_overlap PROPERTIES WILL_FAIL TRUE)
        add_test(NAME cli_json_mal_block_bomb
            COMMAND dmg_audit --json
                    "${UDIF_GUARD_FIXTURE_DIR}/mal_block_bomb.dmg")
        set_tests_properties(cli_json_mal_block_bomb PROPERTIES WILL_FAIL TRUE)
    endif()
endif()

# ---- Installation (static archive + public headers + CLI) ----
include(GNUInstallDirs)
install(TARGETS dmg_guard
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(UDIF_GUARD_BUILD_TOOLS)
    install(TARGETS dmg_audit
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
