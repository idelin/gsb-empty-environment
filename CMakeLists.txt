cmake_minimum_required(VERSION 3.16)
project(ps_60e415533d CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(leanstore STATIC
  src/buffer_pool.cpp
)
target_include_directories(leanstore PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(leanstore PUBLIC cxx_std_17)
target_compile_options(leanstore PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

add_executable(leanstore_tests
  tests/test_leanstore.cpp
)
target_link_libraries(leanstore_tests PRIVATE leanstore)
target_compile_features(leanstore_tests PRIVATE cxx_std_17)
target_compile_options(leanstore_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()
add_test(NAME leanstore_tests COMMAND leanstore_tests)
