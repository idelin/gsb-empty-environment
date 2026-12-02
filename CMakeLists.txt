cmake_minimum_required(VERSION 3.16)
project(pike_regex LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(pike_regex STATIC
  src/pike_regex.cpp
)
target_include_directories(pike_regex PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(pike_regex PRIVATE -Wall -Wextra -Wpedantic)

add_executable(pike_regex_cli tools/pike_regex_cli.cpp)
target_link_libraries(pike_regex_cli PRIVATE pike_regex)

enable_testing()
add_executable(test_pike_regex tests/test_pike_regex.cpp)
target_link_libraries(test_pike_regex PRIVATE pike_regex)
target_compile_options(test_pike_regex PRIVATE -Wall -Wextra -Wpedantic)
add_test(NAME pike_regex_correctness COMMAND test_pike_regex)

include(GNUInstallDirs)
install(TARGETS pike_regex
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/pike_regex
  DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
