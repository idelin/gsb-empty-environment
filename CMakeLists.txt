cmake_minimum_required(VERSION 3.16)

project(cowfs VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(cowfs INTERFACE)
add_library(cowfs::cowfs ALIAS cowfs)

target_include_directories(cowfs INTERFACE
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>)
target_compile_features(cowfs INTERFACE cxx_std_17)

option(COWFS_BUILD_TESTS "Build cowfs unit tests" ON)

if(COWFS_BUILD_TESTS)
  enable_testing()
  add_executable(cowfs_tests tests/test_cowfs.cpp)
  target_link_libraries(cowfs_tests PRIVATE cowfs::cowfs)
  target_compile_options(cowfs_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror)
  add_test(NAME cowfs_tests COMMAND cowfs_tests)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

install(TARGETS cowfs EXPORT cowfsTargets)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT cowfsTargets
  FILE cowfsTargets.cmake
  NAMESPACE cowfs::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cowfs)

configure_package_config_file(
  cmake/cowfsConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/cowfsConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cowfs)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/cowfsConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/cowfsConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/cowfsConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cowfs)
