cmake_minimum_required(VERSION 3.16)
project(w29_a944467958 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(jbd2audit STATIC
  src/crc32c.cpp
  src/jbd2audit.cpp
)
target_include_directories(jbd2audit PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(jbd2audit PUBLIC cxx_std_17)

# Strict security build: zero warnings, hard failures on any narrowing or
# implicit conversion.  Wconversion implies Wsign-conversion on GCC/Clang.
target_compile_options(jbd2audit PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
  -pedantic
)

enable_testing()
add_executable(jbd2audit_tests
  tests/test_jbd2audit.cpp
  tests/journal_builder.cpp
)
target_link_libraries(jbd2audit_tests PRIVATE jbd2audit)
target_compile_options(jbd2audit_tests PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
  -pedantic
)
add_test(NAME jbd2audit_tests COMMAND jbd2audit_tests)
