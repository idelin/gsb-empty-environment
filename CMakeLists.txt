cmake_minimum_required(VERSION 3.16)

# Some macOS CommandLineTools installations leave /usr/bin/ar behind an
# unusable xcode-select shim. Prefer the matching toolchain binary when no
# explicit archiver was supplied by the caller.
if(APPLE)
    if(NOT DEFINED CMAKE_AR AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR
            "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(NOT DEFINED CMAKE_RANLIB AND
       EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB
            "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(pe_audit
    VERSION 1.0.0
    DESCRIPTION "Structural PE32/PE32+ Authenticode, relocation, and delay-load auditor"
    LANGUAGES CXX)

option(PE_AUDIT_BUILD_TESTS "Build the pe_audit unit tests" ON)

add_library(pe_audit STATIC
    src/pe_audit.cpp
    src/sha256.cpp)
add_library(pe_audit::pe_audit ALIAS pe_audit)

target_include_directories(pe_audit
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>)
target_compile_features(pe_audit PUBLIC cxx_std_17)
set_target_properties(pe_audit PROPERTIES
    CXX_EXTENSIONS OFF
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON)

if(MSVC)
    target_compile_options(pe_audit PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(pe_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror)
endif()

if(PE_AUDIT_BUILD_TESTS)
    enable_testing()
    add_executable(pe_audit_tests tests/test_pe_audit.cpp)
    target_link_libraries(pe_audit_tests PRIVATE pe_audit::pe_audit)
    target_compile_features(pe_audit_tests PRIVATE cxx_std_17)
    set_target_properties(pe_audit_tests PROPERTIES
        CXX_EXTENSIONS OFF
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON)
    if(MSVC)
        target_compile_options(pe_audit_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(pe_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror)
    endif()
    add_test(NAME pe_audit_tests COMMAND pe_audit_tests)
endif()

include(GNUInstallDirs)
install(TARGETS pe_audit
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY include/pe_audit
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
