cmake_minimum_required(VERSION 3.16)
project(w10_91ed2b529c LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(MCAP_BUILD_TESTS "Build MCAP stream tests and fuzz checks" ON)
option(MCAP_BUILD_LIBFUZZER "Build the libFuzzer target (requires compiler-rt fuzzer)" OFF)

add_library(mcap_stream STATIC
  src/mcap_stream.cpp
)
target_include_directories(mcap_stream PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(mcap_stream PUBLIC cxx_std_20)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mcap_stream PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow
  )
endif()

add_executable(mcap_bench tools/mcap_bench.cpp)
target_link_libraries(mcap_bench PRIVATE mcap_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mcap_bench PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_executable(mcap_generate tools/mcap_generate.cpp)
target_link_libraries(mcap_generate PRIVATE mcap_stream)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(mcap_generate PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

if(MCAP_BUILD_TESTS)
  enable_testing()

  add_executable(mcap_tests tests/test_mcap_stream.cpp)
  target_link_libraries(mcap_tests PRIVATE mcap_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mcap_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME mcap_unit COMMAND mcap_tests)

  add_executable(mcap_fuzz_check tests/fuzz_check.cpp)
  target_link_libraries(mcap_fuzz_check PRIVATE mcap_stream)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(mcap_fuzz_check PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
  endif()
  add_test(NAME mcap_fuzz_check COMMAND mcap_fuzz_check 2000 123456789)

  if(APPLE)
    set_tests_properties(mcap_unit mcap_fuzz_check PROPERTIES
      ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
  endif()

  if(MCAP_BUILD_LIBFUZZER AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_executable(mcap_fuzz tests/fuzz_target.cpp)
    target_link_libraries(mcap_fuzz PRIVATE mcap_stream)
    target_compile_options(mcap_fuzz PRIVATE -fsanitize=fuzzer-no-link)
    target_link_options(mcap_fuzz PRIVATE -fsanitize=fuzzer)
  endif()
endif()

include(GNUInstallDirs)
install(TARGETS mcap_stream
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/mcap_stream
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
