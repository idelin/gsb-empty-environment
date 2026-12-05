cmake_minimum_required(VERSION 3.16)

# This sandbox ships the Command Line Tools under /Library/Developer but the
# xcode-select shims in /usr/bin are inactive (no active developer directory),
# so the default `ar`/`ranlib` invocations fail. Prepend the real CLT binaries
# to PATH before compiler/tool discovery. On ordinary developer machines the
# directory is either absent or already provides the same tools, so this is a
# no-op there.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(ENV{PATH} "/Library/Developer/CommandLineTools/usr/bin:$ENV{PATH}")
endif()

project(w06_da93226d66 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(gnap STATIC
  src/sha256.cpp
  src/json.cpp
  src/types.cpp
  src/interaction.cpp
  src/gnap_server.cpp
  src/codec.cpp
)
target_include_directories(gnap PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gnap PRIVATE -Wall -Wextra -Wpedantic)
endif()

option(GNAP_BUILD_TESTS "Build the gnap unit test suite and demo" ON)

if(GNAP_BUILD_TESTS)
  enable_testing()

  add_executable(gnap_tests
    tests/test_main.cpp
    tests/mini_test.cpp
    tests/test_crypto.cpp
    tests/test_interaction_hash.cpp
    tests/test_continue_rotation.cpp
    tests/test_token_lifecycle.cpp
    tests/test_state_machine.cpp
    tests/test_json_codec.cpp
    tests/test_end_to_end.cpp
  )
  target_include_directories(gnap_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  )
  target_link_libraries(gnap_tests PRIVATE gnap)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gnap_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gnap_unit_tests COMMAND gnap_tests)

  add_executable(gnap_demo examples/demo.cpp)
  target_link_libraries(gnap_demo PRIVATE gnap)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gnap_demo PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME gnap_demo COMMAND gnap_demo)
endif()
