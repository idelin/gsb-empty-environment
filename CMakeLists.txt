cmake_minimum_required(VERSION 3.16)
project(w04_bbf9dfe611 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(vhdx_audit STATIC
    src/crc32c.cpp
    src/guid.cpp
    src/header_validator.cpp
    src/region_validator.cpp
    src/metadata_bat_auditor.cpp
    src/audit.cpp
)

target_include_directories(vhdx_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vhdx_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(vhdx_audit_cli src/cli/vhdx_audit_cli.cpp)
target_link_libraries(vhdx_audit_cli PRIVATE vhdx_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vhdx_audit_cli PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(vhdx_unit_tests
    tests/test_vhdx_audit.cpp
)
target_include_directories(vhdx_unit_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/tests
)
target_link_libraries(vhdx_unit_tests PRIVATE vhdx_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vhdx_unit_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME vhdx_unit_tests COMMAND vhdx_unit_tests)

add_custom_target(vhdx_test
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS vhdx_unit_tests
    COMMENT "Building and running VHDX audit unit tests"
)
