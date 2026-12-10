cmake_minimum_required(VERSION 3.16)
project(w11_8f16e97226 CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(min_enclosing_sphere STATIC
    src/min_enclosing_sphere.cpp
)
set_target_properties(min_enclosing_sphere PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)
target_include_directories(min_enclosing_sphere
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(min_enclosing_sphere
    PRIVATE
        $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>
)

option(MIN_ENCLOSING_SPHERE_BUILD_TESTS "Build MES tests" ON)
option(MIN_ENCLOSING_SPHERE_BUILD_BENCHMARKS "Build MES benchmarks" ON)

if(MIN_ENCLOSING_SPHERE_BUILD_TESTS)
    add_executable(mes_tests
        tests/mes_tests.cpp
    )
    target_link_libraries(mes_tests
        PRIVATE
            min_enclosing_sphere
    )
    add_test(NAME mes_tests COMMAND mes_tests)
endif()

if(MIN_ENCLOSING_SPHERE_BUILD_BENCHMARKS)
    add_executable(mes_benchmark
        benchmarks/mes_benchmark.cpp
    )
    target_link_libraries(mes_benchmark
        PRIVATE
            min_enclosing_sphere
    )
endif()

enable_testing()
