cmake_minimum_required(VERSION 3.16)
project(w01_2ba473889f CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(pku_audit STATIC src/pku_audit.cpp)
target_include_directories(pku_audit PUBLIC include)
target_compile_options(
    pku_audit
    PRIVATE -std=c++17 -Wall -Wextra -Wconversion -Werror
            -Wpedantic -Wshadow -Wsign-conversion
)

add_executable(
    pku_audit_tests
    tests/test_pku_audit.cpp
    tests/link_check_tu.cpp
)
target_link_libraries(pku_audit_tests PRIVATE pku_audit)
target_compile_options(
    pku_audit_tests
    PRIVATE -std=c++17 -Wall -Wextra -Wconversion -Werror
            -Wpedantic -Wshadow -Wsign-conversion
)

enable_testing()
add_test(NAME pku_audit_unit_tests COMMAND pku_audit_tests)

add_executable(pku_audit_example examples/audit_example.cpp)
target_link_libraries(pku_audit_example PRIVATE pku_audit)
target_compile_options(
    pku_audit_example
    PRIVATE -std=c++17 -Wall -Wextra -Wconversion -Werror
            -Wpedantic -Wshadow -Wsign-conversion
)
