cmake_minimum_required(VERSION 3.16)
project(smmu_guard VERSION 1.0.0 LANGUAGES CXX)

# Some minimal macOS CommandLineTools installs have a broken /usr/bin/ar
# wrapper while the real archiver is still present under CommandLineTools.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
  execute_process(
      COMMAND "${CMAKE_AR}" --version
      RESULT_VARIABLE SMMU_GUARD_AR_PROBE
      OUTPUT_QUIET
      ERROR_QUIET)
  if(NOT SMMU_GUARD_AR_PROBE EQUAL 0)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
      set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
          CACHE FILEPATH "SMMU guard archiver" FORCE)
    endif()
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
          CACHE FILEPATH "SMMU guard ranlib" FORCE)
    endif()
  endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SMMU_GUARD_BUILD_TESTS "Build the smmu_guard unit tests" ON)
option(SMMU_GUARD_BUILD_SHARED "Build smmu_guard as a shared library" OFF)

if(MSVC)
  set(SMMU_GUARD_WARNINGS /W4 /WX)
else()
  set(SMMU_GUARD_WARNINGS
      -Wall
      -Wextra
      -Wconversion
      -Werror)
endif()

if(SMMU_GUARD_BUILD_SHARED)
  set(SMMU_GUARD_LIBRARY_TYPE SHARED)
else()
  set(SMMU_GUARD_LIBRARY_TYPE STATIC)
endif()

add_library(smmu_guard ${SMMU_GUARD_LIBRARY_TYPE}
    src/smmu_guard.cpp
)
add_library(smmu_guard::smmu_guard ALIAS smmu_guard)

target_include_directories(smmu_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(smmu_guard PUBLIC cxx_std_17)
target_compile_options(smmu_guard PRIVATE ${SMMU_GUARD_WARNINGS})
set_target_properties(smmu_guard PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

include(GNUInstallDirs)
install(TARGETS smmu_guard
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

if(SMMU_GUARD_BUILD_TESTS)
  include(CTest)
  add_executable(smmu_guard_tests tests/test_smmu_guard.cpp)
  target_link_libraries(smmu_guard_tests PRIVATE smmu_guard::smmu_guard)
  target_compile_options(smmu_guard_tests PRIVATE ${SMMU_GUARD_WARNINGS})
  add_test(NAME smmu_guard_tests COMMAND smmu_guard_tests)
endif()
