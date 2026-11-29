cmake_minimum_required(VERSION 3.16)
project(w30_b7026a2bc9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Header-only, zero-dependency dm-verity v1 verification library.
add_library(dmverity INTERFACE)
target_include_directories(dmverity INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
)
target_compile_features(dmverity INTERFACE cxx_std_17)

# Self-contained unit tests.  The strict release-gate warning set is applied
# here so that both the headers and the tests compile with zero warnings.
include(CTest)
if(BUILD_TESTING)
    add_executable(dmverity_tests tests/test_dmverity.cpp)
    target_link_libraries(dmverity_tests PRIVATE dmverity)
    target_compile_options(dmverity_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -pedantic
    )
    add_test(NAME dmverity_tests COMMAND dmverity_tests)
endif()
