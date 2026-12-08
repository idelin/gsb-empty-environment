cmake_minimum_required(VERSION 3.20)
project(microdag
  VERSION 1.0.0
  LANGUAGES CXX
)

# Some minimal command-line environments expose /usr/bin/ar as an xcode-select
# shim even when the real CLT tools are available next to the compiler.
if(APPLE)
  get_filename_component(_microdag_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_microdag_tool_dir "${_microdag_compiler_real}" DIRECTORY)
  if((NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar") AND
     EXISTS "${_microdag_tool_dir}/ar")
    set(CMAKE_AR "${_microdag_tool_dir}/ar" CACHE FILEPATH "Static library archiver" FORCE)
  endif()
  if((NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib") AND
     EXISTS "${_microdag_tool_dir}/ranlib")
    set(CMAKE_RANLIB "${_microdag_tool_dir}/ranlib" CACHE FILEPATH "Static library indexer" FORCE)
  endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(MICRODAG_BUILD_TESTS "Build microdag correctness tests" ON)
option(MICRODAG_BUILD_BENCHMARKS "Build microdag benchmarks" ON)
option(MICRODAG_SANITIZE_ADDRESS "Enable AddressSanitizer" OFF)
option(MICRODAG_SANITIZE_THREAD "Enable ThreadSanitizer" OFF)
option(MICRODAG_WERROR "Treat warnings as errors" OFF)

find_package(Threads REQUIRED)

add_library(microdag_core STATIC
  src/scheduler.cpp
)
set_target_properties(microdag_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

target_include_directories(microdag_core
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(microdag_core PUBLIC cxx_std_20)
target_link_libraries(microdag_core PUBLIC Threads::Threads)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microdag_core PRIVATE
    -Wall
    -Wextra
    -Wpedantic
    -Wshadow
    -Wconversion
    -Wsign-conversion
  )
  if(MICRODAG_WERROR)
    target_compile_options(microdag_core PRIVATE -Werror)
  endif()
endif()

if(MICRODAG_SANITIZE_ADDRESS)
  target_compile_options(microdag_core PUBLIC -fsanitize=address -fno-omit-frame-pointer)
  target_link_options(microdag_core PUBLIC -fsanitize=address -fno-omit-frame-pointer)
endif()

if(MICRODAG_SANITIZE_THREAD)
  if(MICRODAG_SANITIZE_ADDRESS)
    message(FATAL_ERROR "AddressSanitizer and ThreadSanitizer cannot be enabled together")
  endif()
  target_compile_options(microdag_core PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
  target_link_options(microdag_core PUBLIC -fsanitize=thread -fno-omit-frame-pointer)
endif()

add_library(microdag::microdag ALIAS microdag_core)

include(GNUInstallDirs)
install(TARGETS microdag_core
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/microdag
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
  FILES_MATCHING PATTERN "*.hpp"
)

if(MICRODAG_BUILD_TESTS)
  enable_testing()
  add_executable(microdag_tests tests/test_scheduler.cpp)
  target_link_libraries(microdag_tests PRIVATE microdag::microdag)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microdag_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME microdag_correctness COMMAND microdag_tests)

  add_executable(microdag_stress tests/test_stress.cpp)
  target_link_libraries(microdag_stress PRIVATE microdag::microdag)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microdag_stress PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME microdag_stress COMMAND microdag_stress)
endif()

if(MICRODAG_BUILD_BENCHMARKS)
  add_executable(microdag_bench bench/microdag_bench.cpp)
  target_link_libraries(microdag_bench PRIVATE microdag::microdag)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microdag_bench PRIVATE -Wall -Wextra -Wpedantic -O3)
  else()
    target_compile_options(microdag_bench PRIVATE /O2)
  endif()

  add_executable(microdag_central_bench bench/central_bench.cpp)
  target_link_libraries(microdag_central_bench PRIVATE microdag::microdag)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(microdag_central_bench PRIVATE -Wall -Wextra -Wpedantic -O3)
  endif()
endif()

add_executable(microdag_example examples/quickstart.cpp)
target_link_libraries(microdag_example PRIVATE microdag::microdag)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(microdag_example PRIVATE -Wall -Wextra -Wpedantic)
endif()
