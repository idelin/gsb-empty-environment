cmake_minimum_required(VERSION 3.16)

# Some macOS build images ship the Command Line Tools at the standard path
# without an active xcode-select developer directory; the /usr/bin/ar and
# /usr/bin/ranlib shims then fail with "No developer tools were found".
# Prefer the real CLT archiver when it is available.
if(APPLE AND NOT CMAKE_AR)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Static library ranlib")
  endif()
endif()

# Similar fallback for the compiler when no CC/CXX environment or cache
# value selects a working toolchain.
if(APPLE AND NOT CMAKE_CXX_COMPILER AND NOT DEFINED ENV{CXX})
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++")
    set(CMAKE_CXX_COMPILER "/Library/Developer/CommandLineTools/usr/bin/clang++"
        CACHE FILEPATH "C++ compiler")
  endif()
endif()

project(w03_c4c66d98b9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

option(S3BS_BUILD_TESTS "Build S3BootScriptGuard unit tests" ON)
option(S3BS_BUILD_EXAMPLES "Build S3BootScriptGuard examples" ON)

add_library(s3boot_guard STATIC
  src/Sha256.cpp
  src/Decoder.cpp
  src/Verifier.cpp
  src/Replay.cpp
)

target_include_directories(s3boot_guard PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(s3boot_guard PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

set_target_properties(s3boot_guard PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
)

if(S3BS_BUILD_TESTS)
  enable_testing()

  add_executable(s3bs_tests
    tests/test_main.cpp
    tests/test_sha256.cpp
    tests/test_wire_format.cpp
    tests/test_policy.cpp
    tests/test_replay.cpp
    tests/test_fuzz.cpp
  )
  target_link_libraries(s3bs_tests PRIVATE s3boot_guard)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(s3bs_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME s3bs_tests COMMAND s3bs_tests)

  # Convenience target: build and run the full test suite.
  add_custom_target(check_s3bs
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    DEPENDS s3bs_tests
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    VERBATIM
  )
endif()

if(S3BS_BUILD_EXAMPLES)
  add_executable(s3bs_example examples/basic_usage.cpp)
  target_link_libraries(s3bs_example PRIVATE s3boot_guard)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(s3bs_example PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME s3bs_example_smoke COMMAND s3bs_example)
endif()

include(GNUInstallDirs)
install(TARGETS s3boot_guard
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/s3boot_guard
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
