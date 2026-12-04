cmake_minimum_required(VERSION 3.16)
project(hab_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(HAB_AUDIT_BUILD_TESTS "Build the HABv4 audit test suite" ON)

add_library(hab_audit STATIC
    src/hab_audit.cpp
    src/sha256.cpp
)

target_include_directories(hab_audit PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(hab_audit PRIVATE
        -Wall
        -Wextra
        -Wpedantic
    )
endif()

if(HAB_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(hab_audit_tests
        tests/test_hab_audit.cpp
    )

    target_link_libraries(hab_audit_tests PRIVATE hab_audit)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(hab_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
        )
    endif()

    add_test(NAME hab_audit_tests COMMAND hab_audit_tests)
endif()

include(GNUInstallDirs)

install(TARGETS hab_audit
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)

install(DIRECTORY include/hab_audit
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)
