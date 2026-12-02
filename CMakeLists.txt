cmake_minimum_required(VERSION 3.16)
project(radix_audit LANGUAGES CXX)

if(APPLE)
    find_program(RADIX_AUDIT_SYSTEM_AR NAMES ar)
    if(RADIX_AUDIT_SYSTEM_AR STREQUAL "/usr/bin/ar")
        find_program(RADIX_AUDIT_CLTOOL_AR NAMES ar
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH)
        if(RADIX_AUDIT_CLTOOL_AR)
            set(CMAKE_AR "${RADIX_AUDIT_CLTOOL_AR}" CACHE FILEPATH
                "Archiver used by radix_audit" FORCE)
        endif()
    endif()

    find_program(RADIX_AUDIT_SYSTEM_RANLIB NAMES ranlib)
    if(RADIX_AUDIT_SYSTEM_RANLIB STREQUAL "/usr/bin/ranlib")
        find_program(RADIX_AUDIT_CLTOOL_RANLIB NAMES ranlib
            PATHS /Library/Developer/CommandLineTools/usr/bin
            NO_DEFAULT_PATH)
        if(RADIX_AUDIT_CLTOOL_RANLIB)
            set(CMAKE_RANLIB "${RADIX_AUDIT_CLTOOL_RANLIB}" CACHE FILEPATH
                "Ranlib used by radix_audit" FORCE)
        endif()
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(RADIX_AUDIT_BUILD_TESTS "Build Radix audit test suite" ON)
option(RADIX_AUDIT_WERROR "Treat compiler warnings as errors" ON)

add_library(radix_audit STATIC
    src/types.cpp
    src/memory.cpp
    src/tables.cpp
    src/tlbie.cpp
    src/auditor.cpp
)

add_library(radix_audit::radix_audit ALIAS radix_audit)

target_include_directories(radix_audit
    PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(radix_audit PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(radix_audit PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
    )
    if(RADIX_AUDIT_WERROR)
        target_compile_options(radix_audit PRIVATE -Werror)
    endif()
endif()

include(GNUInstallDirs)
install(TARGETS radix_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
install(DIRECTORY include/radix_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(RADIX_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(radix_audit_tests
        tests/test_radix_audit.cpp
    )
    target_link_libraries(radix_audit_tests PRIVATE radix_audit)
    target_compile_features(radix_audit_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(radix_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
        )
        if(RADIX_AUDIT_WERROR)
            target_compile_options(radix_audit_tests PRIVATE -Werror)
        endif()
    endif()

    add_test(NAME radix_audit_tests COMMAND radix_audit_tests)
endif()
