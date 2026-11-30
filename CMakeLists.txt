cmake_minimum_required(VERSION 3.16)
project(w01_8f8fffb3c9 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(DNSSEC_STRICT_FLAGS -std=c++17 -Wall -Wextra -Wconversion -Werror)

# An OBJECT library needs no static-archiver (ar/libtool), so the project
# builds and tests even on stripped-down toolchains that only ship a compiler.
# Set -DDNSSEC_BUILD_STATIC=ON to additionally emit libdnssec_nsec3.a when a
# working archiver is available on the host.
option(DNSSEC_BUILD_STATIC "Also archive objects into libdnssec_nsec3.a" OFF)

add_library(dnssec_nsec3_objects OBJECT
    src/sha1.cpp
    src/base32hex.cpp
    src/wire_name.cpp
    src/nsec3.cpp
    src/nsec3_hash.cpp
    src/verify.cpp
)
target_include_directories(dnssec_nsec3_objects PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(dnssec_nsec3_objects PRIVATE ${DNSSEC_STRICT_FLAGS})

if(DNSSEC_BUILD_STATIC)
    add_library(dnssec_nsec3 STATIC $<TARGET_OBJECTS:dnssec_nsec3_objects>)
    target_include_directories(dnssec_nsec3 PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
    )
endif()

enable_testing()
add_executable(nsec3_tests
    tests/test_main.cpp
    $<TARGET_OBJECTS:dnssec_nsec3_objects>
)
target_include_directories(nsec3_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_options(nsec3_tests PRIVATE ${DNSSEC_STRICT_FLAGS})
add_test(NAME nsec3_tests COMMAND nsec3_tests)
