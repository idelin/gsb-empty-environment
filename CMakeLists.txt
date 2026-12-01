cmake_minimum_required(VERSION 3.16)
project(w02_56e8b79e33 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra -Wconversion -Werror)

add_library(pku_audit STATIC src/pku_audit.cpp)
target_include_directories(pku_audit PUBLIC include)

enable_testing()
add_executable(test_pku_audit tests/test_pku_audit.cpp)
target_link_libraries(test_pku_audit PRIVATE pku_audit)
add_test(NAME pku_audit COMMAND test_pku_audit)
