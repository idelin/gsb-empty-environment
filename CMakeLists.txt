cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH
      "Archiver used by bitcode_guard")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH
      "Ranlib used by bitcode_guard")
  endif()
endif()

project(w05_805c697211 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(bitcode_guard
  src/bitcode_guard.cpp
)
target_include_directories(bitcode_guard PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(bitcode_guard PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(bitcode_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(bitcode_guard_tests
  tests/test_bitcode_guard.cpp
)
target_link_libraries(bitcode_guard_tests PRIVATE bitcode_guard)
target_compile_features(bitcode_guard_tests PRIVATE cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(bitcode_guard_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()
target_compile_definitions(bitcode_guard_tests PRIVATE
  BITCODE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
)

add_executable(bitcode_guard_check
  examples/check_bitcode.cpp
)
target_link_libraries(bitcode_guard_check PRIVATE bitcode_guard)
target_compile_features(bitcode_guard_check PRIVATE cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(bitcode_guard_check PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME bitcode_guard_unit_tests COMMAND bitcode_guard_tests)
