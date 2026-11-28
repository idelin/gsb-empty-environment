cmake_minimum_required(VERSION 3.16)

project(btrfs_audit
    VERSION 1.0.0
    DESCRIPTION "Offline Btrfs image integrity auditor"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE)
    execute_process(
        COMMAND "${CMAKE_AR}" --version
        RESULT_VARIABLE BTRFS_AUDIT_AR_PROBE
        OUTPUT_QUIET
        ERROR_QUIET)
    if(NOT BTRFS_AUDIT_AR_PROBE EQUAL 0)
        find_program(BTRFS_AUDIT_AR
            NAMES ar
            PATHS
                /Library/Developer/CommandLineTools/usr/bin
                /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
            NO_DEFAULT_PATH)
        find_program(BTRFS_AUDIT_RANLIB
            NAMES ranlib
            PATHS
                /Library/Developer/CommandLineTools/usr/bin
                /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
            NO_DEFAULT_PATH)
        if(BTRFS_AUDIT_AR AND BTRFS_AUDIT_RANLIB)
            set(CMAKE_AR "${BTRFS_AUDIT_AR}" CACHE FILEPATH
                "Static archiver" FORCE)
            set(CMAKE_RANLIB "${BTRFS_AUDIT_RANLIB}" CACHE FILEPATH
                "Static archive indexer" FORCE)
        endif()
    endif()
endif()

add_library(btrfs_audit STATIC
    src/btrfs_audit.cpp)

target_include_directories(btrfs_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)

set_target_properties(btrfs_audit PROPERTIES
    POSITION_INDEPENDENT_CODE ON)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(btrfs_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror)
endif()

include(GNUInstallDirs)
install(TARGETS btrfs_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/btrfs_audit.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

include(CTest)
if(BUILD_TESTING)
    add_executable(btrfs_audit_tests
        tests/test_btrfs_audit.cpp)
    target_link_libraries(btrfs_audit_tests PRIVATE btrfs_audit)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(btrfs_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    endif()

    add_test(NAME btrfs_audit_tests COMMAND btrfs_audit_tests)
endif()
