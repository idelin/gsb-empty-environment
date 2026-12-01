cmake_minimum_required(VERSION 3.16)
project(ps_ddc81bd505 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(zns_core STATIC
    src/types.cpp
    src/geometry.cpp
    src/crc32c.cpp
    src/block_device.cpp
    src/zone.cpp
    src/mapping_table.cpp
    src/metadata_log.cpp
    src/engine.cpp
)

target_include_directories(zns_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(zns_core PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)

enable_testing()

add_executable(zns_tests
    tests/main.cpp
    tests/test_crc.cpp
    tests/test_state.cpp
    tests/test_contention.cpp
    tests/test_eviction.cpp
    tests/test_reset.cpp
    tests/test_torn.cpp
    tests/test_random.cpp
)

target_link_libraries(zns_tests PRIVATE zns_core)

target_compile_options(zns_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)

add_test(NAME zns_unit_tests COMMAND zns_tests)

add_executable(zns_basic_example
    examples/basic.cpp
)

target_link_libraries(zns_basic_example PRIVATE zns_core)

target_compile_options(zns_basic_example PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)
