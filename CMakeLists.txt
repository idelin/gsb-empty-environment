cmake_minimum_required(VERSION 3.16)
project(btf_audit LANGUAGES CXX)

# Some Apple command-line-only installations leave /usr/bin/ar behind an
# unconfigured xcode-select shim. Prefer the matching Command Line Tools
# archiver when that shim is what CMake selected, while preserving explicit
# user overrides.
if(APPLE
   AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar"
   AND (NOT DEFINED CMAKE_AR OR CMAKE_AR STREQUAL "/usr/bin/ar"))
    set(CMAKE_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "" FORCE)
    set(CMAKE_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib"
        CACHE FILEPATH "" FORCE)
    set(CMAKE_CXX_COMPILER_AR
        "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_CXX_COMPILER_RANLIB
        "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_CXX_ARCHIVE_CREATE
        "<CMAKE_AR> qc <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_APPEND
        "<CMAKE_AR> q r <TARGET> <LINK_FLAGS> <OBJECTS>")
    set(CMAKE_CXX_ARCHIVE_FINISH "<CMAKE_RANLIB> <TARGET>")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(btf_audit STATIC
    src/btf_audit.cpp
)
add_library(btf_audit::btf_audit ALIAS btf_audit)

target_include_directories(btf_audit
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_compile_features(btf_audit PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(btf_audit PRIVATE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

option(BTF_AUDIT_BUILD_TESTS "Build BTF audit unit tests" ON)

include(GNUInstallDirs)
install(TARGETS btf_audit
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)
install(FILES include/btf_audit.h
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
)

if(BTF_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(btf_audit_tests
        tests/test_btf_audit.cpp
    )
    target_link_libraries(btf_audit_tests PRIVATE btf_audit::btf_audit)

    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(btf_audit_tests PRIVATE
            -Wall
            -Wextra
            -Wconversion
            -Werror
        )
    endif()

    add_test(NAME btf_audit_tests COMMAND btf_audit_tests)
endif()
