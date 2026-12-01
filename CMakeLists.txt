cmake_minimum_required(VERSION 3.16)
project(w02_77cccdbe82 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sgx_verifier INTERFACE)
target_include_directories(sgx_verifier INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(sgx_verifier INTERFACE cxx_std_17)

enable_testing()

add_executable(sgx_verifier_tests
    tests/test_sgx_verifier.cpp
)
target_link_libraries(sgx_verifier_tests PRIVATE sgx_verifier)
target_compile_options(sgx_verifier_tests PRIVATE
    -std=c++17
    -Wall
    -Wextra
    -Wconversion
    -Werror
    -Wpedantic
)

add_test(
    NAME sgx_verifier_tests
    COMMAND sgx_verifier_tests
)
