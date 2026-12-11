cmake_minimum_required(VERSION 3.16)
project(planar_core LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(planar_core STATIC src/planarity.cpp)
target_include_directories(planar_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(planar_core PUBLIC
  $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-O3;-DNDEBUG>)

add_executable(planarity_cli tools/planarity_cli.cpp)
target_link_libraries(planarity_cli PRIVATE planar_core)

include(CTest)
if(BUILD_TESTING)
  add_executable(planarity_selftest tests/planarity_selftest.cpp)
  target_link_libraries(planarity_selftest PRIVATE planar_core)
  add_test(NAME planarity_selftest COMMAND planarity_selftest)
endif()
