cmake_minimum_required(VERSION 3.20)
project(gsb_matrix_functions CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(gsb_matrix_functions INTERFACE)
target_include_directories(gsb_matrix_functions INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_compile_features(gsb_matrix_functions INTERFACE cxx_std_20)

option(GSB_BUILD_TESTS "Build the matrix-function conformance tests" ON)
if(GSB_BUILD_TESTS)
    enable_testing()
    add_executable(gsb_matrix_function_tests tests/test_backend.cpp)
    target_link_libraries(gsb_matrix_function_tests PRIVATE gsb_matrix_functions)
    target_compile_options(gsb_matrix_function_tests PRIVATE
        $<$<CXX_COMPILER_ID:AppleClang,Clang,GNU>:-Wall -Wextra -Wpedantic>)
    add_test(NAME gsb_matrix_function_tests COMMAND gsb_matrix_function_tests)
endif()

install(DIRECTORY include/ DESTINATION include)
