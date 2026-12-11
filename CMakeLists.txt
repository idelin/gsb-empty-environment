cmake_minimum_required(VERSION 3.20)
project(w12_4138f33553 LANGUAGES CXX C)

# On some provisioned macOS environments /usr/bin/ar is an xcode-select shim
# that fails without an active Xcode selection, while the real archiver ships
# inside the Command Line Tools. Prefer the real binary in that case.
if(APPLE)
  if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
      set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archiver" FORCE)
    endif()
  endif()
  if(NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Static ranlib" FORCE)
    endif()
  endif()
endif()

# ---------------------------------------------------------------------------
# amf3-stream: pure standard-library C++20 streaming AMF3 decoder
# Zero external dependencies.
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(AMF3_BUILD_TESTS "Build the amf3 test suite" ON)
option(AMF3_BUILD_TOOLS "Build the amf3dump command line tool" ON)
option(AMF3_BUILD_BENCH "Build the throughput/memory benchmark" ON)

# The parser is a header-only C++20 library. The static target exists so that
# downstream projects can link a real archive (and so the C ABI TU is built).
add_library(amf3 STATIC
  src/amf3_lib.cpp
  src/c_api.cpp
)
add_library(amf3::amf3 ALIAS amf3)
target_include_directories(amf3 PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(amf3 PUBLIC cxx_std_20)
set_target_properties(amf3 PROPERTIES
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON
)

# Shared library exposing the stable C ABI (useful for ctypes/cgo/FFI harnesses).
add_library(amf3_shared SHARED src/c_api.cpp)
add_library(amf3::amf3_shared ALIAS amf3_shared)
target_include_directories(amf3_shared PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(amf3_shared PUBLIC cxx_std_20)
set_target_properties(amf3_shared PROPERTIES
  OUTPUT_NAME amf3
  POSITION_INDEPENDENT_CODE ON
)

# Strict, portable warning set for our own translation units.
foreach(target amf3 amf3_shared)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endforeach()

enable_testing()

if(AMF3_BUILD_TOOLS)
  add_executable(amf3dump tools/amf3dump.cpp)
  target_link_libraries(amf3dump PRIVATE amf3)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(amf3dump PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

if(AMF3_BUILD_BENCH)
  add_executable(amf3_bench bench/bench_throughput.cpp)
  target_link_libraries(amf3_bench PRIVATE amf3)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(amf3_bench PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()

if(AMF3_BUILD_TESTS)
  add_executable(amf3_tests
    tests/test_core.cpp
    tests/test_chunk_recovery.cpp
  )
  target_link_libraries(amf3_tests PRIVATE amf3)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(amf3_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME amf3_core COMMAND amf3_tests)

  # Pure-C consumer of the stable C ABI backed by the shared library.
  add_executable(amf3_c_abi_test tests/c_abi_smoke.c)
  target_link_libraries(amf3_c_abi_test PRIVATE amf3_shared)
  if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(amf3_c_abi_test PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME amf3_c_abi COMMAND amf3_c_abi_test)

  # End-to-end CLI checks driven by CTest.
  if(AMF3_BUILD_TOOLS)
    add_test(NAME amf3_cli_smoke
      COMMAND amf3dump --selftest-vectors)
    set_tests_properties(amf3_cli_smoke PROPERTIES
      WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endif()

  # Spec gate: >=320 MB/s single-core and <=16 MiB peak RSS on the streaming
  # pattern workload. The benchmark exits non-zero if either gate is missed.
  if(AMF3_BUILD_BENCH)
    add_test(NAME amf3_throughput_gate
      COMMAND amf3_bench 67108864 65536)
    set_tests_properties(amf3_throughput_gate PROPERTIES TIMEOUT 120)
  endif()
endif()

# Install rules for downstream consumers.
include(GNUInstallDirs)
install(TARGETS amf3 amf3_shared
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/amf3 DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
