cmake_minimum_required(VERSION 3.16)
project(w30_2794d58a31 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Zero third-party dependencies; every target compiles warning-free.
add_library(cca_verify STATIC
  src/gpt.cpp
  src/rtt.cpp
  src/snapshot_verifier.cpp
  src/rmi_replay.cpp
)
target_include_directories(cca_verify PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(cca_verify PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()

add_executable(cca_verify_tests
  tests/test_main.cpp
  tests/test_support.cpp
  tests/snapshot_tests.cpp
  tests/replay_tests.cpp
)
target_include_directories(cca_verify_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(cca_verify_tests PRIVATE cca_verify)
target_compile_options(cca_verify_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_test(NAME cca_verify_tests COMMAND cca_verify_tests)
