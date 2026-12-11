cmake_minimum_required(VERSION 3.16)

project(lattice_engine VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# On some macOS command-line-tools installations /usr/bin/ar is a shim that
# requires xcode-select, while the compiler's own bin directory contains a
# working ar/ranlib pair.  Prefer that pair when it is available.
if(APPLE)
  get_filename_component(_lattice_cxx_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_lattice_cxx_dir "${_lattice_cxx_real}" DIRECTORY)
  if(EXISTS "${_lattice_cxx_dir}/ar" AND EXISTS "${_lattice_cxx_dir}/ranlib")
    if(NOT CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
      set(CMAKE_AR "${_lattice_cxx_dir}/ar" CACHE FILEPATH "" FORCE)
    endif()
    if(NOT CMAKE_RANLIB OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
      set(CMAKE_RANLIB "${_lattice_cxx_dir}/ranlib" CACHE FILEPATH "" FORCE)
    endif()
  endif()
endif()

add_library(lattice
  src/bigint.cpp
  src/lattice.cpp
)
add_library(lattice::lattice ALIAS lattice)
add_library(Lattice::lattice ALIAS lattice)

target_include_directories(lattice
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(lattice PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(lattice PRIVATE /O2 /W4)
else()
  target_compile_options(lattice PRIVATE -O3 -Wall -Wextra -Wpedantic)
endif()

option(LATTICE_BUILD_TESTS "Build the lattice library tests" ON)
option(LATTICE_BUILD_BENCHMARK "Build the lattice benchmark driver" ON)

if(LATTICE_BUILD_TESTS)
  enable_testing()
  add_executable(lattice_tests tests/lattice_tests.cpp)
  target_link_libraries(lattice_tests PRIVATE lattice)
  if(NOT MSVC)
    target_compile_options(lattice_tests PRIVATE -UNDEBUG)
  endif()
  add_test(NAME lattice_tests COMMAND lattice_tests)
endif()

if(LATTICE_BUILD_BENCHMARK)
  add_executable(lattice_bench benchmark/lattice_bench.cpp)
  target_link_libraries(lattice_bench PRIVATE lattice)
endif()

include(GNUInstallDirs)
install(TARGETS lattice
  EXPORT latticeTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT latticeTargets
  FILE latticeTargets.cmake
  NAMESPACE lattice::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/lattice
)
