cmake_minimum_required(VERSION 3.16)
project(gsb_pmp_audit CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gsb_pmp STATIC src/pmp.cpp)
target_include_directories(gsb_pmp PUBLIC include)
target_compile_features(gsb_pmp PUBLIC cxx_std_17)
target_compile_options(gsb_pmp PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_executable(gsb_pmp_tests tests/test_pmp.cpp)
target_link_libraries(gsb_pmp_tests PRIVATE gsb_pmp)
target_compile_options(gsb_pmp_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_test(NAME gsb_pmp_tests COMMAND gsb_pmp_tests)
