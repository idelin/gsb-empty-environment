cmake_minimum_required(VERSION 3.16)

if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
      CACHE FILEPATH "Apple CommandLineTools archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
      CACHE FILEPATH "Apple CommandLineTools ranlib" FORCE)
endif()

project(minix_fs_guard VERSION 1.0.0 LANGUAGES CXX)

add_library(minix_guard STATIC src/minix_guard.cpp)
add_library(minix_guard::minix_guard ALIAS minix_guard)
target_include_directories(minix_guard
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(minix_guard PUBLIC cxx_std_17)
set_target_properties(minix_guard PROPERTIES
  CXX_EXTENSIONS OFF
  CXX_STANDARD_REQUIRED ON
)

if(MSVC)
  target_compile_options(minix_guard PRIVATE /W4 /permissive-)
else()
  target_compile_options(minix_guard PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(minix_guard_tests tests/minix_guard_tests.cpp)
target_link_libraries(minix_guard_tests PRIVATE minix_guard::minix_guard)
set_target_properties(minix_guard_tests PROPERTIES CXX_EXTENSIONS OFF)

enable_testing()
add_test(NAME minix_guard_tests COMMAND minix_guard_tests)
