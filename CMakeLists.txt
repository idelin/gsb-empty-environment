cmake_minimum_required(VERSION 3.16)
project(ept_memory CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Header-only, zero-external-dependency library.
add_library(ept INTERFACE)
target_include_directories(ept INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ept INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(ept INTERFACE
    -Wall -Wextra -Wconversion -Werror)
endif()

enable_testing()

add_executable(ept_tests tests/ept_tests.cpp)
target_link_libraries(ept_tests PRIVATE ept)

add_test(NAME ept_tests COMMAND ept_tests)
