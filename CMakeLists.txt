cmake_minimum_required(VERSION 3.16)
if(NOT CMAKE_AR)
    if(CMAKE_CXX_COMPILER)
        set(gpadl_compiler_for_tools "${CMAKE_CXX_COMPILER}")
    else()
        find_program(GPADL_DEFAULT_CXX_COMPILER NAMES clang++ c++ g++)
        set(gpadl_compiler_for_tools "${GPADL_DEFAULT_CXX_COMPILER}")
    endif()

    get_filename_component(gpadl_compiler_real "${gpadl_compiler_for_tools}" REALPATH)
    get_filename_component(gpadl_tool_bin_dir "${gpadl_compiler_real}" DIRECTORY)
    if(EXISTS "${gpadl_tool_bin_dir}/ar")
        set(CMAKE_AR "${gpadl_tool_bin_dir}/ar" CACHE FILEPATH "Static archive tool" FORCE)
        if(EXISTS "${gpadl_tool_bin_dir}/ranlib")
            set(CMAKE_RANLIB "${gpadl_tool_bin_dir}/ranlib" CACHE FILEPATH "Archive index tool" FORCE)
        endif()
    endif()
endif()

project(w07_4efa4d8afd CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

add_library(gpadl_ring STATIC
    src/gpadl_ring.cpp
)

target_include_directories(gpadl_ring PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_compile_features(gpadl_ring PUBLIC cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(gpadl_ring PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
    )
endif()

enable_testing()

add_executable(test_gpadl_ring
    tests/test_gpadl_ring.cpp
)

target_link_libraries(test_gpadl_ring PRIVATE gpadl_ring)
target_compile_features(test_gpadl_ring PRIVATE cxx_std_20)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_gpadl_ring PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -Wconversion
        -Wsign-conversion
    )
endif()

add_test(
    NAME gpadl_ring_suite
    COMMAND test_gpadl_ring
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
)
