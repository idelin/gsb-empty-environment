cmake_minimum_required(VERSION 3.16)
project(ps_9475db08f9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

add_library(fastpfor STATIC
  src/fastpfor.cpp
)
target_include_directories(fastpfor PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(fastpfor PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
)

add_executable(fastpfor_tests
  tests/test_fastpfor.cpp
)
target_link_libraries(fastpfor_tests PRIVATE fastpfor)
target_compile_options(fastpfor_tests PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Wsign-conversion
  -Werror
)

enable_testing()
add_test(NAME fastpfor_tests COMMAND fastpfor_tests)
