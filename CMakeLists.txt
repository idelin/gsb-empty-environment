cmake_minimum_required(VERSION 3.16)
project(fits_guard CXX)

# Some macOS shells expose the /usr/bin/ar xcode-select shim, which fails when
# no active developer directory is configured even though the Command Line
# Tools toolchain is present. Prefer the real CLT archiver in that case.
if(APPLE)
    if(NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
            set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
                CACHE FILEPATH "Archiver" FORCE)
        endif()
    endif()
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
        if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
            set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
                CACHE FILEPATH "Ranlib" FORCE)
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(FITS_GUARD_BUILD_TESTS "Build the unit test suite" ON)
option(FITS_GUARD_BUILD_TOOLS "Build CLI, fixture generator and example" ON)
option(FITS_GUARD_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

add_library(fits_guard
    src/fits_guard.cpp
)

target_include_directories(fits_guard
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

if(MSVC)
    target_compile_options(fits_guard PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(fits_guard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow
        -Wno-unused-parameter
    )
endif()

if(FITS_GUARD_SANITIZE)
    target_compile_options(fits_guard PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer
    )
    target_link_options(fits_guard PUBLIC
        -fsanitize=address,undefined
    )
endif()

if(FITS_GUARD_BUILD_TESTS)
    enable_testing()

    add_executable(fits_guard_tests
        tests/test_fits_guard.cpp
    )
    target_link_libraries(fits_guard_tests PRIVATE fits_guard)
    if(MSVC)
        target_compile_options(fits_guard_tests PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(fits_guard_tests PRIVATE
            -Wall -Wextra -Wpedantic -Wshadow
        )
    endif()
    if(FITS_GUARD_SANITIZE)
        target_compile_options(fits_guard_tests PRIVATE
            -fsanitize=address,undefined -fno-omit-frame-pointer
        )
        target_link_options(fits_guard_tests PRIVATE
            -fsanitize=address,undefined
        )
    endif()

    add_test(NAME unit_tests COMMAND fits_guard_tests)

    if(FITS_GUARD_BUILD_TOOLS)
        add_executable(fits_gen_fixtures tools/gen_fixtures.cpp)
        target_include_directories(fits_gen_fixtures PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests
        )
        target_link_libraries(fits_gen_fixtures PRIVATE fits_guard)

        add_executable(fits_check tools/fits_check.cpp)
        target_link_libraries(fits_check PRIVATE fits_guard)

        add_executable(fits_guard_example examples/basic_usage.cpp)
        target_link_libraries(fits_guard_example PRIVATE fits_guard)

        set(FITS_FIXTURE_DIR "${CMAKE_BINARY_DIR}/fixtures")
        file(MAKE_DIRECTORY "${FITS_FIXTURE_DIR}")
        add_test(NAME generate_fixtures
                 COMMAND fits_gen_fixtures "${FITS_FIXTURE_DIR}")

        add_test(NAME cli_valid_multi
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/valid_multi.fits")
        add_test(NAME example_valid_multi
                 COMMAND fits_guard_example "${FITS_FIXTURE_DIR}/valid_multi.fits")

        add_test(NAME cli_overflow_blocked
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/overflow.fits")
        set_tests_properties(cli_overflow_blocked PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_duplicate_blocked
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/duplicate.fits")
        set_tests_properties(cli_duplicate_blocked PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_truncated_blocked
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/truncated.fits")
        set_tests_properties(cli_truncated_blocked PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_heap_oob_blocked
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/heap_oob.fits")
        set_tests_properties(cli_heap_oob_blocked PROPERTIES WILL_FAIL TRUE)

        add_test(NAME cli_heap_negative_blocked
                 COMMAND fits_check "${FITS_FIXTURE_DIR}/heap_negative.fits")
        set_tests_properties(cli_heap_negative_blocked PROPERTIES WILL_FAIL TRUE)

        set_tests_properties(
            cli_valid_multi example_valid_multi
            cli_overflow_blocked cli_duplicate_blocked
            cli_truncated_blocked cli_heap_oob_blocked
            cli_heap_negative_blocked
            PROPERTIES DEPENDS generate_fixtures
        )
    endif()
endif()
