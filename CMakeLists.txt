cmake_minimum_required(VERSION 3.16)
project(w29_38a7d26644 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Wconversion -Werror)

add_library(apfs_audit STATIC
    src/apfs_audit.cpp
)
target_include_directories(apfs_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

enable_testing()
add_executable(apfs_audit_tests
    tests/test_apfs_audit.cpp
)
target_include_directories(apfs_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(apfs_audit_tests PRIVATE apfs_audit)
add_test(NAME apfs_audit_tests COMMAND apfs_audit_tests)
