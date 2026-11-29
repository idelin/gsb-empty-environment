cmake_minimum_required(VERSION 3.16)
project(ps_6765f3e3fc CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_library(cgl INTERFACE)
target_include_directories(cgl INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(cgl INTERFACE
    -Wall -Wextra -Wconversion -Werror)
find_package(Threads REQUIRED)
target_link_libraries(cgl INTERFACE Threads::Threads)

enable_testing()

add_executable(cgl_tests
    tests/test_main.cpp
    tests/test_capture.cpp
    tests/test_executor.cpp
    tests/test_update.cpp
    tests/test_property.cpp)
target_include_directories(cgl_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(cgl_tests PRIVATE cgl)
add_test(NAME cgl_tests COMMAND cgl_tests)

add_executable(cgl_demo examples/demo.cpp)
target_link_libraries(cgl_demo PRIVATE cgl)
