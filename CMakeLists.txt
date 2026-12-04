cmake_minimum_required(VERSION 3.16)
project(ps_25439c79f2 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

find_package(Threads REQUIRED)

add_library(disruptor INTERFACE)
target_include_directories(disruptor INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(disruptor INTERFACE -Wall -Wextra -Wconversion -Werror)
target_link_libraries(disruptor INTERFACE Threads::Threads)

add_executable(disruptor_tests tests/disruptor_tests.cpp)
target_link_libraries(disruptor_tests PRIVATE disruptor)

enable_testing()
add_test(NAME disruptor_tests COMMAND disruptor_tests)
