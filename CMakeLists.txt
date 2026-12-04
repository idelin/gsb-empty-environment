cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT DEFINED CMAKE_AR)
    set(_EROFS_GUARD_CLT_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(EXISTS "${_EROFS_GUARD_CLT_AR}")
        set(CMAKE_AR "${_EROFS_GUARD_CLT_AR}" CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

project(erofs_guard LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(EROFS_GUARD_BUILD_TESTS "Build EROFS guard unit and integration tests" ON)

include(GNUInstallDirs)

add_library(erofs_guard STATIC
    src/erofs_guard.cpp
)

target_include_directories(erofs_guard PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_compile_features(erofs_guard PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(erofs_guard PRIVATE /W4 /permissive-)
else()
    target_compile_options(erofs_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(erofs_scan tools/erofs_scan.cpp)
target_link_libraries(erofs_scan PRIVATE erofs_guard)
if(MSVC)
    target_compile_options(erofs_scan PRIVATE /W4 /permissive-)
else()
    target_compile_options(erofs_scan PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(EROFS_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(erofs_guard_tests
        tests/test_erofs_guard.cpp
    )
    target_include_directories(erofs_guard_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(erofs_guard_tests PRIVATE erofs_guard)
    if(MSVC)
        target_compile_options(erofs_guard_tests PRIVATE /W4 /permissive-)
    else()
        target_compile_options(erofs_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(
        NAME erofs_guard_unit
        COMMAND erofs_guard_tests
    )

    add_executable(erofs_guard_fuzz_smoke
        tests/fuzz_smoke.cpp
    )
    target_include_directories(erofs_guard_fuzz_smoke PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )
    target_link_libraries(erofs_guard_fuzz_smoke PRIVATE erofs_guard)
    if(MSVC)
        target_compile_options(erofs_guard_fuzz_smoke PRIVATE /W4 /permissive-)
    else()
        target_compile_options(erofs_guard_fuzz_smoke PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(
        NAME erofs_guard_fuzz_smoke
        COMMAND erofs_guard_fuzz_smoke
    )

    set(EROFS_FIXTURE_DIR "${CMAKE_BINARY_DIR}/fixtures")
    add_test(
        NAME erofs_guard_generate_fixtures
        COMMAND erofs_guard_tests --write-fixtures "${EROFS_FIXTURE_DIR}"
    )
    set_tests_properties(erofs_guard_generate_fixtures PROPERTIES
        FIXTURES_SETUP erofs_guard_fixtures
    )

    add_test(
        NAME erofs_scan_help
        COMMAND erofs_scan --help
    )

    add_test(
        NAME erofs_scan_valid_json
        COMMAND erofs_scan "${EROFS_FIXTURE_DIR}/valid.ero" --json
    )
    set_tests_properties(erofs_scan_valid_json PROPERTIES
        FIXTURES_REQUIRED erofs_guard_fixtures
    )

    foreach(attack_case
        crc-tampered
        non-monotonic-nameoff
        path-traversal
        directory-cycle
        directory-hardlink
        invalid-block-bits
        meta-block-out-of-range
        compress-out-of-range
        compress-bomb
        invalid-algorithm
    )
        add_test(
            NAME "erofs_scan_attack_${attack_case}"
            COMMAND erofs_scan "${EROFS_FIXTURE_DIR}/${attack_case}.ero"
        )
        set_tests_properties("erofs_scan_attack_${attack_case}" PROPERTIES
            FIXTURES_REQUIRED erofs_guard_fixtures
            WILL_FAIL TRUE
        )
    endforeach()
endif()
install(TARGETS erofs_guard erofs_scan
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/erofs_guard
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
