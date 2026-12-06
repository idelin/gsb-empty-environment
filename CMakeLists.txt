cmake_minimum_required(VERSION 3.16)
project(w07_f4e1df8868 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Header-only arbitration library: downstream kernel code only needs the
# include/ directory and a C++17 compiler.
add_library(b6700_arbiter INTERFACE)
target_include_directories(b6700_arbiter INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(b6700_arbiter INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
  target_compile_options(b6700_arbiter INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()

add_executable(b6700_tests tests/test_arbiter.cpp)
target_link_libraries(b6700_tests PRIVATE b6700_arbiter)
add_test(NAME b6700_arbiter_tests COMMAND b6700_tests)

add_executable(b6700_demo examples/demo.cpp)
target_link_libraries(b6700_demo PRIVATE b6700_arbiter)
add_test(NAME b6700_demo_smoke COMMAND b6700_demo)
