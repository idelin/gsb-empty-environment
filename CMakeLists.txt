cmake_minimum_required(VERSION 3.16)
project(sgx_verify LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sgx_verify STATIC
    src/aes_cmac.cpp
    src/sha256.cpp
    src/sgx_verify.cpp
)

target_include_directories(sgx_verify
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(sgx_verify PUBLIC cxx_std_17)

target_compile_options(sgx_verify PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

include(CTest)
if(BUILD_TESTING)
    add_executable(sgx_verify_tests tests/test_sgx_verify.cpp)
    target_link_libraries(sgx_verify_tests PRIVATE sgx_verify)
    target_compile_options(sgx_verify_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME sgx_verify_tests COMMAND sgx_verify_tests)
endif()
