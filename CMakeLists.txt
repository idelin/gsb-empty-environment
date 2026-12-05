cmake_minimum_required(VERSION 3.16)
project(w06_f922779643 CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(SEND_BUILD_TESTS "Build SEND/CGA unit tests" ON)

add_library(send_cga STATIC src/send.cpp)
target_include_directories(send_cga PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(send_cga PUBLIC cxx_std_17)

if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(send_cga PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(SEND_BUILD_TESTS)
    enable_testing()
    add_executable(send_tests tests/test_send.cpp)
    target_include_directories(send_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
        ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(send_tests PRIVATE send_cga)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(send_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME send_cga_unit_tests COMMAND send_tests)
endif()
