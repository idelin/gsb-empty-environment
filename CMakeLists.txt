cmake_minimum_required(VERSION 3.16)

project(batch_lu VERSION 1.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(batch_lu src/batch_lu.cpp)
add_library(batch_lu::batch_lu ALIAS batch_lu)
target_include_directories(batch_lu PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_features(batch_lu PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(batch_lu PRIVATE /W4 /permissive-)
else()
  target_compile_options(batch_lu PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

include(CTest)

if(BUILD_TESTING)
  add_executable(batch_lu_tests tests/test_batch_lu.cpp)
  target_link_libraries(batch_lu_tests PRIVATE batch_lu::batch_lu)
  add_test(NAME batch_lu_tests COMMAND batch_lu_tests)

  add_executable(batch_lu_benchmark benchmarks/bench_batch_lu.cpp)
  target_link_libraries(batch_lu_benchmark PRIVATE batch_lu::batch_lu)
  add_test(NAME batch_lu_benchmark COMMAND batch_lu_benchmark)
  set_tests_properties(batch_lu_benchmark PROPERTIES LABELS "benchmark")
endif()

install(TARGETS batch_lu EXPORT batch_luTargets)
install(DIRECTORY include/ DESTINATION include)
install(EXPORT batch_luTargets
  NAMESPACE batch_lu::
  DESTINATION lib/cmake/batch_lu
)
