cmake_minimum_required(VERSION 3.16)
project(ps_c1fa4d5383 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(DLM_WARNINGS -Wall -Wextra -Wconversion -Werror)

add_library(dlm src/dlm.cpp)
target_include_directories(dlm PUBLIC include)
target_compile_options(dlm PRIVATE ${DLM_WARNINGS})

add_executable(dlm_tests tests/test_dlm.cpp)
target_link_libraries(dlm_tests PRIVATE dlm)
target_compile_options(dlm_tests PRIVATE ${DLM_WARNINGS})

enable_testing()
add_test(NAME dlm_tests COMMAND dlm_tests)
