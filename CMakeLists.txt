cmake_minimum_required(VERSION 3.16)

project(vmx_ept_guard LANGUAGES CXX)

add_library(ept_guard INTERFACE)
add_library(vmx::ept_guard ALIAS ept_guard)

target_include_directories(ept_guard INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_compile_features(ept_guard INTERFACE cxx_std_17)

if(MSVC)
    target_compile_options(ept_guard INTERFACE /W4 /WX /permissive-)
else()
    target_compile_options(ept_guard INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

include(CTest)

if(BUILD_TESTING)
    add_executable(ept_guard_tests tests/ept_guard_tests.cpp)
    target_link_libraries(ept_guard_tests PRIVATE vmx::ept_guard)
    add_test(NAME ept_guard_tests COMMAND ept_guard_tests)
endif()
