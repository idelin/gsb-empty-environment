cmake_minimum_required(VERSION 3.16)
project(w10b4_4246b1318a CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The agent sandbox may expose an xcode-select `ar` shim that cannot run in a
# headless session; prefer the real Command Line Tools archiver when present.
if(APPLE AND NOT CMAKE_AR)
  find_program(BOXQP_REAL_AR ar
    PATHS /Library/Developer/CommandLineTools/usr/bin
    NO_DEFAULT_PATH)
  if(BOXQP_REAL_AR)
    set(CMAKE_AR "${BOXQP_REAL_AR}" CACHE FILEPATH "Archiver" FORCE)
  endif()
endif()

option(BOXQP_BUILD_CLI   "Build boxqp command line tool" ON)
option(BOXQP_BUILD_TESTS "Build boxqp unit tests" ON)
option(BOXQP_BUILD_BENCH  "Build boxqp full-scale benchmark" ON)
option(BOXQP_BUILD_STATIC "Also build libboxqp.a (requires a working ar)" OFF)
option(BOXQP_USE_ACCELERATE "Use Apple Accelerate sparse solver (Apple only)" ON)

set(BOXQP_CORE_SOURCES src/box_qp.cpp)

# Primary target is an OBJECT library: consumers link the compiled objects
# directly, which keeps the build working even when archive tooling is limited.
add_library(boxqp OBJECT ${BOXQP_CORE_SOURCES})
target_include_directories(boxqp PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_options(boxqp PRIVATE
  -O3
  -Wall -Wextra -Wno-unused-parameter
  -Wno-sign-compare
  -fno-math-errno)
set_target_properties(boxqp PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(APPLE AND BOXQP_USE_ACCELERATE)
  find_library(ACCELERATE_FRAMEWORK Accelerate REQUIRED)
  target_compile_definitions(boxqp PRIVATE BOXQP_HAVE_ACCELERATE=1)
  target_link_libraries(boxqp PUBLIC "${ACCELERATE_FRAMEWORK}")
endif()

if(BOXQP_BUILD_STATIC)
  add_library(boxqp_static STATIC $<TARGET_OBJECTS:boxqp>)
  target_include_directories(boxqp_static PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
  if(APPLE AND BOXQP_USE_ACCELERATE)
    target_compile_definitions(boxqp_static PUBLIC BOXQP_HAVE_ACCELERATE=1)
    target_link_libraries(boxqp_static PUBLIC "${ACCELERATE_FRAMEWORK}")
  endif()
  set_target_properties(boxqp_static PROPERTIES OUTPUT_NAME boxqp)
endif()

# Shared library exposing the C ABI (boxqp_create/solve/destroy/...).
add_library(boxqp_shared SHARED ${BOXQP_CORE_SOURCES})
target_include_directories(boxqp_shared PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_options(boxqp_shared PRIVATE
  -O3 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -fno-math-errno)
if(APPLE AND BOXQP_USE_ACCELERATE)
  target_compile_definitions(boxqp_shared PRIVATE BOXQP_HAVE_ACCELERATE=1)
  target_link_libraries(boxqp_shared PUBLIC "${ACCELERATE_FRAMEWORK}")
endif()
set_target_properties(boxqp_shared PROPERTIES
  OUTPUT_NAME boxqp
  POSITION_INDEPENDENT_CODE ON
  CXX_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON)

if(BOXQP_BUILD_CLI)
  add_executable(boxqp-cli tools/boxqp_cli.cpp)
  target_link_libraries(boxqp-cli PRIVATE boxqp)
  target_compile_options(boxqp-cli PRIVATE -O3 -Wall -Wextra
    -Wno-unused-parameter -Wno-sign-compare)
endif()

if(BOXQP_BUILD_BENCH)
  add_executable(boxqp_bench tools/boxqp_bench.cpp)
  target_link_libraries(boxqp_bench PRIVATE boxqp)
  target_compile_options(boxqp_bench PRIVATE -O3 -Wall -Wextra
    -Wno-unused-parameter -Wno-sign-compare)
endif()

if(BOXQP_BUILD_TESTS)
  enable_testing()
  add_executable(boxqp_tests tests/test_boxqp.cpp)
  target_link_libraries(boxqp_tests PRIVATE boxqp)
  target_compile_options(boxqp_tests PRIVATE -O2 -Wall -Wextra
    -Wno-unused-parameter -Wno-sign-compare)
  add_test(NAME boxqp_unit COMMAND boxqp_tests)
endif()

include(GNUInstallDirs)
if(BOXQP_BUILD_STATIC)
  install(TARGETS boxqp_static
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
endif()
install(DIRECTORY include/boxqp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
