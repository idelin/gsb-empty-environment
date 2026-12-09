cmake_minimum_required(VERSION 3.16)
project(miniseed_stream_decoder CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
  get_filename_component(_mseed_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_mseed_tool_dir "${_mseed_compiler_real}" DIRECTORY)
  if(EXISTS "${_mseed_tool_dir}/ar")
    if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
      set(CMAKE_AR "${_mseed_tool_dir}/ar" CACHE FILEPATH "Archive tool" FORCE)
    endif()
    if(EXISTS "${_mseed_tool_dir}/ranlib" AND
       (NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib"))
      set(CMAKE_RANLIB "${_mseed_tool_dir}/ranlib" CACHE FILEPATH "Ranlib tool" FORCE)
    endif()
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(mseed_warning_flags
  -Wall -Wextra -Wpedantic -Wshadow -Wconversion
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  set(mseed_has_warnings ON)
else()
  set(mseed_has_warnings OFF)
endif()

add_library(miniseed_core STATIC
  src/decoder.cpp
)
target_include_directories(miniseed_core PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(mseed_has_warnings)
  target_compile_options(miniseed_core PRIVATE ${mseed_warning_flags})
endif()

add_executable(mseed_dump tools/mseed_dump.cpp)
target_link_libraries(mseed_dump PRIVATE miniseed_core)
if(mseed_has_warnings)
  target_compile_options(mseed_dump PRIVATE ${mseed_warning_flags})
endif()

enable_testing()
add_executable(test_miniseed tests/test_miniseed.cpp)
target_link_libraries(test_miniseed PRIVATE miniseed_core)
if(mseed_has_warnings)
  target_compile_options(test_miniseed PRIVATE ${mseed_warning_flags})
endif()
add_test(NAME miniseed_equivalence COMMAND test_miniseed)
set_tests_properties(miniseed_equivalence PROPERTIES TIMEOUT 120)

add_executable(bench_steim tests/bench_steim.cpp)
target_link_libraries(bench_steim PRIVATE miniseed_core)
if(mseed_has_warnings)
  target_compile_options(bench_steim PRIVATE ${mseed_warning_flags} -O3)
endif()

add_executable(fuzz_miniseed tests/fuzz_decoder.cpp)
target_link_libraries(fuzz_miniseed PRIVATE miniseed_core)
if(mseed_has_warnings)
  target_compile_options(fuzz_miniseed PRIVATE ${mseed_warning_flags} -O2)
endif()
add_test(NAME miniseed_fuzz COMMAND fuzz_miniseed --iterations 2000)
set_tests_properties(miniseed_fuzz PROPERTIES TIMEOUT 120)

add_executable(mseed_make_sample tests/make_sample.cpp)
target_include_directories(mseed_make_sample PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
if(mseed_has_warnings)
  target_compile_options(mseed_make_sample PRIVATE ${mseed_warning_flags})
endif()
