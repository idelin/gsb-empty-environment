cmake_minimum_required(VERSION 3.16)

# Some macOS build images point xcode-select at a missing Xcode.app, which
# makes the /usr/bin/c++ and /usr/bin/ar developer shims fail. When no
# compiler was supplied explicitly, prefer the real Command Line Tools
# clang++ in that situation. Normal Xcode/CLT configurations are untouched.
if(APPLE AND NOT DEFINED CMAKE_CXX_COMPILER AND NOT DEFINED CMAKE_C_COMPILER)
  if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/clang++"
     AND NOT EXISTS "/Applications/Xcode.app")
    set(CMAKE_CXX_COMPILER "/Library/Developer/CommandLineTools/usr/bin/clang++")
  endif()
endif()

project(w03_fe4def9f71 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# This build image points xcode-select at a missing Xcode.app, so the
# /usr/bin/ar and /usr/bin/ranlib developer shims abort. Prefer the real
# Command Line Tools archiver when the cached default is that broken shim.
if(APPLE)
  if((NOT CMAKE_AR) OR CMAKE_AR STREQUAL "/usr/bin/ar")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
      set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
  endif()
  if((NOT CMAKE_RANLIB) OR CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
      set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
  endif()
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Shared strict warning contract for both the library and the test suite.
add_library(u2f_warnings INTERFACE)
target_compile_options(u2f_warnings INTERFACE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_library(u2fverify STATIC
  src/sha256.cpp
  src/bytes.cpp
  src/error.cpp
  src/json.cpp
  src/base64.cpp
  src/der.cpp
  src/common.cpp
  src/policy.cpp
  src/registration.cpp
  src/authentication.cpp
)
target_include_directories(u2fverify PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# The strict warning contract applies to the library's own translation units.
# It is intentionally not propagated to downstream consumers; the bundled test
# executable links u2f_warnings explicitly below.
target_link_libraries(u2fverify PRIVATE u2f_warnings)

option(U2F_BUILD_TESTS "Build U2F verification unit tests" ON)
if(U2F_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
