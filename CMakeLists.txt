cmake_minimum_required(VERSION 3.16)
project(gsb_graph_analysis LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSB_NATIVE "Optimize code for the build machine (-march=native)" ON)
option(GSB_BUILD_TESTS "Build unit tests" ON)
option(GSB_BUILD_BENCH "Build scale benchmark" ON)

add_library(gsb_core STATIC
  src/gsb/graph.cpp
  src/gsb/engine.cpp
  src/gsb/io.cpp
  src/gsb/c_api.cpp
)
target_include_directories(gsb_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_core PRIVATE
  $<$<CXX_COMPILER_ID:Clang,GNU>:-O3>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
  $<$<CXX_COMPILER_ID:Clang,GNU>:-Wno-unused-parameter>
)

if(GSB_NATIVE)
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-march=native" GSB_HAS_MARCH_NATIVE)
  if(GSB_HAS_MARCH_NATIVE)
    target_compile_options(gsb_core PUBLIC -march=native)
  endif()
endif()

add_executable(gsb_cli app/main.cpp)
target_link_libraries(gsb_cli PRIVATE gsb_core)

if(GSB_BUILD_TESTS)
  enable_testing()
  add_executable(gsb_tests tests/test_core.cpp)
  target_link_libraries(gsb_tests PRIVATE gsb_core)
  target_compile_options(gsb_tests PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-O2>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wextra>
  )
  add_test(NAME gsb_core_tests COMMAND gsb_tests)
  add_test(NAME gsb_cli_smoke
    COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cli_smoke.sh
            $<TARGET_FILE:gsb_cli>
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/data)
endif()

if(GSB_BUILD_BENCH)
  add_executable(gsb_bench tools/bench.cpp)
  target_link_libraries(gsb_bench PRIVATE gsb_core)
  target_compile_options(gsb_bench PRIVATE
    $<$<CXX_COMPILER_ID:Clang,GNU>:-O3>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wall>
    $<$<CXX_COMPILER_ID:Clang,GNU>:-Wno-unused-parameter>
  )
endif()
