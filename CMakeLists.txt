cmake_minimum_required(VERSION 3.16)
project(warc_stream_decoder LANGUAGES CXX)

# On some macOS command-line setups the compiler wrapper resolves into
# CommandLineTools while /usr/bin/ar still points at a non-functional
# xcode-select shim. Prefer the archiver shipped next to the resolved
# compiler; this is the standard Xcode/CommandLineTools layout and is a
# no-op when the normal toolchain archiver is already correct.
if(CMAKE_CXX_COMPILER)
  get_filename_component(_warc_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_warc_tool_bin "${_warc_compiler_real}" DIRECTORY)
  if(EXISTS "${_warc_tool_bin}/ar")
    set(CMAKE_AR "${_warc_tool_bin}/ar" CACHE FILEPATH "Static archive tool" FORCE)
    if(EXISTS "${_warc_tool_bin}/ranlib")
      set(CMAKE_RANLIB "${_warc_tool_bin}/ranlib" CACHE FILEPATH
          "Static archive index tool" FORCE)
    endif()
    set(CMAKE_CXX_ARCHIVE_CREATE "\"${_warc_tool_bin}/ar\" qc <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_APPEND "\"${_warc_tool_bin}/ar\" q <TARGET> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH "\"${_warc_tool_bin}/ranlib\" <TARGET>")
  endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(WARC_BUILD_TESTS "Build WARC decoder tests" ON)
option(WARC_BUILD_CLI "Build WARC validation command-line tool" ON)
option(WARC_BUILD_BENCHMARKS "Build WARC throughput benchmark" ON)

add_library(warc_stream
  src/warc_parser.cpp
  src/digest.cpp
  src/warc_file.cpp
)
add_library(warc::stream ALIAS warc_stream)

target_include_directories(warc_stream PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_options(warc_stream PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
)

if(WARC_BUILD_CLI)
  add_executable(warc-validate src/warc_cli.cpp)
  target_link_libraries(warc-validate PRIVATE warc_stream)
  target_compile_options(warc-validate PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  )
endif()

if(WARC_BUILD_BENCHMARKS)
  add_executable(warc-benchmark benchmarks/warc_benchmark.cpp)
  target_link_libraries(warc-benchmark PRIVATE warc_stream)
  target_include_directories(warc-benchmark PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_compile_options(warc-benchmark PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  )
endif()

if(WARC_BUILD_TESTS)
  enable_testing()
  add_executable(warc_tests tests/test_warc.cpp)
  target_link_libraries(warc_tests PRIVATE warc_stream)
  target_include_directories(warc_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_compile_options(warc_tests PRIVATE
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
    $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
  )
  add_test(NAME warc_unit_tests COMMAND warc_tests)
endif()
