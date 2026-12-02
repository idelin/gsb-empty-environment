cmake_minimum_required(VERSION 3.16)
project(ps_3db25828bd CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(clockpro STATIC src/clockpro.cpp)
target_include_directories(clockpro PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_options(clockpro PRIVATE -Wall -Wextra -Wpedantic)

option(CLOCKPRO_BUILD_TESTS "Build CLOCK-Pro engine tests" ON)
option(CLOCKPRO_BUILD_EXAMPLES "Build CLOCK-Pro embedding example" ON)

if(CLOCKPRO_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

if(CLOCKPRO_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
