cmake_minimum_required(VERSION 3.16)
project(w04_7d3078d87f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TDISP_BUILD_TESTS "Build TDISP validator unit tests" ON)
option(TDISP_BUILD_DEMO "Build TDISP monitor interception demo" ON)

add_library(tdisp_guard STATIC
    src/tdisp_types.cpp
    src/sha256.cpp
    src/tdisp_validator.cpp
    src/tdisp_monitor.cpp
)
target_include_directories(tdisp_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(tdisp_guard PUBLIC cxx_std_17)
if (MSVC)
    target_compile_options(tdisp_guard PRIVATE /W4 /permissive-)
else ()
    target_compile_options(tdisp_guard PRIVATE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    )
endif ()

if (TDISP_BUILD_TESTS)
    enable_testing()

    add_executable(test_sha256 tests/test_sha256.cpp)
    target_include_directories(test_sha256 PRIVATE tests)
    target_link_libraries(test_sha256 PRIVATE tdisp_guard)
    add_test(NAME sha256 COMMAND test_sha256)

    add_executable(test_validator tests/test_validator.cpp)
    target_include_directories(test_validator PRIVATE tests)
    target_link_libraries(test_validator PRIVATE tdisp_guard)
    add_test(NAME validator COMMAND test_validator)

    add_executable(test_monitor tests/test_monitor.cpp)
    target_include_directories(test_monitor PRIVATE tests)
    target_link_libraries(test_monitor PRIVATE tdisp_guard)
    add_test(NAME monitor COMMAND test_monitor)

    find_package(Threads REQUIRED)
    add_executable(test_concurrency tests/test_concurrency.cpp)
    target_include_directories(test_concurrency PRIVATE tests)
    target_link_libraries(test_concurrency PRIVATE tdisp_guard Threads::Threads)
    add_test(NAME concurrency COMMAND test_concurrency)
endif ()

if (TDISP_BUILD_DEMO)
    add_executable(monitor_demo demo/monitor_demo.cpp)
    target_link_libraries(monitor_demo PRIVATE tdisp_guard)
endif ()
