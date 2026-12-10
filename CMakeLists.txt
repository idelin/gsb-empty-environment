cmake_minimum_required(VERSION 3.16)
project(w10b2_7ca8d1d357 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The benchmark container may expose /usr/bin/ar as a developer-tool shim.
# Prefer the real toolchain binaries when they are present.
if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "" FORCE)
endif()
if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "" FORCE)
endif()

add_library(lpsens
  src/sparse_lp_sensitivity.cpp
  src/detail/sparse_lu.cpp
)
target_include_directories(lpsens
  PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_compile_features(lpsens PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(lpsens PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

add_executable(lpsens_smoke tests/smoke.cpp)
target_link_libraries(lpsens_smoke PRIVATE lpsens)

add_executable(lpsens_correctness tests/test_correctness.cpp)
target_link_libraries(lpsens_correctness PRIVATE lpsens)

add_executable(lpsens_lu_stress tests/test_lu_stress.cpp)
target_include_directories(lpsens_lu_stress PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(lpsens_lu_stress PRIVATE lpsens)

add_executable(lpsens_bench tools/bench.cpp)
target_link_libraries(lpsens_bench PRIVATE lpsens)

enable_testing()
add_test(NAME lpsens_smoke COMMAND lpsens_smoke)
add_test(NAME lpsens_correctness COMMAND lpsens_correctness)
add_test(NAME lpsens_lu_stress COMMAND lpsens_lu_stress)
