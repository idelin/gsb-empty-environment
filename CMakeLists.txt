cmake_minimum_required(VERSION 3.16)
project(bpsec_engine LANGUAGES CXX)

enable_testing()

# On the sandboxed macOS build host the /usr/bin/ar and /usr/bin/ranlib
# stubs require an interactive Xcode selection, while the real Command Line
# Tools binaries under /Library/Developer/CommandLineTools/usr/bin work.
# Prefer those when available so a plain configure/build stays self-contained.
if(APPLE)
  set(_bpsec_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  find_program(BPSEC_REAL_AR NAMES ar PATHS "${_bpsec_clt_bin}" NO_DEFAULT_PATH)
  find_program(BPSEC_REAL_RANLIB NAMES ranlib PATHS "${_bpsec_clt_bin}" NO_DEFAULT_PATH)
  if(BPSEC_REAL_AR)
    set(CMAKE_AR "${BPSEC_REAL_AR}" CACHE FILEPATH "Static library archiver" FORCE)
  endif()
  if(BPSEC_REAL_RANLIB)
    set(CMAKE_RANLIB "${BPSEC_REAL_RANLIB}" CACHE FILEPATH "Static library ranlib" FORCE)
  endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(bpsec STATIC
  src/bytes.cpp
  src/cbor.cpp
  src/sha256.cpp
  src/aes_gcm.cpp
  src/eid.cpp
  src/bundle.cpp
  src/asb.cpp
  src/policy.cpp
  src/engine.cpp
)

target_include_directories(bpsec PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(bpsec PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

option(BPSEC_BUILD_TESTS "Build the BPSec unit test suite" ON)
option(BPSEC_BUILD_DEMO "Build the end-to-end attack-matrix demo" ON)

if(BPSEC_BUILD_TESTS)
  add_executable(bpsec_tests
    tests/test_main.cpp
    tests/test_cbor.cpp
    tests/test_crypto.cpp
    tests/test_eid_bundle.cpp
    tests/test_engine.cpp
  )
  target_link_libraries(bpsec_tests PRIVATE bpsec)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bpsec_tests PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
  endif()

  add_test(NAME bpsec_unit_tests COMMAND bpsec_tests)
endif()

if(BPSEC_BUILD_DEMO)
  add_executable(bpsec_demo examples/demo.cpp)
  target_link_libraries(bpsec_demo PRIVATE bpsec)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(bpsec_demo PRIVATE -Wall -Wextra -Wpedantic -Wno-unused-parameter)
  endif()
  add_test(NAME bpsec_demo COMMAND bpsec_demo)
endif()
