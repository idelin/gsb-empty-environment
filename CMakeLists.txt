cmake_minimum_required(VERSION 3.16)
project(w01_35e7390118 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sev_snp_rmp STATIC
    src/rmp_verify.cpp
)
target_include_directories(sev_snp_rmp PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(sev_snp_rmp PRIVATE
    -Wall -Wextra -Wconversion -Werror
)

enable_testing()
add_executable(rmp_verify_tests
    tests/test_rmp_verify.cpp
)
target_link_libraries(rmp_verify_tests PRIVATE sev_snp_rmp)
target_compile_options(rmp_verify_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror
)
add_test(NAME rmp_verify_tests COMMAND rmp_verify_tests)
