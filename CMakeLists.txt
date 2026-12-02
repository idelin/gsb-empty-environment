cmake_minimum_required(VERSION 3.16)
if(APPLE)
    set(_nfit_command_line_tools_ar "/Library/Developer/CommandLineTools/usr/bin/ar")
    set(_nfit_command_line_tools_ranlib "/Library/Developer/CommandLineTools/usr/bin/ranlib")
    if(EXISTS "${_nfit_command_line_tools_ar}" AND NOT CMAKE_AR)
        set(CMAKE_AR "${_nfit_command_line_tools_ar}" CACHE FILEPATH "Static archive tool" FORCE)
    endif()
    if(EXISTS "${_nfit_command_line_tools_ranlib}" AND NOT CMAKE_RANLIB)
        set(CMAKE_RANLIB "${_nfit_command_line_tools_ranlib}" CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

project(w03_d7bcd9b400 CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NFIT_SECURITY_BUILD_TESTS "Build NFIT security unit tests" ON)

add_library(nfit_security STATIC
    src/nfit.cpp
)
add_library(nfit_security::nfit_security ALIAS nfit_security)
target_include_directories(nfit_security PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
target_compile_features(nfit_security PUBLIC cxx_std_17)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(nfit_security PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wshadow
        -Wconversion
    )
endif()

if(NFIT_SECURITY_BUILD_TESTS)
    enable_testing()
    add_executable(nfit_security_tests
        tests/test_nfit.cpp
    )
    target_link_libraries(nfit_security_tests PRIVATE nfit_security)
    target_compile_features(nfit_security_tests PRIVATE cxx_std_17)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(nfit_security_tests PRIVATE
            -Wall
            -Wextra
            -Wpedantic
            -Wshadow
            -Wconversion
        )
    endif()
    add_test(NAME nfit_security_unit_tests
        COMMAND nfit_security_tests
    )
endif()
