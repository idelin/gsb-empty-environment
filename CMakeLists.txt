cmake_minimum_required(VERSION 3.16)
project(w29_cfd58b8250 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(rar5_guard STATIC
  src/rar5_guard.cpp
  src/crc32.cpp
)
target_include_directories(rar5_guard PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(rar5_guard PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

add_executable(rar5_guard_tests
  tests/test_rar5_guard.cpp
  tests/test_helpers.cpp
)
target_link_libraries(rar5_guard_tests PRIVATE rar5_guard)
target_include_directories(rar5_guard_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_options(rar5_guard_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_test(NAME rar5_guard_tests COMMAND rar5_guard_tests)
