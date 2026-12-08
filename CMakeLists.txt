cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH
      "Archive tool" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH
      "Archive index tool" FORCE)
endif()

project(w09_38bb65eea8 CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gguf_stream
  include/gguf_stream/parser.hpp
  src/parser.cpp
)
target_include_directories(gguf_stream PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(gguf_stream PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gguf_stream PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()

add_executable(gguf_tests tests/test_parser.cpp)
target_link_libraries(gguf_tests PRIVATE gguf_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gguf_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()
enable_testing()
add_test(NAME parser_conformance COMMAND gguf_tests)

add_executable(gguf_fuzz tests/fuzz_cross_boundary.cpp)
target_link_libraries(gguf_fuzz PRIVATE gguf_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gguf_fuzz PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()
add_test(NAME cross_boundary_fuzz COMMAND gguf_fuzz)

add_executable(gguf_inspect tools/inspect.cpp)
target_link_libraries(gguf_inspect PRIVATE gguf_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gguf_inspect PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()

add_executable(gguf_stress tools/stress.cpp)
target_link_libraries(gguf_stress PRIVATE gguf_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(gguf_stress PRIVATE -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion)
endif()
add_test(NAME streaming_stress COMMAND gguf_stress 16777216 65536 32)
