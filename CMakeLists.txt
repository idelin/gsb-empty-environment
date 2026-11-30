cmake_minimum_required(VERSION 3.16)
project(ps_685966d547 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(zero_bubble_scheduler INTERFACE)
target_include_directories(
    zero_bubble_scheduler
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(zero_bubble_scheduler INTERFACE cxx_std_17)

enable_testing()

add_executable(zbs_tests tests/test_zero_bubble_scheduler.cpp)
target_link_libraries(zbs_tests PRIVATE zero_bubble_scheduler)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(
        zbs_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
endif()

add_test(NAME zero_bubble_scheduler COMMAND zbs_tests)
