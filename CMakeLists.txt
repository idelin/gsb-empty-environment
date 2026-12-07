cmake_minimum_required(VERSION 3.16)

if(APPLE AND (NOT DEFINED CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar")
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(w08_177b991c84 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_library(adfs_audit STATIC
    src/adfs_audit.cpp
)
target_include_directories(adfs_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(MSVC)
    target_compile_options(adfs_audit PRIVATE /W4 /permissive-)
else()
    target_compile_options(adfs_audit PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

add_executable(adfs_tests
    tests/test_adfs_audit.cpp
)
target_link_libraries(adfs_tests PRIVATE adfs_audit)
if(MSVC)
    target_compile_options(adfs_tests PRIVATE /W4 /permissive-)
else()
    target_compile_options(adfs_tests PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
endif()

enable_testing()
add_test(NAME adfs_audit_unit_tests COMMAND adfs_tests)

option(ADFS_BUILD_CLI "Build the optional ADFS audit command-line tool" ON)
if(ADFS_BUILD_CLI)
    add_executable(adfs_audit_cli tools/adfs_audit_cli.cpp)
    target_link_libraries(adfs_audit_cli PRIVATE adfs_audit)
    if(MSVC)
        target_compile_options(adfs_audit_cli PRIVATE /W4 /permissive-)
    else()
        target_compile_options(adfs_audit_cli PRIVATE -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()
