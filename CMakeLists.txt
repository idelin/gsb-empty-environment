cmake_minimum_required(VERSION 3.16)
project(w09_4f7ced2bff CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gsb_socp
  src/socp.cpp
)
target_include_directories(gsb_socp PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gsb_socp PRIVATE
  -Wall -Wextra -Wpedantic -Wno-sign-compare
)
if(APPLE)
  target_link_libraries(gsb_socp PUBLIC "-framework Accelerate")
endif()

add_executable(gsb_socp_tests tests/test_socp.cpp)
target_link_libraries(gsb_socp_tests PRIVATE gsb_socp)
target_compile_options(gsb_socp_tests PRIVATE -Wall -Wextra -Wpedantic -Wno-sign-compare)

add_executable(gsb_socp_bench bench/bench_socp.cpp)
target_link_libraries(gsb_socp_bench PRIVATE gsb_socp)
target_compile_options(gsb_socp_bench PRIVATE -O3 -Wall -Wextra -Wpedantic -Wno-sign-compare)

enable_testing()
add_test(NAME gsb_socp_unit COMMAND gsb_socp_tests)
