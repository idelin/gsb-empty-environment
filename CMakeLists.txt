cmake_minimum_required(VERSION 3.16)
project(w01_192de69a45 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(amdvi_verify STATIC
    src/amdvi_verifier.cpp
    src/amdvi_engine.cpp)
target_include_directories(amdvi_verify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(amdvi_verify PRIVATE
    -Wall -Wextra -Wconversion -Werror)

enable_testing()
add_executable(amdvi_tests tests/test_amdvi.cpp)
target_include_directories(amdvi_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(amdvi_tests PRIVATE amdvi_verify)
target_compile_options(amdvi_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror)
add_test(NAME amdvi_tests COMMAND amdvi_tests)
