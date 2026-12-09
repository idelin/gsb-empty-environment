cmake_minimum_required(VERSION 3.16)
project(w09_569348128b CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Zero-dependency header-only Ion 1.0 streaming decoder.
add_library(ion_stream INTERFACE)
target_include_directories(ion_stream INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ion_stream INTERFACE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(ION_WARN_FLAGS -Wall -Wextra -Wshadow -Wno-unused-parameter)
endif()

option(ION_BUILD_TESTS "Build ion_tests and CTest checks" ON)
option(ION_BUILD_TOOLS "Build ion_dump / ion_bench / ion_noalloc" ON)

if(ION_BUILD_TESTS)
  enable_testing()
  add_executable(ion_tests tests/test_main.cpp)
  target_link_libraries(ion_tests PRIVATE ion_stream)
  target_compile_options(ion_tests PRIVATE ${ION_WARN_FLAGS})
  add_test(NAME ion_tests COMMAND ion_tests)

  # Sanitizer build convenience: cmake -DION_SANITIZE=ON
  option(ION_SANITIZE "Build tests with ASan+UBSan" OFF)
  if(ION_SANITIZE)
    target_compile_options(ion_tests PRIVATE
        -fsanitize=address,undefined -fno-omit-frame-pointer -g -O1)
    target_link_options(ion_tests PRIVATE
        -fsanitize=address,undefined)
  endif()
endif()

if(ION_BUILD_TOOLS)
  add_executable(ion_dump tools/ion_dump.cpp)
  target_link_libraries(ion_dump PRIVATE ion_stream)
  target_compile_options(ion_dump PRIVATE ${ION_WARN_FLAGS})

  add_executable(ion_bench tools/ion_bench.cpp)
  target_link_libraries(ion_bench PRIVATE ion_stream)
  target_include_directories(ion_bench PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_options(ion_bench PRIVATE ${ION_WARN_FLAGS} -O3)

  add_executable(ion_noalloc tools/ion_noalloc.cpp)
  target_link_libraries(ion_noalloc PRIVATE ion_stream)
  target_include_directories(ion_noalloc PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
  target_compile_options(ion_noalloc PRIVATE ${ION_WARN_FLAGS} -O2)
  if(ION_BUILD_TESTS)
    add_test(NAME ion_noalloc COMMAND ion_noalloc)
  endif()
endif()
