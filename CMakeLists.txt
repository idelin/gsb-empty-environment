cmake_minimum_required(VERSION 3.16)
project(ps_97271b3f6f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gist INTERFACE)
target_include_directories(gist INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(gist INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
  )
endif()

enable_testing()

add_executable(gist_differential_tests tests/differential_test.cpp)
target_link_libraries(gist_differential_tests PRIVATE gist)

add_test(NAME gist_differential COMMAND gist_differential_tests)
