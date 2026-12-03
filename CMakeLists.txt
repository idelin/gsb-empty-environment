cmake_minimum_required(VERSION 3.16)
project(ps_68f9045fc1 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# Strict warnings are enforced on every library and test translation unit.
add_library(tss STATIC src/tss.cpp)
add_library(tss::tss ALIAS tss)
target_include_directories(tss PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_options(tss PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
    -Wshadow
)
set_target_properties(tss PROPERTIES POSITION_INDEPENDENT_CODE ON)

enable_testing()
add_subdirectory(tests)

add_executable(tss_demo examples/demo.cpp)
target_link_libraries(tss_demo PRIVATE tss)
target_compile_options(tss_demo PRIVATE
    -Wall -Wextra -Wconversion -Werror -Wpedantic -Wshadow
)
add_test(NAME tss_demo COMMAND tss_demo)
