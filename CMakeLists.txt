cmake_minimum_required(VERSION 3.16)

# Managed macOS sandbox note: /usr/bin/{clang++,ar,ranlib,git} can be
# xcode-select shims that fail when the active developer directory is absent,
# while the real Command Line Tools binaries live under
# /Library/Developer/CommandLineTools/usr/bin and the GSB run exposes a
# symlink bin dir under run-1/gsb-single-*/bin. On a fresh configure with no
# explicit compiler, prefer a working toolchain from those locations so the
# project builds out of the box in the evaluation environment.
if(APPLE AND NOT CMAKE_CXX_COMPILER)
  set(_gsb_clang_candidates "$ENV{GSB_CXX}")
  file(GLOB _gsb_run_clang "${CMAKE_CURRENT_SOURCE_DIR}/../run-1/gsb-single-*/bin/clang++")
  list(APPEND _gsb_clang_candidates ${_gsb_run_clang}
       "/Library/Developer/CommandLineTools/usr/bin/clang++")
  foreach(_gsb_candidate IN LISTS _gsb_clang_candidates)
    if(_gsb_candidate AND EXISTS "${_gsb_candidate}")
      set(CMAKE_CXX_COMPILER "${_gsb_candidate}" CACHE FILEPATH "C++ compiler" FORCE)
      break()
    endif()
  endforeach()
endif()

# Point CMake at the real archiver/indexer instead of the /usr/bin shims.
if(APPLE AND NOT CMAKE_AR)
  set(_gsb_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_gsb_clt_bin}/ar")
    set(CMAKE_AR "${_gsb_clt_bin}/ar" CACHE FILEPATH "Static archive tool" FORCE)
    set(CMAKE_RANLIB "${_gsb_clt_bin}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
  endif()
endif()

project(w09_cf3d264edc CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_BUILD_TESTS "Build GSB correctness tests" ON)
option(GSB_BUILD_BENCH "Build GSB benchmark" ON)
option(GSB_BUILD_EXAMPLES "Build GSB examples" ON)

add_library(gsb_window STATIC
  src/sliding_window_stats.cpp
)
add_library(gsb::window ALIAS gsb_window)

target_include_directories(gsb_window PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(gsb_window PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
  target_compile_options(gsb_window PRIVATE
    -Wall -Wextra -Wpedantic
  )
endif()

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_correctness.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_window)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(gsb_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME correctness COMMAND gsb_tests)
  set_tests_properties(correctness PROPERTIES TIMEOUT 300)

  add_executable(gsb_test_smoke_bench tests/test_smoke_bench.cpp)
  target_link_libraries(gsb_test_smoke_bench PRIVATE gsb_window)
  add_test(NAME bench_smoke COMMAND gsb_test_smoke_bench --quick)
  set_tests_properties(bench_smoke PROPERTIES TIMEOUT 180)
endif()

if(GSB_BUILD_BENCH)
  add_executable(gsb_bench bench/bench_main.cpp)
  target_link_libraries(gsb_bench PRIVATE gsb_window)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(gsb_bench PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_custom_target(benchmark
    COMMAND gsb_bench --full
    DEPENDS gsb_bench
    WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
    COMMENT "Running 10M-op sliding window acceptance benchmark"
  )
endif()

if(GSB_BUILD_EXAMPLES)
  add_executable(gsb_example examples/basic_usage.cpp)
  target_link_libraries(gsb_example PRIVATE gsb_window)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU|AppleClang")
    target_compile_options(gsb_example PRIVATE -Wall -Wextra -Wpedantic)
  endif()
endif()
