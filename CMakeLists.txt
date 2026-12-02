cmake_minimum_required(VERSION 3.16)
project(ps_41002509d3 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(CUCKOO_FILTER_ENABLE_ASAN "Build tests with Address/UB sanitizers" OFF)

# Header-only, zero-dependency embeddable core library.
add_library(cuckoo_filter INTERFACE)
target_include_directories(cuckoo_filter INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(cuckoo_filter INTERFACE cxx_std_17)

enable_testing()

add_executable(cuckoo_filter_tests
  tests/test_cuckoo_filter.cpp)
target_link_libraries(cuckoo_filter_tests PRIVATE cuckoo_filter)
target_compile_options(cuckoo_filter_tests PRIVATE
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)

if(CUCKOO_FILTER_ENABLE_ASAN)
  target_compile_options(cuckoo_filter_tests PRIVATE
    -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(cuckoo_filter_tests PRIVATE
    -fsanitize=address,undefined)
endif()

add_test(NAME cuckoo_filter_tests COMMAND cuckoo_filter_tests)
