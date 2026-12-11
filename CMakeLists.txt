cmake_minimum_required(VERSION 3.16)
project(gseigs VERSION 1.0.0 LANGUAGES CXX)

# Some minimal macOS command-line-tool installations expose /usr/bin/ar as a
# wrapper that requires xcode-select.  Prefer the real tool when it is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Archiver" FORCE)
endif()
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Archive indexer" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GSEIGS_BUILD_TESTS "Build the regression tests" ON)
option(GSEIGS_BUILD_CLI "Build the command line driver" ON)
option(GSEIGS_BUILD_BENCH "Build the sparse benchmark driver" OFF)

add_library(gseigs
  src/sparse_matrix.cpp
  src/sparse_lu.cpp
  src/dense_linalg.cpp
  src/eigensolver.cpp
)
add_library(gseigs::gseigs ALIAS gseigs)

target_include_directories(gseigs
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(gseigs PUBLIC cxx_std_20)
if(MSVC)
  target_compile_options(gseigs PRIVATE /O2 /W4)
else()
  target_compile_options(gseigs PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

if(GSEIGS_BUILD_CLI)
  add_executable(gseigs_cli cli/gseigs_cli.cpp)
  target_link_libraries(gseigs_cli PRIVATE gseigs::gseigs)
endif()

if(GSEIGS_BUILD_TESTS)
  enable_testing()
  add_executable(gseigs_tests tests/test_gseigs.cpp)
  target_link_libraries(gseigs_tests PRIVATE gseigs::gseigs)
  add_test(NAME gseigs_tests COMMAND gseigs_tests)
endif()

if(GSEIGS_BUILD_BENCH)
  add_executable(gseigs_benchmark bench/benchmark.cpp)
  target_link_libraries(gseigs_benchmark PRIVATE gseigs::gseigs)
endif()

include(GNUInstallDirs)
install(TARGETS gseigs
  EXPORT gseigsTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT gseigsTargets
  NAMESPACE gseigs::
  FILE gseigsTargets.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gseigs
)
