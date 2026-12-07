cmake_minimum_required(VERSION 3.16)
project(ghn_security LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Some macOS hosts expose /usr/bin/{ar,ranlib,ld} through the command-line
# tools shim, which requires an interactive Xcode installation. Prefer the
# tools deployed beside the selected compiler when that is the case.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
  get_filename_component(_ghn_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
  get_filename_component(_ghn_toolchain_bin "${_ghn_compiler_real}" DIRECTORY)
  if(EXISTS "${_ghn_toolchain_bin}/ar")
    set(CMAKE_AR "${_ghn_toolchain_bin}/ar" CACHE FILEPATH
        "Archiver beside the selected compiler" FORCE)
  endif()
  if(EXISTS "${_ghn_toolchain_bin}/ranlib")
    set(CMAKE_RANLIB "${_ghn_toolchain_bin}/ranlib" CACHE FILEPATH
        "Ranlib beside the selected compiler" FORCE)
  endif()
  if(EXISTS "${_ghn_toolchain_bin}/ld")
    set(CMAKE_LINKER "${_ghn_toolchain_bin}/ld" CACHE FILEPATH
        "Linker beside the selected compiler" FORCE)
  endif()
endif()

add_library(ghn_security STATIC
  src/aes128.cpp
  src/sha256.cpp
  src/ccm.cpp
  src/security.cpp
)
target_include_directories(ghn_security
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(ghn_security PUBLIC cxx_std_17)

if(MSVC)
  target_compile_options(ghn_security PRIVATE /W4)
else()
  target_compile_options(ghn_security PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(ghn_security_tests tests/ghn_security_tests.cpp)
  target_link_libraries(ghn_security_tests PRIVATE ghn_security)
  if(NOT MSVC)
    target_compile_options(ghn_security_tests PRIVATE -Wall -Wextra -Wpedantic)
  endif()
  add_test(NAME ghn_security_tests COMMAND ghn_security_tests)
endif()
