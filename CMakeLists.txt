cmake_minimum_required(VERSION 3.16)

# On macOS the default /usr/bin/ar is an xcode-select stub that fails outside
# a GUI session; prefer the Command Line Tools archiver when present. This
# must be set before project()/enable_language() caches the toolchain. Users
# can still override CMAKE_AR / CMAKE_RANLIB on the command line.
if(APPLE AND NOT DEFINED CMAKE_AR)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
        set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
            CACHE FILEPATH "Archiver" FORCE)
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

project(name_constraints CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Zero-warning policy required by the specification.
add_library(nc_warnings INTERFACE)
target_compile_options(nc_warnings INTERFACE
    -Wall
    -Wextra
    -Wconversion
    -Werror
)

# Static library: pure DER parsing + path verification engine.
add_library(name_constraints STATIC
    src/core.cpp
    src/der.cpp
)
target_include_directories(name_constraints PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(name_constraints PRIVATE nc_warnings)

# Unit tests exercise only the public header + library interface.
enable_testing()
add_executable(name_constraints_tests
    tests/test_name_constraints.cpp
)
target_link_libraries(name_constraints_tests
    PRIVATE name_constraints nc_warnings
)
add_test(NAME name_constraints_tests COMMAND name_constraints_tests)
