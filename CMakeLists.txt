cmake_minimum_required(VERSION 3.16)
project(w10b3_cd0efad7b4 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# In the isolated CI/sandbox toolchain the compiler is reached through direct
# CLT symlinks while /usr/bin/ar is the xcode-select shim, which can fail
# without a usable xcrun. Prefer the real Command Line Tools archiver when
# present; a user-provided AR/RANLIB environment variable always wins.
if(DEFINED ENV{AR})
  set(CMAKE_AR "$ENV{AR}" CACHE FILEPATH "Static archiver" FORCE)
endif()
if(DEFINED ENV{RANLIB})
  set(CMAKE_RANLIB "$ENV{RANLIB}" CACHE FILEPATH "Static indexer" FORCE)
endif()
if((NOT DEFINED CMAKE_AR OR CMAKE_AR MATCHES "^/usr/bin/ar$") AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Static archiver" FORCE)
  if(NOT DEFINED CMAKE_RANLIB OR CMAKE_RANLIB MATCHES "^/usr/bin/ranlib$")
    set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Static indexer" FORCE)
  endif()
endif()

option(TDR_BUILD_TESTS "Build the tdr CTest suite" ON)

add_library(tdr_core STATIC
  src/network.cpp
  src/router.cpp
  src/bench.cpp
  src/c_api.cpp
)
target_include_directories(tdr_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(tdr_core PRIVATE -O3 -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

add_executable(tdr src/cli.cpp)
target_link_libraries(tdr PRIVATE tdr_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
  target_compile_options(tdr PRIVATE -O3 -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

if(TDR_BUILD_TESTS)
  enable_testing()
  add_executable(tdr_tests tests/test_core.cpp)
  target_link_libraries(tdr_tests PRIVATE tdr_core)
  if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(tdr_tests PRIVATE -O2 -Wall -Wextra -Wpedantic -Wno-unused-parameter)
  endif()
  add_test(NAME tdr_core_tests COMMAND tdr_tests)
endif()
