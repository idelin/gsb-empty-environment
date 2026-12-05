cmake_minimum_required(VERSION 3.16)
project(w06_e6fa04b135 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

add_library(l2tp_security INTERFACE)
target_include_directories(l2tp_security INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

add_executable(l2tp_security_tests tests/test_l2tp_security.cpp)
target_link_libraries(l2tp_security_tests PRIVATE l2tp_security)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(l2tp_security_tests PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Werror
    )
endif()

enable_testing()
add_test(NAME l2tp_security_tests
         COMMAND l2tp_security_tests)
