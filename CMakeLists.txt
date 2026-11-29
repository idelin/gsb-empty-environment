cmake_minimum_required(VERSION 3.16)
project(jemalloc_allocator VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(JEMALLOC_BUILD_TESTS "Build allocator tests" ON)
option(JEMALLOC_ENABLE_SANITIZERS "Enable Address/UB sanitizers" OFF)

add_library(jemalloc_allocator STATIC src/allocator.cpp)
add_library(jemalloc::allocator ALIAS jemalloc_allocator)
target_include_directories(
    jemalloc_allocator
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_options(
    jemalloc_allocator
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

find_package(Threads REQUIRED)
target_link_libraries(jemalloc_allocator PUBLIC Threads::Threads)

if(JEMALLOC_ENABLE_SANITIZERS)
    target_compile_options(
        jemalloc_allocator
        PRIVATE
            -fsanitize=address,undefined
            -fno-omit-frame-pointer
    )
    target_link_options(
        jemalloc_allocator
        PUBLIC
            -fsanitize=address,undefined
    )
endif()

if(JEMALLOC_BUILD_TESTS)
    enable_testing()

    add_executable(jemalloc_tests tests/test_allocator.cpp)
    target_link_libraries(jemalloc_tests PRIVATE jemalloc_allocator)
    target_compile_options(
        jemalloc_tests
        PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
    )
    if(JEMALLOC_ENABLE_SANITIZERS)
        target_compile_options(
            jemalloc_tests
            PRIVATE
                -fsanitize=address,undefined
                -fno-omit-frame-pointer
        )
    endif()

    add_test(NAME jemalloc_tests COMMAND jemalloc_tests)
endif()
