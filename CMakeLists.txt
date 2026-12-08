cmake_minimum_required(VERSION 3.20)
project(tensor_reorder LANGUAGES CXX)

# Sandboxed Apple toolchain robustness: in some execution images the
# /usr/bin/ar and /usr/bin/ranlib stubs are xcode-select shims that fail (no
# xcrun / registered developer dir), while the real Command Line Tools binaries
# exist directly under /Library/Developer/CommandLineTools/usr/bin.  Prefer the
# working CLT archiver when the cached one is the broken shim.  No-op on normal
# toolchains where that path does not exist.
if(APPLE)
  set(_tr_clt_bin "/Library/Developer/CommandLineTools/usr/bin")
  if(EXISTS "${_tr_clt_bin}/ar")
    if(NOT CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$")
      set(CMAKE_AR "${_tr_clt_bin}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
  endif()
  if(EXISTS "${_tr_clt_bin}/ranlib")
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
      set(CMAKE_RANLIB "${_tr_clt_bin}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

# ---------------------------------------------------------------------------
# tensor_reorder: embeddable C++20 pure-standard-library multidimensional
# tensor permutation / memory reordering engine.
# ---------------------------------------------------------------------------

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(TENSOR_REORDER_BUILD_TESTS "Build correctness and API tests" ON)
option(TENSOR_REORDER_BUILD_BENCH "Build the 256 MB benchmark driver" ON)
option(TENSOR_REORDER_BUILD_EXAMPLES "Build usage examples" ON)
option(TENSOR_REORDER_ENABLE_PARALLEL "Enable std::thread parallel tile dispatch" ON)

# Pure standard library: no find_package calls, no third-party dependencies.
add_library(tensor_reorder STATIC
  src/plan.cpp
  src/kernels.cpp
  src/permute.cpp
  src/c_api.cpp
)
add_library(tensor_reorder::tensor_reorder ALIAS tensor_reorder)

target_include_directories(tensor_reorder PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(tensor_reorder PUBLIC cxx_std_20)

if(TENSOR_REORDER_ENABLE_PARALLEL)
  target_compile_definitions(tensor_reorder PRIVATE TENSOR_REORDER_WITH_THREADS=1)
  find_package(Threads REQUIRED)
  target_link_libraries(tensor_reorder PUBLIC Threads::Threads)
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(tensor_reorder PRIVATE
    -Wall -Wextra -Wpedantic -Wconversion
    -Wno-sign-conversion
    $<$<CONFIG:Release>:-O3>
  )
  # Hint auto-vectorization of the tight element loops; the kernels are written
  # with contiguous inner loops and no aliasing in the hot paths.
  target_compile_options(tensor_reorder PRIVATE
    $<$<CXX_COMPILER_ID:Clang>:-fno-math-errno>
  )
endif()

# Position-independent so the static archive can later feed a shared library /
# embedded runtime without extra flags.
set_target_properties(tensor_reorder PROPERTIES POSITION_INDEPENDENT_CODE ON)

enable_testing()

if(TENSOR_REORDER_BUILD_TESTS)
  add_executable(tr_test_correctness tests/test_correctness.cpp)
  target_link_libraries(tr_test_correctness PRIVATE tensor_reorder)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tr_test_correctness PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME correctness COMMAND tr_test_correctness)

  add_executable(tr_test_api tests/test_api.cpp)
  target_link_libraries(tr_test_api PRIVATE tensor_reorder)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tr_test_api PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME api_and_errors COMMAND tr_test_api)

  add_executable(tr_test_cabi tests/test_cabi.cpp)
  target_link_libraries(tr_test_cabi PRIVATE tensor_reorder)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tr_test_cabi PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME c_abi COMMAND tr_test_cabi)
endif()

if(TENSOR_REORDER_BUILD_BENCH)
  add_executable(tr_bench bench/bench_permute.cpp)
  target_link_libraries(tr_bench PRIVATE tensor_reorder)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tr_bench PRIVATE -Wall -Wextra -Wpedantic -O3)
  endif()
  add_test(NAME bench_smoke COMMAND tr_bench --smoke)
  set_tests_properties(bench_smoke PROPERTIES LABELS "bench")

  add_custom_target(bench_check
    COMMAND tr_bench --check --iters 5
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running 256 MB permutation benchmark with 15x speedup gate"
    VERBATIM
  )
  add_dependencies(bench_check tr_bench)

  add_custom_target(bench_check_all
    COMMAND tr_bench --check-all --iters 3
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    COMMENT "Running full benchmark including adversarial high-rank shuffles"
    VERBATIM
  )
  add_dependencies(bench_check_all tr_bench)
endif()

if(TENSOR_REORDER_BUILD_EXAMPLES)
  add_executable(tr_example_basic examples/basic_usage.cpp)
  target_link_libraries(tr_example_basic PRIVATE tensor_reorder)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tr_example_basic PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME example_basic COMMAND tr_example_basic)
endif()

# Install rules for embedders.
include(GNUInstallDirs)
install(TARGETS tensor_reorder
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/tensor_reorder DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
