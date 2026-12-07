cmake_minimum_required(VERSION 3.16)

# On CLT-only macOS images /usr/bin/ar and /usr/bin/ranlib can be
# xcode-select shims that abort with "No developer tools were found". Prefer
# the real archivers shipped with the Command Line Tools when present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static library archiver" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Static library indexer" FORCE)
    endif()
endif()

project(w08_84cdb9c7de CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Core static detection component (C++17 standard library only).
add_library(vdi_audit STATIC src/vdi_audit.cpp)
target_include_directories(vdi_audit PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vdi_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Command line front-end for the image audit service.
add_executable(vdi-audit src/vdi_audit_cli.cpp)
target_link_libraries(vdi-audit PRIVATE vdi_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vdi-audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Deterministic sample generator (normal + malicious fixtures).
add_executable(vdi-sample-gen tests/gen_samples.cpp)
target_link_libraries(vdi-sample-gen PRIVATE vdi_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(vdi-sample-gen PRIVATE -Wall -Wextra -Wpedantic)
endif()

# Unit tests (self-contained runner, no third-party framework).
enable_testing()
add_executable(test_vdi_audit tests/test_vdi_audit.cpp)
target_link_libraries(test_vdi_audit PRIVATE vdi_audit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_vdi_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()
add_test(NAME vdi_audit_unit_tests COMMAND test_vdi_audit)
