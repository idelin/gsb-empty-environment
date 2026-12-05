cmake_minimum_required(VERSION 3.16)
project(w06_2b57658ffb CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Some minimal macOS command-line environments expose /usr/bin/ar as an
# xcode-select shim without an active developer directory.  Prefer the real
# Command Line Tools archiver when that toolchain layout is present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH
      "Archive creator" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE
      FILEPATH "Archive index generator" FORCE)
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(eap_potp
  src/eap_potp.cpp
)
target_include_directories(eap_potp PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)
target_compile_options(eap_potp PRIVATE
  -Wall
  -Wextra
  -Wpedantic
  -Werror
)

add_executable(eap_potp_tests
  tests/test_eap_potp.cpp
)
target_link_libraries(eap_potp_tests PRIVATE eap_potp)
target_compile_options(eap_potp_tests PRIVATE
  -Wall
  -Wextra
  -Wpedantic
  -Werror
)

enable_testing()
add_test(NAME eap_potp_tests COMMAND eap_potp_tests)

include(GNUInstallDirs)
install(TARGETS eap_potp ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY include/eap_potp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
