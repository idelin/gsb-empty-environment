cmake_minimum_required(VERSION 3.16)
project(ps_c0aba6a2ae CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# The library and every translation unit in this project must build cleanly
# with the mandated strict warning set and warnings-as-errors.
set(FDP_STRICT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic)

add_library(fdp_sim STATIC src/fdp.cpp)
target_include_directories(fdp_sim PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_options(fdp_sim PRIVATE ${FDP_STRICT_WARNINGS})

add_executable(fdp_tests tests/test_fdp.cpp)
target_link_libraries(fdp_tests PRIVATE fdp_sim)
target_compile_options(fdp_tests PRIVATE ${FDP_STRICT_WARNINGS})

add_executable(fdp_demo examples/waf_compare.cpp)
target_link_libraries(fdp_demo PRIVATE fdp_sim)
target_compile_options(fdp_demo PRIVATE ${FDP_STRICT_WARNINGS})

enable_testing()
add_test(NAME fdp_tests COMMAND fdp_tests)

# Convenience target: run the WAF comparison demo.
add_custom_target(fdp_demo_run
    COMMAND fdp_demo
    DEPENDS fdp_demo
    COMMENT "Running FDP hot/cold vs isolated WAF comparison")
