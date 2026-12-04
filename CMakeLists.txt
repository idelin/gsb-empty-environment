cmake_minimum_required(VERSION 3.16)
project(gs2_sasl CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gs2_sasl
    src/gs2_error.cpp
    src/gs2_header.cpp
    src/oid.cpp
    src/der.cpp
    src/gss_token.cpp
    src/mechanism_registry.cpp
    src/gs2_policy.cpp
)
target_include_directories(gs2_sasl PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gs2_sasl PRIVATE -Wall -Wextra -Wpedantic)

enable_testing()

add_executable(gs2_tests
    tests/test_header.cpp
    tests/test_oid.cpp
    tests/test_gss_token.cpp
    tests/test_policy.cpp
    tests/test_main.cpp
)
target_include_directories(gs2_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(gs2_tests PRIVATE gs2_sasl)
target_compile_options(gs2_tests PRIVATE -Wall -Wextra -Wpedantic)

add_test(NAME gs2_tests COMMAND gs2_tests)
