cmake_minimum_required(VERSION 3.16)
project(w01_efa1d4339c CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(tcg_attestation STATIC
    src/attestation_verifier.cpp
    src/sha256.cpp
)

target_include_directories(tcg_attestation
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(tcg_attestation
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

add_executable(attestation_verifier_test
    tests/attestation_verifier_test.cpp
)

target_link_libraries(attestation_verifier_test
    PRIVATE
        tcg_attestation
)

target_compile_options(attestation_verifier_test
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
)

enable_testing()
add_test(
    NAME attestation_verifier_test
    COMMAND attestation_verifier_test
)
