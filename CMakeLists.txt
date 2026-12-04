cmake_minimum_required(VERSION 3.16)
project(i3c_control_plane_audit LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_CXX_COMPILER)
    get_filename_component(_i3c_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(_i3c_tool_dir "${_i3c_compiler_real}" DIRECTORY)
endif()

if(NOT EXISTS "${_i3c_tool_dir}/ar")
    find_program(_i3c_find_ar NAMES ar)
    if(_i3c_find_ar)
        get_filename_component(_i3c_tool_dir "${_i3c_find_ar}" DIRECTORY)
    endif()
endif()

if(EXISTS "${_i3c_tool_dir}/ar")
    set(CMAKE_AR "${_i3c_tool_dir}/ar" CACHE FILEPATH "Archiver" FORCE)
    if(EXISTS "${_i3c_tool_dir}/ranlib")
        set(CMAKE_RANLIB "${_i3c_tool_dir}/ranlib" CACHE FILEPATH "Ranlib" FORCE)
    endif()
endif()

option(I3C_AUDIT_BUILD_TESTS "Build i3c_audit unit tests" ON)

add_library(i3c_audit STATIC
    src/i3c_audit.cpp
)

target_include_directories(i3c_audit PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(i3c_audit PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
    target_compile_options(i3c_audit PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(I3C_AUDIT_BUILD_TESTS)
    enable_testing()

    add_executable(i3c_audit_tests
        tests/test_i3c_audit.cpp
    )

    target_link_libraries(i3c_audit_tests PRIVATE i3c_audit)
    target_compile_features(i3c_audit_tests PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang")
        target_compile_options(i3c_audit_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(
        NAME i3c_audit_unit_tests
        COMMAND i3c_audit_tests
    )
endif()
