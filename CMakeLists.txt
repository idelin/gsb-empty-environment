cmake_minimum_required(VERSION 3.16)

project(mountguard VERSION 1.0.0 LANGUAGES CXX)

if(APPLE AND EXISTS "${CMAKE_AR}")
  execute_process(
    COMMAND "${CMAKE_AR}" --version
    RESULT_VARIABLE MOUNTGUARD_AR_RESULT
    OUTPUT_QUIET
    ERROR_QUIET
  )
  if(NOT MOUNTGUARD_AR_RESULT EQUAL 0 AND
     EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Ranlib" FORCE)
  endif()
endif()

include(GNUInstallDirs)
include(CTest)
include(CMakePackageConfigHelpers)

option(MOUNTGUARD_BUILD_TESTS "Build mountguard unit tests" ON)

add_library(mountguard
  src/audit.cpp
  src/mount_tree.cpp
  src/path.cpp
  src/types.cpp
)
add_library(mountguard::mountguard ALIAS mountguard)

target_compile_features(mountguard PUBLIC cxx_std_17)
set_target_properties(mountguard PROPERTIES
  CXX_EXTENSIONS OFF
  POSITION_INDEPENDENT_CODE ON
)

target_include_directories(mountguard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(mountguard PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
  )
endif()

if(MOUNTGUARD_BUILD_TESTS AND BUILD_TESTING)
  add_executable(mountguard_tests tests/test_mountguard.cpp)
  target_link_libraries(mountguard_tests PRIVATE mountguard::mountguard)
  target_compile_features(mountguard_tests PRIVATE cxx_std_17)
  set_target_properties(mountguard_tests PROPERTIES CXX_EXTENSIONS OFF)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(mountguard_tests PRIVATE
      -Wall
      -Wextra
      -Wconversion
      -Werror
    )
  endif()
  add_test(NAME mountguard.unit COMMAND mountguard_tests)
endif()

install(TARGETS mountguard
  EXPORT mountguardTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT mountguardTargets
  FILE mountguardTargets.cmake
  NAMESPACE mountguard::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountguard
)

configure_package_config_file(
  cmake/mountguardConfig.cmake.in
  ${CMAKE_CURRENT_BINARY_DIR}/mountguardConfig.cmake
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountguard
)
write_basic_package_version_file(
  ${CMAKE_CURRENT_BINARY_DIR}/mountguardConfigVersion.cmake
  VERSION ${PROJECT_VERSION}
  COMPATIBILITY SameMajorVersion
)
install(FILES
  ${CMAKE_CURRENT_BINARY_DIR}/mountguardConfig.cmake
  ${CMAKE_CURRENT_BINARY_DIR}/mountguardConfigVersion.cmake
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/mountguard
)
