cmake_minimum_required(VERSION 3.16)
project(snapshot_scan LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SS_BUILD_TESTS "Build snapshot_scan test suite" ON)
option(SS_BUILD_CLI "Build snapshot_scan CLI" ON)
option(SS_BUILD_EXAMPLES "Build snapshot_scan examples" ON)

find_package(Threads REQUIRED)

set(SS_WARNING_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_library(snapshot_scan STATIC
    src/status.cpp
    src/types.cpp
    src/paths.cpp
    src/sha256.cpp
    src/path_guard.cpp
    src/hardlinks.cpp
    src/diff.cpp
    src/scanner.cpp
    src/posix_vfs.cpp
    src/sim_vfs.cpp
    src/mountinfo.cpp
)

target_include_directories(snapshot_scan PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(snapshot_scan PRIVATE ${SS_WARNING_FLAGS})
target_link_libraries(snapshot_scan PUBLIC Threads::Threads)

if(SS_BUILD_CLI)
    add_executable(ss_scan_cli tools/ss_scan_cli.cpp)
    target_link_libraries(ss_scan_cli PRIVATE snapshot_scan)
    target_compile_options(ss_scan_cli PRIVATE ${SS_WARNING_FLAGS})
endif()

if(SS_BUILD_EXAMPLES)
    add_executable(ss_quickstart examples/quickstart.cpp)
    target_link_libraries(ss_quickstart PRIVATE snapshot_scan)
    target_compile_options(ss_quickstart PRIVATE ${SS_WARNING_FLAGS})
endif()

if(SS_BUILD_TESTS)
    enable_testing()

    add_executable(ss_tests
        tests/main.cpp
        tests/test_sha256.cpp
        tests/test_paths_guard.cpp
        tests/test_hardlinks.cpp
        tests/test_scanner_sim.cpp
        tests/test_diff.cpp
        tests/test_posix_scan.cpp
        tests/test_concurrent_hijack.cpp
        tests/test_mountinfo.cpp
    )
    target_link_libraries(ss_tests PRIVATE snapshot_scan)
    target_compile_options(ss_tests PRIVATE ${SS_WARNING_FLAGS})

    add_test(NAME unit_suite COMMAND ss_tests)

    add_executable(ss_real_mount_test tests/test_real_mount.cpp)
    target_link_libraries(ss_real_mount_test PRIVATE snapshot_scan)
    target_compile_options(ss_real_mount_test PRIVATE ${SS_WARNING_FLAGS})

    add_test(NAME real_mount_boundary
        COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/run_real_mount_test.sh
                $<TARGET_FILE:ss_real_mount_test>)
    set_tests_properties(real_mount_boundary PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 60)
    set_tests_properties(unit_suite PROPERTIES TIMEOUT 120)
endif()
