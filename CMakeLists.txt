cmake_minimum_required(VERSION 3.16)
project(w29_fe1f2e3bed CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The analyzer must build warning-free under the project's strict flag set.
add_library(ehframe_safety STATIC
  src/ehframe_safety.cpp
  include/ehframe_safety/ehframe_safety.h
)
target_include_directories(ehframe_safety PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(ehframe_safety PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)

enable_testing()
add_executable(ehframe_safety_test
  tests/ehframe_safety_test.cpp
)
target_link_libraries(ehframe_safety_test PRIVATE ehframe_safety)
target_compile_options(ehframe_safety_test PRIVATE
  -Wall
  -Wextra
  -Wconversion
  -Werror
)
add_test(NAME ehframe_safety_test COMMAND ehframe_safety_test)
