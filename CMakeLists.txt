cmake_minimum_required(VERSION 3.16)
project(w30_5584beb76c CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(gicr_audit STATIC
    src/gicr_audit.cpp
)
target_include_directories(gicr_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(gicr_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()
add_executable(gicr_audit_tests
    tests/gicr_audit_tests.cpp
)
target_link_libraries(gicr_audit_tests PRIVATE gicr_audit)
target_compile_options(gicr_audit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)
add_test(NAME gicr_audit_tests COMMAND gicr_audit_tests)
