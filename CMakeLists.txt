cmake_minimum_required(VERSION 3.16)
project(w05_b98a84f2ff CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

# In some sandboxed macOS environments /usr/bin/ar and /usr/bin/ranlib are
# xcode-select shims that fail without an active developer directory, while
# the real tools live next to the compiler in the Command Line Tools prefix.
# Resolve the compiler symlink and prefer a sibling ar/ranlib when present.
if(CMAKE_CXX_COMPILER)
    get_filename_component(PANA_CXX_REAL "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(PANA_TOOL_BIN "${PANA_CXX_REAL}" DIRECTORY)
    if(EXISTS "${PANA_TOOL_BIN}/ar")
        set(CMAKE_AR "${PANA_TOOL_BIN}/ar" CACHE FILEPATH "Archiver" FORCE)
    endif()
    if(EXISTS "${PANA_TOOL_BIN}/ranlib")
        set(CMAKE_RANLIB "${PANA_TOOL_BIN}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    elseif(EXISTS "${PANA_TOOL_BIN}/libtool")
        set(CMAKE_RANLIB "${PANA_TOOL_BIN}/libtool" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

# PANA (RFC 5191) engine - pure C++17 standard library, zero dependencies.
add_library(pana_engine STATIC
    src/common.cpp
    src/sha256.cpp
    src/avp.cpp
    src/message.cpp
    src/auth.cpp
    src/endpoint.cpp
)

target_include_directories(pana_engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(pana_engine PRIVATE
        -Wall -Wextra -Wpedantic
        $<$<CONFIG:Debug>:-g -O0>
    )
endif()

# Position-independent code so the static library can be embedded into a
# shared proxy host binary as well.
set_target_properties(pana_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)

enable_testing()
add_subdirectory(tests)

option(PANA_BUILD_EXAMPLES "Build the loopback protocol demo" ON)
if(PANA_BUILD_EXAMPLES)
    add_executable(pana_loopback_demo examples/loopback_demo.cpp)
    target_link_libraries(pana_loopback_demo PRIVATE pana_engine)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(pana_loopback_demo PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME pana_loopback_demo COMMAND pana_loopback_demo)
endif()
