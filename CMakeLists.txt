cmake_minimum_required(VERSION 3.16)
project(paged_kv_cache CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(paged_kv
    src/paged_kv_cache.cpp
)

target_include_directories(paged_kv PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(paged_kv PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

target_compile_features(paged_kv PUBLIC cxx_std_17)

enable_testing()

find_package(Threads REQUIRED)

add_executable(paged_kv_tests
    tests/test_paged_kv.cpp
)
target_link_libraries(paged_kv_tests PRIVATE paged_kv)
target_compile_options(paged_kv_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
add_test(NAME paged_kv_unit_tests COMMAND paged_kv_tests)

add_executable(paged_kv_stress
    tests/stress_paged_kv.cpp
)
target_link_libraries(paged_kv_stress PRIVATE paged_kv)
target_compile_options(paged_kv_stress PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
add_test(NAME paged_kv_stress
    COMMAND paged_kv_stress --seed 20261202 --iterations 5000
)

add_executable(paged_kv_thread_stress
    tests/thread_stress_paged_kv.cpp
)
target_link_libraries(paged_kv_thread_stress PRIVATE paged_kv Threads::Threads)
target_compile_options(paged_kv_thread_stress PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
add_test(NAME paged_kv_thread_stress COMMAND paged_kv_thread_stress)
