cmake_minimum_required(VERSION 3.16)

# Some minimal macOS sandbox/harness images expose /usr/bin/ar and /usr/bin/ranlib
# as xcode-select launchers without an active developer directory. Prefer the
# standalone Command Line Tools binaries when present and the caller has not
# selected a toolchain explicitly.
if(APPLE)
  if(NOT DEFINED CMAKE_CXX_COMPILER AND EXISTS
      "/Library/Developer/CommandLineTools/usr/bin/clang++")
    set(CMAKE_CXX_COMPILER "/Library/Developer/CommandLineTools/usr/bin/clang++"
        CACHE FILEPATH "C++ compiler" FORCE)
  endif()
  if(NOT DEFINED CMAKE_AR AND EXISTS
      "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archiver" FORCE)
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "Archive indexer" FORCE)
  endif()
endif()

project(matter_case_gateway CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(matter_case STATIC
  src/error.cpp
  src/crypto.cpp
  src/tlv.cpp
  src/cert.cpp
  src/case.cpp
)

target_include_directories(matter_case PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(matter_case PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(matter_case_tests
  tests/unit_tests.cpp
)

target_include_directories(matter_case_tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_link_libraries(matter_case_tests PRIVATE matter_case)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(matter_case_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME matter_case_unit_tests COMMAND matter_case_tests)

include(GNUInstallDirs)
install(TARGETS matter_case
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/include/matter_case
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
