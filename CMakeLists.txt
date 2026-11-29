cmake_minimum_required(VERSION 3.16)
project(w30_5cf663bf60 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Zero-warning build policy required by the firmware audit engine.
add_library(apei_audit STATIC
    src/apei_audit.cpp
)
target_include_directories(apei_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(apei_audit PUBLIC cxx_std_17)
target_compile_options(apei_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)

enable_testing()
add_executable(apei_audit_tests
    tests/test_apei_audit.cpp
)
target_include_directories(apei_audit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(apei_audit_tests PRIVATE apei_audit)
target_compile_options(apei_audit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Wsign-conversion
    -Werror
)
add_test(NAME apei_audit_tests COMMAND apei_audit_tests)
