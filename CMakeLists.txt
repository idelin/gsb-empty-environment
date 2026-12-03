cmake_minimum_required(VERSION 3.16)
project(w04_9e6ac961a2 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(m1553_monitor STATIC
    src/m1553_monitor.cpp
)

target_include_directories(m1553_monitor PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(m1553_monitor PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

add_executable(m1553_unit_tests
    tests/test_m1553_security.cpp
)

target_link_libraries(m1553_unit_tests PRIVATE m1553_monitor)

target_compile_options(m1553_unit_tests PRIVATE
    -Wall
    -Wextra
    -Wpedantic
)

enable_testing()
add_test(NAME m1553_unit_tests COMMAND m1553_unit_tests)
