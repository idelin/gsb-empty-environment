cmake_minimum_required(VERSION 3.16)
project(w11_fc7cdcb6aa CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ewma_covariance INTERFACE)
target_include_directories(ewma_covariance INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(ewma_covariance INTERFACE cxx_std_20)

enable_testing()

add_executable(test_ewma_covariance tests/test_ewma_covariance.cpp)
target_link_libraries(test_ewma_covariance PRIVATE ewma_covariance)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_ewma_covariance PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
endif()
add_test(NAME ewma_covariance
    COMMAND test_ewma_covariance)

add_executable(ewma_demo examples/basic_usage.cpp)
target_link_libraries(ewma_demo PRIVATE ewma_covariance)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(ewma_demo PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion)
endif()
