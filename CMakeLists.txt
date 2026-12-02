cmake_minimum_required(VERSION 3.16)

project(mount_propagation
  VERSION 1.0.0
  DESCRIPTION "Embeddable Linux mount-propagation tree simulator"
  LANGUAGES CXX)

option(MOUNTPROP_BUILD_EXAMPLES "Build the container-volume example" ON)

add_library(mount_propagation STATIC
  src/mount_propagation.cpp)
add_library(mountprop::mount_propagation ALIAS mount_propagation)
add_library(ps_b2e8a9676c ALIAS mount_propagation)

target_compile_features(mount_propagation PUBLIC cxx_std_17)
set_target_properties(mount_propagation PROPERTIES
  CXX_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(mount_propagation
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(mount_propagation PRIVATE
    -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(mount_propagation_tests tests/mount_propagation_tests.cpp)
  target_link_libraries(mount_propagation_tests PRIVATE mount_propagation)
  add_test(NAME mount_propagation_tests COMMAND mount_propagation_tests)
endif()

if(MOUNTPROP_BUILD_EXAMPLES)
  add_executable(container_volume_demo examples/container_volume_demo.cpp)
  target_link_libraries(container_volume_demo PRIVATE mount_propagation)
endif()

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
install(TARGETS mount_propagation
  EXPORT mountpropTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
configure_package_config_file(
  cmake/mountpropConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/mountpropConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountprop)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/mountpropConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/mountpropConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/mountpropConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountprop)
install(EXPORT mountpropTargets
  FILE mountpropTargets.cmake
  NAMESPACE mountprop::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountprop)
