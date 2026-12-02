cmake_minimum_required(VERSION 3.16)

if(APPLE AND NOT CMAKE_AR AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
  set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar" CACHE FILEPATH "Archiver" FORCE)
  set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib" CACHE FILEPATH "Ranlib" FORCE)
endif()

project(w03_8074910116 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(srdo_guard STATIC
  src/srdo_validator.cpp
)

target_include_directories(srdo_guard PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(srdo_guard PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
)

enable_testing()

add_executable(srdo_tests
  tests/test_srdo_validator.cpp
)

target_link_libraries(srdo_tests PRIVATE srdo_guard)

target_compile_options(srdo_tests PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
)

add_test(NAME srdo_tests COMMAND srdo_tests)

add_executable(srdo_example
  examples/basic_usage.cpp
)

target_link_libraries(srdo_example PRIVATE srdo_guard)

target_compile_options(srdo_example PRIVATE
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wall>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wextra>
  $<$<CXX_COMPILER_ID:GNU,Clang,AppleClang>:-Wpedantic>
)
