cmake_minimum_required(VERSION 3.16)
project(ps_556d0471ac CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(GIC_ITS_WARNING_FLAGS
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror)

add_library(gic_its STATIC src/gicv3_its.cpp)
add_library(gic_its::gic_its ALIAS gic_its)
target_include_directories(gic_its PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_options(gic_its PRIVATE ${GIC_ITS_WARNING_FLAGS})

enable_testing()

add_executable(gic_its_tests tests/test_gic_its.cpp)
target_link_libraries(gic_its_tests PRIVATE gic_its)
target_compile_options(gic_its_tests PRIVATE ${GIC_ITS_WARNING_FLAGS})
add_test(NAME gic_its_tests COMMAND gic_its_tests)

add_executable(gic_its_demo examples/chain_demo.cpp)
target_link_libraries(gic_its_demo PRIVATE gic_its)
target_compile_options(gic_its_demo PRIVATE ${GIC_ITS_WARNING_FLAGS})
