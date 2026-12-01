cmake_minimum_required(VERSION 3.16)
project(ikev2_guard LANGUAGES CXX)

# In some macOS workbench images `/usr/bin/ar` and `/usr/bin/ranlib` are
# xcode-select shims that fail without an active developer directory.
# Prefer the real Command Line Tools binaries when present; on Linux the
# normal binutils detection below is left untouched.
if(APPLE)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
  endif()
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive index tool" FORCE)
  endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The deliverable must build with the mandated strict warning set.
set(IKEV2_STRICT_FLAGS
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(ikev2_guard STATIC
    src/errors.cpp
    src/ip.cpp
    src/sha256.cpp
    src/cookie.cpp
    src/policy.cpp
    src/parser.cpp
    src/guard.cpp)

target_include_directories(ikev2_guard PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(ikev2_guard PRIVATE ${IKEV2_STRICT_FLAGS})

enable_testing()

add_executable(ikev2_guard_tests
    tests/test_ikev2_guard.cpp)
target_include_directories(ikev2_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(ikev2_guard_tests PRIVATE ${IKEV2_STRICT_FLAGS})
target_link_libraries(ikev2_guard_tests PRIVATE ikev2_guard)

add_test(NAME unit_tests COMMAND ikev2_guard_tests)

add_executable(ikev2_guard_fuzz tests/fuzz_guard.cpp)
target_include_directories(ikev2_guard_fuzz PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(ikev2_guard_fuzz PRIVATE ${IKEV2_STRICT_FLAGS})
target_link_libraries(ikev2_guard_fuzz PRIVATE ikev2_guard)

add_executable(ikev2_guard_cli examples/guard_cli.cpp)
target_include_directories(ikev2_guard_cli PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(ikev2_guard_cli PRIVATE ${IKEV2_STRICT_FLAGS})
target_link_libraries(ikev2_guard_cli PRIVATE ikev2_guard)
