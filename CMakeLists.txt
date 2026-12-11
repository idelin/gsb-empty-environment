cmake_minimum_required(VERSION 3.16)

project(geodesic_surface
  VERSION 1.0.0
  DESCRIPTION "Exact geodesic distances and paths on orientable triangle meshes"
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GEODESIC_BUILD_TESTS "Build the geodesic library tests" ON)
option(GEODESIC_BUILD_CLI "Build the command line utility" ON)
option(GEODESIC_BUILD_BENCHMARKS "Build benchmark utilities" OFF)

add_library(geodesic
  src/geodesic.cpp)

add_library(geodesic::geodesic ALIAS geodesic)

target_include_directories(geodesic
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

target_compile_features(geodesic PUBLIC cxx_std_20)

if(MSVC)
  target_compile_options(geodesic PRIVATE /W4 /permissive-)
else()
  target_compile_options(geodesic PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(GEODESIC_BUILD_CLI)
  add_executable(geodesic_cli src/cli.cpp)
  target_link_libraries(geodesic_cli PRIVATE geodesic::geodesic)
endif()

if(GEODESIC_BUILD_TESTS)
  enable_testing()
  add_executable(geodesic_tests tests/test_geodesic.cpp)
  target_link_libraries(geodesic_tests PRIVATE geodesic::geodesic)
  add_test(NAME geodesic_tests COMMAND geodesic_tests)
endif()

if(GEODESIC_BUILD_BENCHMARKS)
  add_executable(geodesic_grid_benchmark benchmarks/grid_benchmark.cpp)
  target_link_libraries(geodesic_grid_benchmark PRIVATE geodesic::geodesic)
endif()

include(GNUInstallDirs)

install(TARGETS geodesic
  EXPORT geodesicTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

install(EXPORT geodesicTargets
  FILE geodesicTargets.cmake
  NAMESPACE geodesic::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/geodesic)

include(CMakePackageConfigHelpers)

configure_package_config_file(
  cmake/geodesicConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/geodesicConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/geodesic)

write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/geodesicConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)

install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/geodesicConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/geodesicConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/geodesic)
