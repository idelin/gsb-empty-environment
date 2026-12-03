cmake_minimum_required(VERSION 3.16)
project(ps_001d6d5a99 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
add_compile_options(-Wall -Wextra -Wpedantic)

add_library(erofsmini
  src/erofsmini.cpp
  src/lzcodec.cpp)
target_include_directories(erofsmini PUBLIC include)

# GCC 15 emits a false-positive -Wfree-nonheap-object on vector<unsigned char>
# reallocation at -O2/-O3 (reproduces on a minimal push_back snippet); ASan and
# UBSan builds of the full test suite are clean. Silence only that diagnostic.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15)
  target_compile_options(erofsmini PRIVATE -Wno-free-nonheap-object)
endif()

add_executable(erofsmini_tests tests/test_engine.cpp)
target_link_libraries(erofsmini_tests PRIVATE erofsmini)

add_executable(erofsmini_demo examples/demo.cpp)
target_link_libraries(erofsmini_demo PRIVATE erofsmini)

enable_testing()
add_test(NAME engine COMMAND erofsmini_tests)
