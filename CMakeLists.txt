cmake_minimum_required(VERSION 3.16)
project(w30_6e1cab4893 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(uefi_capsule_audit STATIC
    src/physical_memory.cpp
    src/sg_walker.cpp
    src/fence_audit.cpp
    src/capsule_audit.cpp
    src/capsule_audit_engine.cpp
    src/status.cpp
)

target_include_directories(uefi_capsule_audit
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(uefi_capsule_audit
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -pedantic
)

enable_testing()

add_executable(capsule_audit_tests
    tests/test_main.cpp
    tests/test_sg_walker.cpp
    tests/test_fence_audit.cpp
    tests/test_capsule_audit.cpp
    tests/test_engine_integration.cpp
)

target_include_directories(capsule_audit_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests
)

target_compile_options(capsule_audit_tests
    PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
        -pedantic
)

target_link_libraries(capsule_audit_tests
    PRIVATE
        uefi_capsule_audit
)

add_test(NAME capsule_audit_tests COMMAND capsule_audit_tests)
