cmake_minimum_required(VERSION 3.16)
project(cbt_dirty_bitmap_replication CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(cbt_core STATIC
    src/dirty_bitmap.cpp
    src/cbt_engine.cpp
)

target_include_directories(cbt_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(cbt_core PUBLIC cxx_std_17)
target_compile_options(cbt_core PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_executable(cbt_tests tests/cbt_test.cpp)
target_link_libraries(cbt_tests PRIVATE cbt_core)
target_compile_features(cbt_tests PRIVATE cxx_std_17)
target_compile_options(cbt_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_executable(cbt_demo examples/cbt_demo.cpp)
target_link_libraries(cbt_demo PRIVATE cbt_core)
target_compile_features(cbt_demo PRIVATE cxx_std_17)
target_compile_options(cbt_demo PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_test(NAME cbt_tests COMMAND cbt_tests)
add_test(NAME cbt_demo_smoke COMMAND cbt_demo)
