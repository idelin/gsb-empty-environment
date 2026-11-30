cmake_minimum_required(VERSION 3.16)
project(w01_83c248d3fa CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(pe_guard_verify OBJECT
    src/pe_guard_verify.cpp
    src/pe_guard_verify_engine.cpp)
target_include_directories(pe_guard_verify PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(pe_guard_verify PRIVATE
    -Wall -Wextra -Wconversion -Werror)
set_target_properties(pe_guard_verify PROPERTIES
    POSITION_INDEPENDENT_CODE ON)

enable_testing()
add_executable(pe_guard_tests tests/test_guard_verify.cpp)
target_include_directories(pe_guard_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_link_libraries(pe_guard_tests PRIVATE $<TARGET_OBJECTS:pe_guard_verify>)
target_compile_options(pe_guard_tests PRIVATE
    -Wall -Wextra -Wconversion -Werror)
add_test(NAME pe_guard_tests COMMAND pe_guard_tests)

add_executable(pe_guard_verify_file examples/verify_file.cpp)
target_include_directories(pe_guard_verify_file PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(pe_guard_verify_file
    PRIVATE $<TARGET_OBJECTS:pe_guard_verify>)
target_compile_options(pe_guard_verify_file PRIVATE
    -Wall -Wextra -Wconversion -Werror)
