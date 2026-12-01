cmake_minimum_required(VERSION 3.16)
project(w01_6dd19b8e29 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(ech_verify STATIC
  src/ech_verify.cpp
  src/ech_clienthello.cpp
  src/ech_verify_flow.cpp
)
target_include_directories(ech_verify PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_options(ech_verify PRIVATE
  -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_executable(ech_verify_tests
  tests/test_ech.cpp
)
target_include_directories(ech_verify_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_compile_options(ech_verify_tests PRIVATE
  -Wall -Wextra -Wconversion -Werror
)
target_link_libraries(ech_verify_tests PRIVATE ech_verify)
add_test(NAME ech_verify_tests COMMAND ech_verify_tests)
