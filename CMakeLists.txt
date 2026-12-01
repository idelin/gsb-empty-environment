cmake_minimum_required(VERSION 3.16)
project(slab_allocator LANGUAGES CXX)

option(SLAB_ALLOC_BUILD_TESTS "Build slab allocator tests and stress benchmarks" ON)

add_library(slab_allocator STATIC
    src/slab_allocator.cpp
)
add_library(slab_allocator::slab_allocator ALIAS slab_allocator)

target_include_directories(slab_allocator PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)

target_compile_features(slab_allocator PUBLIC cxx_std_17)

set(SLAB_ALLOC_WARN_FLAGS
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wshadow
    -Wold-style-cast
    -Werror
)

target_compile_options(slab_allocator PRIVATE ${SLAB_ALLOC_WARN_FLAGS})

find_package(Threads REQUIRED)
target_link_libraries(slab_allocator PUBLIC Threads::Threads)

if(SLAB_ALLOC_BUILD_TESTS)
    enable_testing()

    add_executable(slab_allocator_tests
        tests/test_main.cpp
    )
    target_compile_options(slab_allocator_tests PRIVATE ${SLAB_ALLOC_WARN_FLAGS})
    target_link_libraries(slab_allocator_tests PRIVATE slab_allocator)

    add_test(NAME slab_allocator_tests COMMAND slab_allocator_tests)
endif()
