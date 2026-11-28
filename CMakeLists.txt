cmake_minimum_required(VERSION 3.16)

project(macho_audit LANGUAGES CXX)

# Some headless macOS hosts have an unusable /usr/bin/ar wrapper because
# xcode-select cannot resolve a developer directory. Prefer the standalone
# Command Line Tools archive tools only in that specific case.
if(APPLE AND CMAKE_AR STREQUAL "/usr/bin/ar")
    find_program(MACHO_AUDIT_APPLE_AR
        NAMES ar
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(MACHO_AUDIT_APPLE_AR)
        set(CMAKE_AR "${MACHO_AUDIT_APPLE_AR}" CACHE FILEPATH
            "Archiver for Mach-O audit" FORCE)
    endif()
endif()
if(APPLE AND CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
    find_program(MACHO_AUDIT_APPLE_RANLIB
        NAMES ranlib
        PATHS /Library/Developer/CommandLineTools/usr/bin
        NO_DEFAULT_PATH
    )
    if(MACHO_AUDIT_APPLE_RANLIB)
        set(CMAKE_RANLIB "${MACHO_AUDIT_APPLE_RANLIB}" CACHE FILEPATH
            "Archive indexer for Mach-O audit" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(MACHO_AUDIT_BUILD_TESTS "Build the standalone audit tests" ON)

add_library(macho_audit STATIC
    src/macho_audit.cpp
    src/detail/sha256.cpp
)
add_library(macho_audit::macho_audit ALIAS macho_audit)

target_include_directories(macho_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_options(macho_audit PRIVATE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

include(GNUInstallDirs)
install(TARGETS macho_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(DIRECTORY include/macho_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(MACHO_AUDIT_BUILD_TESTS)
    enable_testing()
    add_executable(macho_audit_tests tests/test_audit.cpp)
    target_link_libraries(macho_audit_tests PRIVATE macho_audit)
    target_include_directories(macho_audit_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_compile_options(macho_audit_tests PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
    add_test(NAME macho_audit_tests COMMAND macho_audit_tests)
endif()
