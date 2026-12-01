cmake_minimum_required(VERSION 3.16)
project(pcie_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pcie_audit OBJECT
    src/pcie_audit.cpp
)
target_include_directories(pcie_audit
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(pcie_audit PUBLIC cxx_std_17)
target_compile_options(pcie_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

enable_testing()

add_executable(pcie_audit_tests
    tests/test_pcie_audit.cpp
)
target_link_libraries(pcie_audit_tests PRIVATE pcie_audit)
target_compile_options(pcie_audit_tests PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_test(NAME pcie_audit_tests COMMAND pcie_audit_tests)
