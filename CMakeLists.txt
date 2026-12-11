cmake_minimum_required(VERSION 3.16)

project(sflow_decoder VERSION 1.0.0 LANGUAGES CXX)

if(APPLE AND "${CMAKE_AR}" STREQUAL "/usr/bin/ar")
  get_filename_component(_sflow_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_sflow_tool_dir "${_sflow_cxx_real}" DIRECTORY)
  if(EXISTS "${_sflow_tool_dir}/ar")
    set(CMAKE_AR "${_sflow_tool_dir}/ar" CACHE FILEPATH
        "Archiver for the active Apple toolchain" FORCE)
  endif()
  if(EXISTS "${_sflow_tool_dir}/ranlib")
    set(CMAKE_RANLIB "${_sflow_tool_dir}/ranlib" CACHE FILEPATH
        "ranlib for the active Apple toolchain" FORCE)
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sflow_decoder
  src/decoder.cpp
)
add_library(sflow::decoder ALIAS sflow_decoder)

target_include_directories(sflow_decoder
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(sflow_decoder PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(sflow_decoder PRIVATE /W4)
else()
  target_compile_options(sflow_decoder PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(sflow_decoder_tests
    tests/test_decoder.cpp
  )
  target_link_libraries(sflow_decoder_tests PRIVATE sflow::decoder)
  if(MSVC)
    target_compile_options(sflow_decoder_tests PRIVATE /W4)
  else()
    target_compile_options(sflow_decoder_tests PRIVATE
      -Wall -Wextra -Wpedantic
    )
  endif()
  add_test(NAME sflow_decoder_tests COMMAND sflow_decoder_tests)
endif()

option(SFLOW_BUILD_BENCHMARK "Build the decoder throughput benchmark" ON)
if(SFLOW_BUILD_BENCHMARK)
  add_executable(sflow_decoder_benchmark
    bench/benchmark.cpp
  )
  target_link_libraries(sflow_decoder_benchmark PRIVATE sflow::decoder)
endif()

install(TARGETS sflow_decoder
  EXPORT sflow_decoder_targets
  ARCHIVE DESTINATION lib
  LIBRARY DESTINATION lib
  RUNTIME DESTINATION bin
)
install(DIRECTORY include/sflow DESTINATION include)
install(EXPORT sflow_decoder_targets
  NAMESPACE sflow::
  DESTINATION lib/cmake/sflow_decoder
)
