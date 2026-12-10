cmake_minimum_required(VERSION 3.16)
project(w11_63dec3f7f5 CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(traffic_frequency INTERFACE)
target_include_directories(
    traffic_frequency
    INTERFACE
        ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_compile_features(traffic_frequency INTERFACE cxx_std_20)

include(CTest)
if(BUILD_TESTING)
    add_executable(
        traffic_frequency_tests
        tests/traffic_frequency_tests.cpp
    )
    target_link_libraries(traffic_frequency_tests PRIVATE traffic_frequency)
    add_test(NAME traffic_frequency_tests COMMAND traffic_frequency_tests)
endif()
