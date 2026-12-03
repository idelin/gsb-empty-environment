cmake_minimum_required(VERSION 3.16)
project(sfntguard LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SFNTGUARD_BUILD_TESTS "Build the standalone regression test suite" ON)

# Some command-line-tools installations make /usr/bin/ar unusable outside a
# configured Xcode session. Prefer the standalone toolchain's archiver when it
# is available and the CMake default would otherwise fail.
if (APPLE)
    set(_sfntguard_clt "/Library/Developer/CommandLineTools/usr/bin")
    if (EXISTS "${_sfntguard_clt}/ar" AND EXISTS "${_sfntguard_clt}/ranlib")
        if (CMAKE_AR STREQUAL "/usr/bin/ar")
            set(CMAKE_AR "${_sfntguard_clt}/ar" CACHE FILEPATH "" FORCE)
        endif()
        if (CMAKE_RANLIB STREQUAL "/usr/bin/ranlib")
            set(CMAKE_RANLIB "${_sfntguard_clt}/ranlib" CACHE FILEPATH "" FORCE)
        endif()
    endif()
endif()

add_library(sfntguard STATIC
    src/sfnt_guard.cpp
)
add_library(SfntGuard::sfntguard ALIAS sfntguard)
target_include_directories(sfntguard
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(sfntguard PUBLIC cxx_std_17)
if (MSVC)
    target_compile_options(sfntguard PRIVATE /W4)
else()
    target_compile_options(sfntguard PRIVATE -Wall -Wextra -Wpedantic)
endif()

if (SFNTGUARD_BUILD_TESTS)
    enable_testing()
    add_executable(sfntguard_tests
        tests/sfnt_guard_tests.cpp
    )
    target_link_libraries(sfntguard_tests PRIVATE SfntGuard::sfntguard)
    add_test(NAME sfntguard_tests COMMAND sfntguard_tests)
endif()
