cmake_minimum_required(VERSION 3.16)
project(w27_508d127083 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(tpm2nv STATIC
    src/sha256.cpp
    src/tpm2nv.cpp
)
target_include_directories(tpm2nv PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(tpm2nv PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wpedantic
    -Werror
)

add_executable(test_tpm2nv tests/test_tpm2nv.cpp)
target_link_libraries(test_tpm2nv PRIVATE tpm2nv)
target_compile_options(test_tpm2nv PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wpedantic
    -Werror
)

enable_testing()
add_test(NAME tpm2nv_policy_and_rollback
         COMMAND test_tpm2nv)
