cmake_minimum_required(VERSION 3.16)
project(ps_4d4ff01b90 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_library(zns STATIC src/zns.cpp)
target_include_directories(zns PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_compile_features(zns PUBLIC cxx_std_17)
target_compile_options(zns PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)

add_executable(zns_tests tests/test_zns.cpp)
target_link_libraries(zns_tests PRIVATE zns Threads::Threads)
target_compile_options(zns_tests PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)

add_executable(zns_demo examples/demo.cpp)
target_link_libraries(zns_demo PRIVATE zns)
target_compile_options(zns_demo PRIVATE
    -Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror)

enable_testing()
add_test(NAME zns_unit_tests COMMAND zns_tests)
