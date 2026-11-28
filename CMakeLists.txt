cmake_minimum_required(VERSION 3.16)
project(w29_4fd9d3bd12 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(ebmlsafe STATIC
  src/ebml_parser.cpp
)
target_include_directories(ebmlsafe PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ebmlsafe PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Wshadow
  -Wpedantic
  -Werror
)

enable_testing()
add_executable(ebmlsafe_tests
  tests/ebml_parser_test.cpp
)
target_link_libraries(ebmlsafe_tests PRIVATE ebmlsafe)
target_compile_options(ebmlsafe_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Wshadow
  -Wpedantic
  -Werror
)
add_test(NAME ebmlsafe_tests COMMAND ebmlsafe_tests)
