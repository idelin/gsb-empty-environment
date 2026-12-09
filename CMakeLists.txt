cmake_minimum_required(VERSION 3.16)
project(w09_783f5f0c92 C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(oglp STATIC src/oglp_c.cpp)
target_include_directories(oglp PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(oglp PUBLIC cxx_std_20)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(oglp PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
endif()

enable_testing()

add_executable(oglp_tests tests/test_oglp.cpp)
target_link_libraries(oglp_tests PRIVATE oglp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(oglp_tests PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter)
endif()
add_test(NAME oglp_tests COMMAND oglp_tests)

add_executable(oglp_bench bench/bench_oglp.cpp)
target_link_libraries(oglp_bench PRIVATE oglp)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(oglp_bench PRIVATE -O3 -Wall -Wextra -Wno-unused-parameter)
endif()

# Optional malloc-interposition audit shim (macOS/DyLD based).
if(APPLE)
    add_library(oglp_alloc_audit SHARED tools/alloc_audit.c)
    target_compile_options(oglp_alloc_audit PRIVATE -O2)
endif()
