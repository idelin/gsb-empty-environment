cmake_minimum_required(VERSION 3.16)
project(gvn_pre_engine LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GVN_PRE_BUILD_TESTS "Build GVN-PRE semantic tests" ON)
option(GVN_PRE_BUILD_EXAMPLES "Build embedding example" ON)

add_library(gvn_pre STATIC
    src/Optimizer.cpp
)

target_include_directories(gvn_pre PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(gvn_pre PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(gvn_pre PRIVATE -Wpedantic)
endif()

if(GVN_PRE_BUILD_TESTS)
    enable_testing()

    add_executable(gvn_pre_tests
        tests/test_optimizer.cpp
    )

    target_link_libraries(gvn_pre_tests PRIVATE gvn_pre)

    target_compile_options(gvn_pre_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wpedantic
    )

    add_test(NAME gvn_pre_semantic_tests COMMAND gvn_pre_tests)
endif()

if(GVN_PRE_BUILD_EXAMPLES)
    add_executable(gvn_pre_demo
        examples/basic_usage.cpp
    )

    target_link_libraries(gvn_pre_demo PRIVATE gvn_pre)

    target_compile_options(gvn_pre_demo PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -Wpedantic
    )
endif()
