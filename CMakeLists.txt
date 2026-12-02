cmake_minimum_required(VERSION 3.16)

project(vmsa_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    get_filename_component(VMSA_CXX_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(VMSA_TOOL_DIR "${VMSA_CXX_REAL}" DIRECTORY)
    if(EXISTS "${VMSA_TOOL_DIR}/ar")
        set(CMAKE_AR "${VMSA_TOOL_DIR}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${VMSA_TOOL_DIR}/ranlib")
        set(CMAKE_RANLIB "${VMSA_TOOL_DIR}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

set(VMSA_AUDIT_WARNINGS
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

add_library(vmsa_audit STATIC
    src/audit.cpp
)

target_include_directories(vmsa_audit
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_options(vmsa_audit
    PRIVATE
        ${VMSA_AUDIT_WARNINGS}
)

add_executable(vmsa_audit_tests
    tests/audit_tests.cpp
)

target_link_libraries(vmsa_audit_tests
    PRIVATE
        vmsa_audit
)

target_compile_options(vmsa_audit_tests
    PRIVATE
        ${VMSA_AUDIT_WARNINGS}
)

include(CTest)

if(BUILD_TESTING)
    add_test(NAME vmsa_audit_tests COMMAND vmsa_audit_tests)
endif()
