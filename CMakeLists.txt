cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_APPLE AND NOT CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver used by the static library" FORCE)
    endif()
endif()

if(CMAKE_HOST_APPLE AND NOT CMAKE_RANLIB)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib used by the static library" FORCE)
    endif()
endif()

project(w11_ffb65f062a CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(GSM_BUILD_TESTS "Build geometric median tests" ON)
option(GSM_BUILD_BENCHMARKS "Build batch benchmark" ON)

add_library(gsm_median STATIC
    src/geometric_median.cpp
)

target_include_directories(gsm_median PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gsm_median PRIVATE
        -O3
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

if(GSM_BUILD_TESTS)
    enable_testing()
    add_executable(test_gsm tests/test_geometric_median.cpp)
    target_link_libraries(test_gsm PRIVATE gsm_median)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(test_gsm PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME geometric_median_tests COMMAND test_gsm)
endif()

if(GSM_BUILD_BENCHMARKS)
    add_executable(bench_gsm benchmarks/bench_batch.cpp)
    target_link_libraries(bench_gsm PRIVATE gsm_median)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(bench_gsm PRIVATE -O3 -Wall -Wextra -Wpedantic)
    endif()
endif()
