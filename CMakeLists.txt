cmake_minimum_required(VERSION 3.16)
project(streaming_correlation LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(streamcorr INTERFACE)
target_include_directories(
    streamcorr
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)
target_compile_features(streamcorr INTERFACE cxx_std_20)

include(CTest)

if(BUILD_TESTING)
    add_executable(correlation_tests tests/correlation_tests.cpp)
    target_link_libraries(correlation_tests PRIVATE streamcorr)
    add_test(NAME correlation_tests COMMAND correlation_tests)
endif()

add_executable(correlation_bench bench/correlation_bench.cpp)
target_link_libraries(correlation_bench PRIVATE streamcorr)
