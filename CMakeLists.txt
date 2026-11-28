cmake_minimum_required(VERSION 3.16)
project(w29_a00165e45a CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(DMVERITY_BUILD_TESTS "Build dm-verity gateway unit tests" ON)

add_library(dmverity STATIC
    src/dm_verity.cpp
    src/sha.cpp
)
target_include_directories(dmverity PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(dmverity PUBLIC cxx_std_17)

# Zero-warning policy for the security-critical library.
target_compile_options(dmverity PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Wpedantic
    -Wshadow
    -Werror
)

if(DMVERITY_BUILD_TESTS)
    enable_testing()

    add_executable(dmverity_test_sha tests/test_sha.cpp)
    target_link_libraries(dmverity_test_sha PRIVATE dmverity)
    target_include_directories(dmverity_test_sha PRIVATE tests)
    target_compile_options(dmverity_test_sha PRIVATE
        -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)
    add_test(NAME dmverity_test_sha COMMAND dmverity_test_sha)

    add_executable(dmverity_test_superblock tests/test_superblock.cpp)
    target_link_libraries(dmverity_test_superblock PRIVATE dmverity)
    target_include_directories(dmverity_test_superblock PRIVATE tests)
    target_compile_options(dmverity_test_superblock PRIVATE
        -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)
    add_test(NAME dmverity_test_superblock COMMAND dmverity_test_superblock)

    add_executable(dmverity_test_tree tests/test_tree.cpp)
    target_link_libraries(dmverity_test_tree PRIVATE dmverity)
    target_include_directories(dmverity_test_tree PRIVATE tests)
    target_compile_options(dmverity_test_tree PRIVATE
        -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)
    add_test(NAME dmverity_test_tree COMMAND dmverity_test_tree)

    add_executable(dmverity_test_tamper tests/test_tamper.cpp)
    target_link_libraries(dmverity_test_tamper PRIVATE dmverity)
    target_include_directories(dmverity_test_tamper PRIVATE tests)
    target_compile_options(dmverity_test_tamper PRIVATE
        -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)
    add_test(NAME dmverity_test_tamper COMMAND dmverity_test_tamper)
endif()
