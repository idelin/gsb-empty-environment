cmake_minimum_required(VERSION 3.16)

if(APPLE)
  if(NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archive creator" FORCE)
  endif()
  if(NOT CMAKE_RANLIB AND
      EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive indexer" FORCE)
  endif()
endif()

project(gsb_tensor_stats
  VERSION 1.0.0
  LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_PROJECT_NAME STREQUAL PROJECT_NAME)
  set(GSB_TENSOR_STATS_STANDALONE ON)
  option(GSB_TENSOR_STATS_BUILD_TESTS "Build tensor statistics tests" ON)
  option(GSB_TENSOR_STATS_BUILD_BENCHMARK "Build throughput benchmark" ON)
  option(GSB_TENSOR_STATS_BUILD_EXAMPLES "Build usage examples" ON)
else()
  set(GSB_TENSOR_STATS_STANDALONE OFF)
  option(GSB_TENSOR_STATS_BUILD_TESTS "Build tensor statistics tests" OFF)
  option(GSB_TENSOR_STATS_BUILD_BENCHMARK "Build throughput benchmark" OFF)
  option(GSB_TENSOR_STATS_BUILD_EXAMPLES "Build usage examples" OFF)
endif()

add_library(tensor_stats STATIC
  src/matrix_math.cpp
  src/log_euclidean_stream.cpp
  src/invariant_mean.cpp
)
add_library(gsb::tensor_stats ALIAS tensor_stats)

target_include_directories(tensor_stats
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(tensor_stats PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(tensor_stats PRIVATE /W4 /permissive- /O2)
else()
  target_compile_options(tensor_stats PRIVATE
    -Wall -Wextra -Wpedantic -Wshadow -Wconversion
    -O3
  )
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS tensor_stats
  EXPORT gsb_tensor_statsTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/gsb DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES include/tensor_stats.hpp
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT gsb_tensor_statsTargets
  FILE gsb_tensor_statsTargets.cmake
  NAMESPACE gsb::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_tensor_stats
)

configure_package_config_file(
  cmake/gsb_tensor_statsConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/gsb_tensor_statsConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_tensor_stats
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/gsb_tensor_statsConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/gsb_tensor_statsConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/gsb_tensor_statsConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/gsb_tensor_stats
)

if(GSB_TENSOR_STATS_BUILD_TESTS)
  enable_testing()
  add_executable(tensor_stats_tests tests/test_tensor_stats.cpp)
  target_link_libraries(tensor_stats_tests PRIVATE tensor_stats)
  if(MSVC)
    target_compile_options(tensor_stats_tests PRIVATE /W4)
  else()
    target_compile_options(tensor_stats_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME tensor_stats_tests COMMAND tensor_stats_tests)
endif()

if(GSB_TENSOR_STATS_BUILD_BENCHMARK)
  add_executable(tensor_stats_benchmark bench/benchmark.cpp)
  target_link_libraries(tensor_stats_benchmark PRIVATE tensor_stats)
  if(MSVC)
    target_compile_options(tensor_stats_benchmark PRIVATE /W4)
  else()
    target_compile_options(tensor_stats_benchmark PRIVATE
      -Wall -Wextra -Wpedantic -O3
    )
  endif()
endif()

if(GSB_TENSOR_STATS_BUILD_EXAMPLES)
  add_executable(tensor_stats_example examples/basic.cpp)
  target_link_libraries(tensor_stats_example PRIVATE tensor_stats)
endif()
