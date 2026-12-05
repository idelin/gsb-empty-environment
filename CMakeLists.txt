cmake_minimum_required(VERSION 3.16)
project(w06_d95f52b93c CXX)

if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    get_filename_component(sun4v_compiler_real "${CMAKE_CXX_COMPILER}" REALPATH)
    get_filename_component(sun4v_tool_bin "${sun4v_compiler_real}" DIRECTORY)
    if(EXISTS "${sun4v_tool_bin}/ar" AND EXISTS "${sun4v_tool_bin}/ranlib")
        set(CMAKE_AR "${sun4v_tool_bin}/ar" CACHE FILEPATH "Static archive tool" FORCE)
        set(CMAKE_RANLIB "${sun4v_tool_bin}/ranlib" CACHE FILEPATH "Static archive index tool" FORCE)
    endif()
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(sun4v_isolation STATIC
    src/sun4v_isolation.cpp
)
target_include_directories(sun4v_isolation PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(sun4v_isolation PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wshadow
    )
endif()

enable_testing()

add_executable(test_sun4v_isolation
    tests/test_sun4v_isolation.cpp
)
target_link_libraries(test_sun4v_isolation PRIVATE sun4v_isolation)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(test_sun4v_isolation PRIVATE
        -Wall -Wextra -Wpedantic -Wconversion -Wshadow
    )
endif()

add_test(
    NAME sun4v_ldom_isolation
    COMMAND test_sun4v_isolation
)
