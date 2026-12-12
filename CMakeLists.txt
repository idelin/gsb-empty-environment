cmake_minimum_required(VERSION 3.16)

# On machines with only the Command Line Tools installed, /usr/bin/ar can be a
# stub that delegates to xcode-select and fails.  Prefer the real tool when it
# is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Ranlib" FORCE)
endif()

project(roof_straight_skeleton VERSION 1.0.0 LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(roofskel
  src/straight_skeleton.cpp
)
add_library(roofskel::roofskel ALIAS roofskel)
add_library(straight_skeleton ALIAS roofskel)

target_include_directories(roofskel
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(MSVC)
  target_compile_options(roofskel PRIVATE /O2 /W4 /permissive-)
else()
  target_compile_options(roofskel PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

add_executable(roofskel_cli examples/main.cpp)
target_link_libraries(roofskel_cli PRIVATE roofskel)
set_target_properties(roofskel_cli PROPERTIES OUTPUT_NAME roofskel)

option(ROOFSKEL_BUILD_BENCHMARK "Build the benchmark executable" ON)
if(ROOFSKEL_BUILD_BENCHMARK)
  add_executable(roofskel_benchmark bench/benchmark.cpp)
  target_link_libraries(roofskel_benchmark PRIVATE roofskel)
endif()

option(ROOFSKEL_BUILD_TESTS "Build the self-test executable" ON)
if(ROOFSKEL_BUILD_TESTS)
  enable_testing()
  add_executable(roofskel_tests tests/test_main.cpp)
  target_link_libraries(roofskel_tests PRIVATE roofskel)
  add_test(NAME roofskel_tests COMMAND roofskel_tests)
endif()

include(GNUInstallDirs)
install(TARGETS roofskel roofskel_cli
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
