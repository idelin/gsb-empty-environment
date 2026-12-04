cmake_minimum_required(VERSION 3.16)
project(ps_4d473ee8e2 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(buddy_allocator INTERFACE)
target_include_directories(buddy_allocator INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(buddy_allocator INTERFACE cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(buddy_allocator INTERFACE
            -Wall -Wextra -Wconversion -Werror)
endif()

enable_testing()
add_executable(test_buddy tests/test_buddy.cpp)
target_link_libraries(test_buddy PRIVATE buddy_allocator)
add_test(NAME buddy_allocator_tests COMMAND test_buddy)
