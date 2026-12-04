cmake_minimum_required(VERSION 3.16)
project(gsb_dcerpc_ndr_audit LANGUAGES CXX)

# Some macOS sandbox/CI images ship the /usr/bin/ar and /usr/bin/ranlib
# xcode-select shims without a usable active developer directory, while the
# real Command Line Tools binaries are present.  Prefer those when the
# default archiver would otherwise be the non-functional shim.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(CMAKE_AR "/Library/Developer/CommandLineTools/usr/bin/ar"
        CACHE FILEPATH "Static archive tool" FORCE)
    if(EXISTS "/Library/Developer/CommandLineTools/usr/bin/ranlib")
        set(CMAKE_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib"
            CACHE FILEPATH "Ranlib tool" FORCE)
    endif()
endif()

# Pure C++17 standard library implementation: no third-party dependencies.
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(RPC_AUDIT_BUILD_TESTS "Build the rpc_audit unit test suite" ON)
option(RPC_AUDIT_BUILD_EXAMPLES "Build the embedding example" ON)

enable_testing()

add_library(gsb_rpc_audit STATIC
    src/uuid.cpp
    src/schema.cpp
    src/ndr_walker.cpp
    src/pdu_layer.cpp
    src/rpc_audit.cpp
)

target_include_directories(gsb_rpc_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(MSVC)
    target_compile_options(gsb_rpc_audit PRIVATE /W4 /utf-8)
else()
    target_compile_options(gsb_rpc_audit PRIVATE
        -Wall -Wextra -Wpedantic -Wno-unused-parameter)
endif()

# Ensure the static library is position-independent for shared-host embedding.
set_target_properties(gsb_rpc_audit PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(RPC_AUDIT_BUILD_TESTS)
    add_subdirectory(tests)
endif()

if(RPC_AUDIT_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()
