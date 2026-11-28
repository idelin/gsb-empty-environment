cmake_minimum_required(VERSION 3.16)
project(w29_865cf8fa42 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Zero-warning build on GCC/Clang.
add_library(hvgate STATIC
  src/common.cpp
  src/vmcs.cpp
  src/ept.cpp
  src/bitmaps.cpp
  src/gate.cpp
)
target_include_directories(hvgate PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(hvgate PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_executable(hvgate_tests tests/test_hvgate.cpp)
target_link_libraries(hvgate_tests PRIVATE hvgate)
target_compile_options(hvgate_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror
)
add_test(NAME hvgate_tests COMMAND hvgate_tests)
