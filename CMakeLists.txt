cmake_minimum_required(VERSION 3.16)
project(ps_d0394776a6 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(fusefs_warnings INTERFACE)
target_compile_options(fusefs_warnings INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)

# Header-only embedding target: consumers link against fusefs_headers and
# get the include path plus the strict warning profile.
add_library(fusefs_headers INTERFACE)
target_include_directories(fusefs_headers INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(fusefs_headers INTERFACE fusefs_warnings)

# Compiled static library wrapping the same header implementation.
add_library(fusefs STATIC src/vfs_core.cpp)
target_include_directories(fusefs PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_link_libraries(fusefs PUBLIC fusefs_warnings)

enable_testing()
add_executable(test_vfs_core tests/test_vfs_core.cpp)
target_link_libraries(test_vfs_core PRIVATE fusefs)
add_test(NAME vfs_core COMMAND test_vfs_core)
