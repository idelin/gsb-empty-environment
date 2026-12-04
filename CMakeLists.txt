cmake_minimum_required(VERSION 3.16)
project(w04_b420a459f3 CXX)

# Some macOS shells expose /usr/bin/ar and /usr/bin/ranlib as Xcode command-line
# tool shims. Prefer the real binary shipped with Command Line Tools when present.
if(APPLE AND EXISTS "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_GSB_REAL_AR "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_GSB_REAL_RANLIB "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    set(CMAKE_AR "${_GSB_REAL_AR}" CACHE FILEPATH "Static archive tool" FORCE)
    set(CMAKE_RANLIB "${_GSB_REAL_RANLIB}" CACHE FILEPATH "Static archive index tool" FORCE)
    set(ENV{PATH} "/Library/Developer/CommandLineTools/usr/bin:$ENV{PATH}")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Threads REQUIRED)

add_library(gsb_jsersec
    src/stream_parser.cpp
    src/detectors.cpp
    src/auditor.cpp
)

target_include_directories(gsb_jsersec
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(gsb_jsersec PUBLIC Threads::Threads)

if(MSVC)
    target_compile_options(gsb_jsersec PRIVATE /W4 /permissive-)
else()
    target_compile_options(gsb_jsersec PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()

add_executable(gsb_jsersec_tests
    tests/test_java_serialization.cpp
)

target_link_libraries(gsb_jsersec_tests PRIVATE gsb_jsersec)

if(MSVC)
    target_compile_options(gsb_jsersec_tests PRIVATE /W4)
else()
    target_compile_options(gsb_jsersec_tests PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME java_serialization_static_audit COMMAND gsb_jsersec_tests)

option(GSB_JSER_BUILD_CLI "Build the jsaudit command-line audit host" ON)

if(GSB_JSER_BUILD_CLI)
    add_executable(jsaudit tools/jsaudit.cpp)
    target_link_libraries(jsaudit PRIVATE gsb_jsersec)
    if(MSVC)
        target_compile_options(jsaudit PRIVATE /W4)
    else()
        target_compile_options(jsaudit PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endif()
