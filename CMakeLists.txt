cmake_minimum_required(VERSION 3.16)
project(ps_fd3e1c753c CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(dwarf_line src/dwarf_line.cpp src/elf.cpp)
add_library(dwarf_line::dwarf_line ALIAS dwarf_line)
target_include_directories(dwarf_line PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(dwarf_line PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)

add_executable(dwarf_line_dump tools/dwarf_line_dump.cpp)
target_link_libraries(dwarf_line_dump PRIVATE dwarf_line)
target_compile_options(dwarf_line_dump PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)

enable_testing()
add_executable(test_dwarf_line tests/test_dwarf_line.cpp)
target_link_libraries(test_dwarf_line PRIVATE dwarf_line)
target_compile_options(test_dwarf_line PRIVATE
  -std=c++17
  -Wall
  -Wextra
  -Wconversion
  -Werror
  -Wpedantic
)
add_test(NAME dwarf_line_tests COMMAND test_dwarf_line)
