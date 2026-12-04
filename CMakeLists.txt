cmake_minimum_required(VERSION 3.16)
project(ps_866de29bb7 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(dd INTERFACE)
target_include_directories(dd INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

if (MSVC)
    target_compile_options(dd INTERFACE /W4 /WX)
else()
    target_compile_options(dd INTERFACE
        -Wall
        -Wextra
        -Wconversion
        -Werror
    )
endif()

enable_testing()

add_executable(dd_tests tests/test_main.cpp)
target_link_libraries(dd_tests PRIVATE dd)

add_test(NAME dd_tests COMMAND dd_tests)
