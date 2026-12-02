cmake_minimum_required(VERSION 3.16)

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin" AND
   EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    if(NOT DEFINED CMAKE_AR)
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Apple Command Line Tools archiver")
    endif()
    if(NOT DEFINED CMAKE_RANLIB)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Apple Command Line Tools ranlib")
    endif()
endif()

project(reiserfs_audit LANGUAGES CXX)

add_library(reiserfs_audit STATIC
    src/reiserfs_audit.cpp
)
target_include_directories(reiserfs_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(reiserfs_audit PUBLIC cxx_std_17)

if(MSVC)
    target_compile_options(reiserfs_audit PRIVATE /W4)
else()
    target_compile_options(reiserfs_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(reiserfs_audit_tests
        tests/reiserfs_audit_tests.cpp
    )
    target_link_libraries(reiserfs_audit_tests PRIVATE reiserfs_audit)
    if(MSVC)
        target_compile_options(reiserfs_audit_tests PRIVATE /W4)
    else()
        target_compile_options(reiserfs_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME reiserfs_audit_tests COMMAND reiserfs_audit_tests)
endif()
